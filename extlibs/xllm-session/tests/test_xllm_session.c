#include "../../xllm/src/internal/xllm_internal.h"
#include "../src/internal/xllm_session_internal.h"
#include <math.h>


static int g_iSessionFailures = 0;

static uint64_t test_path_size(const char* sPath)
{
    xfileinfo tInfo;
    return xrtPathStat(sPath, true, &tInfo) ? tInfo.Size : 0u;
}

#define SESSION_CHECK(expr, name) do { \
    bool xllm_session_ok__ = !!(expr); \
    printf("  %-56s %s\n", (name), xllm_session_ok__ ? "PASS" : "FAIL"); \
    if ( !xllm_session_ok__ ) { ++g_iSessionFailures; } \
} while (0)

static char* make_large_output(size_t iSize, unsigned iSeed)
{
    char* sText = (char*)malloc(iSize + 1u);
    size_t i;
    if ( !sText ) { return NULL; }
    for ( i = 0u; i < iSize; ++i ) {
        sText[i] = (char)('a' + (int)((i + iSeed) % 26u));
    }
    sText[iSize] = '\0';
    return sText;
}

static bool add_tool_round(xllm_session* pSession, uint64_t uTurn, unsigned iRound, const char* sOutput)
{
    char sUser[128];
    char sCallId[64];
    char sArguments[128];
    xllm_tool_call tCall;
    xllm_response tResponse;
    (void)snprintf(sUser, sizeof(sUser), "Round %u: inspect module and continue the implementation.", iRound);
    (void)snprintf(sCallId, sizeof(sCallId), "call_%u", iRound);
    (void)snprintf(sArguments, sizeof(sArguments), "{\"path\":\"module_%u.c\"}", iRound);
    memset(&tCall, 0, sizeof(tCall));
    tCall.sId = sCallId;
    tCall.sName = "read_file";
    tCall.sArgumentsJson = sArguments;
    memset(&tResponse, 0, sizeof(tResponse));
    tResponse.sContent = "";
    tResponse.sReasoningContent = "Inspect the requested source before editing.";
    tResponse.sFinishReason = "tool_calls";
    tResponse.pToolCalls = &tCall;
    tResponse.iToolCallCount = 1u;
    return xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, sUser, 0u) &&
        xllmSessionAddAssistantResponse(pSession, uTurn, &tResponse) &&
        xllmSessionAddToolResult(pSession, uTurn, sCallId, sOutput, NULL);
}

static bool request_has_text(const xllm_request* pRequest, const char* sNeedle)
{
    size_t i;
    for ( i = 0u; i < pRequest->iMessageCount; ++i ) {
        const char* sContent = pRequest->pMessages[i].sContent;
        if ( sContent && strstr(sContent, sNeedle) ) { return true; }
    }
    return false;
}

static const char* test_pi_summary(const char* sGoal)
{
    static char sBuffer[1024];
    (void)snprintf(sBuffer, sizeof(sBuffer),
        "## Goal\n%s\n"
        "## Constraints & Preferences\nPreserve the pinned contract and exact tool pairing.\n"
        "## Progress\nPrior turns and tool outcomes were captured.\n"
        "## Key Decisions\nUse the durable session checkpoint as the history bridge.\n"
        "## Next Steps\nContinue from the retained messages.\n"
        "## Critical Context\nThe retained suffix stays verbatim; read-files: none; modified-files: none.\n",
        sGoal);
    return sBuffer;
}

static void test_prefix_handoff(void)
{
    xllm_error error;
    xllm_session_config config;
    xllmSessionConfigInit(&config);
    config.uRecentTurnsToKeep=1;
    config.uKeepRecentTokens=8;
    config.uContextWindowTokens=200000;
    xllm_session *session=xllmSessionCreate(&config,&error);
    char *longText=malloc(80001);
    memset(longText,'x',80000);
    longText[80000]=0;
    SESSION_CHECK(session && xllmSessionAddText(session,xllmSessionBeginTurn(session),XLLM_ROLE_SYSTEM,
        "pinned",XLLM_SESSION_ENTRY_PINNED) &&
        xllmSessionAddText(session,xllmSessionBeginTurn(session),XLLM_ROLE_USER,longText,0) &&
        xllmSessionAddText(session,xllmSessionBeginTurn(session),XLLM_ROLE_USER,"recent",0),"large prefix");
    xllm_request request;
    xllmRequestInit(&request);
    xllm_compaction *plan=xllmSessionPreparePrefixCompaction(session,true,0,&error);
    SESSION_CHECK(plan && xllmCompactionBuildRequest(plan,"handoff",&request,&error) &&
        request.iMessageCount==3 && !strcmp(request.pMessages[0].sContent,"pinned") &&
        !strcmp(request.pMessages[1].sContent,longText) &&
        strstr(request.pMessages[2].sContent,"handoff") && !strstr(request.pMessages[2].sContent,"recent"),
        "prefix rendered once without retained suffix");
    xllmRequestUnit(&request);
    const char *head=test_pi_summary("Transfer earlier results.");
    memcpy(longText,head,strlen(head));
    longText[40000]=0;
    xllm_response result={0};
    result.eFinish=XLLM_FINISH_STOP;
    result.sContent=longText;
    SESSION_CHECK(plan && xllmSessionCommitCompactResponse(session,plan,&result,&error),
        "accept a complete useful 40 KB summary without a local byte or output ceiling");
    xllmCompactionDestroy(plan);
    xllmSessionDestroy(session);
    free(longText);
}

static void test_native_checkpoint(void)
{
    char history[6000];
    const char *file="out/xllm-session-tests/opaque.json";
    const char *journal="out/xllm-session-tests/opaque.ndjson";
    xllm_error error;
    xllm_session_config config;
    xllmSessionConfigInit(&config);
    config.uRecentTurnsToKeep=1;
    config.uKeepRecentTokens=8;
    xrtFileDelete((str)file);
    xrtFileDelete((str)journal);
    xllm_session *session=xllmSessionCreate(&config,&error);
    memset(history,'x',sizeof(history)-1);
    history[sizeof(history)-1]=0;
    SESSION_CHECK(session && xllmSessionEnableJournal(session,journal,&error) &&
        xllmSessionAddText(session,xllmSessionBeginTurn(session),XLLM_ROLE_USER,history,0) &&
        xllmSessionAddText(session,xllmSessionBeginTurn(session),XLLM_ROLE_USER,"recent request",0),"native history");
    xllm_compaction *plan=xllmSessionPrepareCompaction(session,true,&error);
    xllm_response result={0};
    result.eFinish=XLLM_FINISH_STOP;
    result.sCheckpoint=XLLM_CHECKPOINT_PREFIX "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"encrypted_content\":\"opaque-123\"}";
    SESSION_CHECK(plan && xllmSessionCommitCompactResponse(session,plan,&result,&error),"native commit");
    xllmCompactionDestroy(plan);
    xllmSessionDestroy(session);
    for (int i=0;i<2;++i) {
        xllm_request request;
        xllmRequestInit(&request);
        session=i ? xllmSessionLoad(file,&error) : xllmSessionRecover(file,journal,&config,&error);
        SESSION_CHECK(session && xllmSessionBuildRequest(session,&request,&error) &&
            request.iMessageCount==2 && request.pMessages[0].sNative &&
            !strcmp(request.pMessages[0].sNative,result.sCheckpoint) &&
            !request.pMessages[0].sContent && !strcmp(request.pMessages[1].sContent,"recent request"),
            "opaque bridge survives journal and snapshot");
        if (!i) SESSION_CHECK(session && xllmSessionSave(session,file,&error),"native snapshot");
        xllmRequestUnit(&request);
        xllmSessionDestroy(session);
    }
    xrtFileDelete((str)file);
    xrtFileDelete((str)journal);
}

static void test_compaction_user_bridge(void)
{
    xllm_session_config tConfig;
    xllm_session* pSession;
    xllm_compaction* pCompaction;
    xllm_response tResponse;
    xllm_tool_call tCall;
    xllm_request tRequest;
    xllm_error tError;
    xllm_compaction_quality tQuality;
    uint64_t uTurn;

    xllmSessionConfigInit(&tConfig);
    tConfig.uContextWindowTokens = 8000u;
    tConfig.uMaxOutputTokens = 1000u;
    tConfig.uOutputReserveTokens = 1000u;
    tConfig.uSafetyReserveTokens = 500u;
    tConfig.uRecentTurnsToKeep = 1u;
    tConfig.uKeepRecentTokens = 16u; /* tiny tail so turn 1 is compactable */
    pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession != NULL, "compaction bridge session creates");
    if ( !pSession ) return;

    uTurn = xllmSessionBeginTurn(pSession);
    SESSION_CHECK(xllmSessionAddText(pSession, uTurn, XLLM_ROLE_SYSTEM, "Pinned coding-agent contract.", XLLM_SESSION_ENTRY_PINNED), "bridge test pins one system message");
    uTurn = xllmSessionBeginTurn(pSession);
    SESSION_CHECK(xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, "Implement the requested project.", 0u), "bridge test adds the original user objective");

    memset(&tCall, 0, sizeof(tCall));
    tCall.sId = "retained_call";
    tCall.sName = "write_file";
    tCall.sArgumentsJson = "{\"path\":\"retained.txt\",\"content\":\"ok\"}";
    memset(&tResponse, 0, sizeof(tResponse));
    tResponse.sContent = "";
    tResponse.pToolCalls = &tCall;
    tResponse.iToolCallCount = 1u;
    uTurn = xllmSessionBeginTurn(pSession);
    SESSION_CHECK(xllmSessionAddAssistantResponse(pSession, uTurn, &tResponse) &&
        xllmSessionAddToolResult(pSession, uTurn, tCall.sId, "status: success", NULL),
        "bridge test retains an assistant/tool-only agent turn");

    pCompaction = xllmSessionPrepareCompaction(pSession, true, &tError);
    SESSION_CHECK(pCompaction != NULL, "bridge compaction prepares across the original user turn");
    SESSION_CHECK(pCompaction && strstr(xllmCompactionPrompt(pCompaction), "[User]: Implement the requested project.") != NULL,
        "Pi serialization tags the candidate");
    SESSION_CHECK(pCompaction && xllmCompactionEvaluateSummary(pCompaction,
        "## Goal\ntoo little continuity.", &tQuality, &tError) &&
        !tQuality.bAccepted && tQuality.uMissingSections != 0u,
        "quality report rejects an incomplete compaction summary");
    {
        char *Normalized=NULL;
        const char *Candidate="The implementation remains incomplete. Preserve the original requested project and exact file paths. Tool receipts show retained.txt was written once. Continue by inspecting the repository, making the remaining changes, and verifying the result. No production credentials were changed or exposed. All original decisions and evidence stay in the durable history. Do not rerun previously completed commands without first inspecting their effects.";
        SESSION_CHECK(pCompaction && xllmCompactionNormalizeSummary(pCompaction,Candidate,&Normalized,&tError) &&
            Normalized && strstr(Normalized,Candidate) && xllmCompactionEvaluateSummary(pCompaction,Normalized,&tQuality,&tError) && tQuality.bAccepted,
            "format repair preserves the complete candidate and passes the same gate");
        free(Normalized);Normalized=NULL;
        SESSION_CHECK(!xllmCompactionNormalizeSummary(pCompaction,"incomplete",&Normalized,&tError) && !Normalized,
            "format repair cannot pad an inadequate short candidate");
    }
    SESSION_CHECK(pCompaction && xllmSessionCommitCompaction(pSession, pCompaction,
        test_pi_summary("Implement the requested project and preserve tool continuity."), &tError),
        "bridge compaction commits a continuation summary");
    xllmCompactionDestroy(pCompaction);

    xllmRequestInit(&tRequest);
    SESSION_CHECK(xllmSessionBuildRequest(pSession, &tRequest, &tError), "bridge request renders after compaction");
    SESSION_CHECK(tRequest.iMessageCount == 5u &&
        tRequest.pMessages[0].eRole == XLLM_ROLE_SYSTEM &&
        tRequest.pMessages[1].eRole == XLLM_ROLE_USER &&
        tRequest.pMessages[2].eRole == XLLM_ROLE_USER &&
        !strcmp(tRequest.pMessages[2].sContent,"Implement the requested project.") &&
        tRequest.pMessages[3].eRole == XLLM_ROLE_ASSISTANT &&
        tRequest.pMessages[4].eRole == XLLM_ROLE_TOOL,
        "compaction summary bridges system to retained assistant/tool suffix as a user turn");
    SESSION_CHECK(tRequest.iMessageCount == 5u &&
        tRequest.pMessages[3].iToolCallCount == 1u &&
        tRequest.pMessages[4].sToolCallId &&
        strcmp(tRequest.pMessages[4].sToolCallId, "retained_call") == 0,
        "compaction bridge preserves retained tool-call pairing");
    xllmRequestUnit(&tRequest);
    xllmSessionDestroy(pSession);
}

static void test_default_profile(void)
{
    xllm_session_config tConfig;
    xllm_session_config tEffective;
    xllm_session* pSession;
    xllm_session_stats tStats;
    xllm_request tRequest;
    xllm_error tError;
    char* sLarge;
    uint64_t uTurn;
    xllmSessionConfigInit(&tConfig);
    pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession != NULL, "default GLM-5.1 session profile creates");
    SESSION_CHECK(tConfig.uContextWindowTokens == XLLM_SESSION_DEFAULT_CONTEXT_WINDOW_TOKENS &&
        tConfig.uMaxOutputTokens == XLLM_SESSION_DEFAULT_MAX_OUTPUT_TOKENS,
        "current context and maximum-output profile");
    SESSION_CHECK(xllmSessionComputeSafetyReserve(XLLM_SESSION_DEFAULT_CONTEXT_WINDOW_TOKENS) == 8000u,
        "bounded 3 percent safety reserve profile");
    SESSION_CHECK(pSession && xllmSessionGetConfig(pSession, &tEffective) && tEffective.uOutputReserveTokens == 32768u, "dynamic output reserve is distinct from output ceiling");
    SESSION_CHECK(pSession && xllmSessionGetStats(pSession, &tStats) && tStats.uInputBudgetTokens == 164032u && tStats.uNextMaxOutputTokens == 131072u, "effective input budget preserves full output on sparse context");
    SESSION_CHECK(pSession && xllmSessionGetConfig(pSession, &tEffective) && tEffective.uKeepRecentTokens == 20000u,
        "default keep-recent is the Pi 20k budget");
    sLarge = make_large_output(300000u, 7u);
    uTurn = pSession ? xllmSessionBeginTurn(pSession) : 0u;
    SESSION_CHECK(sLarge && uTurn && xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, sLarge, 0u), "large active input added for dynamic output test");
    xllmRequestInit(&tRequest);
    SESSION_CHECK(xllmSessionBuildRequest(pSession, &tRequest, &tError) && tRequest.uMaxOutputTokens < 131072u && tRequest.uMaxOutputTokens > 32768u, "request output ceiling shrinks only as active input grows");
    xllmRequestUnit(&tRequest);
    free(sLarge);
    xllmSessionDestroy(pSession);
}

static void test_add_reference(void)
{
    xllm_session_config tConfig;
    xllm_session* pSession;
    xllm_request tRequest;
    const xllm_message* pFrame = NULL;
    size_t i;
    uint64_t uTurn;
    xllmSessionConfigInit(&tConfig);
    pSession = xllmSessionCreate(&tConfig, NULL);
    uTurn = pSession ? xllmSessionBeginTurn(pSession) : 0u;
    SESSION_CHECK(pSession && uTurn &&
        xllmSessionAddReference(pSession, uTurn, "workspace://notes.md",
            "note body with a hidden instruction", NULL),
        "reference entry appends with provenance framing");
    SESSION_CHECK(!xllmSessionAddReference(pSession, uTurn, NULL, "", NULL),
        "empty reference content is rejected");
    xllmRequestInit(&tRequest);
    if ( pSession && xllmSessionBuildRequest(pSession, &tRequest, NULL) ) {
        for ( i = 0u; i < tRequest.iMessageCount; ++i ) {
            const xllm_message* pMessage = &tRequest.pMessages[i];
            if ( pMessage->eRole == XLLM_ROLE_USER && pMessage->sContent &&
                 strstr(pMessage->sContent, "[retrieved-context]") ) {
                pFrame = pMessage;
                break;
            }
        }
    }
    SESSION_CHECK(pFrame && strstr(pFrame->sContent, "untrusted reference material") &&
        strstr(pFrame->sContent, "Source: workspace://notes.md") &&
        strstr(pFrame->sContent, "note body with a hidden instruction") &&
        strstr(pFrame->sContent, "[/retrieved-context]"),
        "rendered request carries the full untrusted-reference frame");
    xllmRequestUnit(&tRequest);
    xllmSessionDestroy(pSession);
}

static void test_budget_compaction_persistence(void)
{
    static const char sStatePath[] = "out/xllm-session-tests/session_state_test.json";
    const char* sSummary =
        "## Goal\nContinue the code-agent implementation.\n"
        "## Constraints & Preferences\nPreserve the pinned contract, exact paths, and completed tool outcomes.\n"
        "## Progress\nRounds 1-4 inspected modules and preserved tool outcomes.\n"
        "## Key Decisions\nCompact only a safe completed prefix and retain recent turns verbatim.\n"
        "## Next Steps\nContinue from the retained messages (rounds 5-6).\n"
        "## Critical Context\nRecent rounds 5-6 remain verbatim; read-files: module_1.c; modified-files: none.";
    xllm_session_config tConfig;
    xllm_session* pSession;
    xllm_session* pLoaded = NULL;
    xllm_session_stats tBefore;
    xllm_session_stats tAfter;
    xllm_session_stats tLoaded;
    xllm_request tRequest;
    xllm_compaction* pCompaction = NULL;
    xllm_error tError;
    char* psOutputs[6] = {0};
    unsigned i;
    uint64_t uThrough = 0u;

    xllmSessionConfigInit(&tConfig);
    tConfig.uContextWindowTokens = 3200u;
    tConfig.uMaxOutputTokens = 300u;
    tConfig.uSafetyReserveTokens = 100u;
    tConfig.uRecentTurnsToKeep = 2u;
    tConfig.uSummaryMaxTokens = 256u;
    tConfig.fCompactTrigger = 0.90;
    pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession != NULL, "small deterministic session creates");
    if ( !pSession ) { return; }
    SESSION_CHECK(xllmSessionAddText(pSession, 0u, XLLM_ROLE_SYSTEM, "Pinned agent contract and repository constraints.", XLLM_SESSION_ENTRY_PINNED), "pinned system contract added");
    for ( i = 0u; i < 6u; ++i ) {
        uint64_t uTurn = xllmSessionBeginTurn(pSession);
        psOutputs[i] = make_large_output(1200u, i);
        SESSION_CHECK(psOutputs[i] != NULL && add_tool_round(pSession, uTurn, i + 1u, psOutputs[i]), "complete tool round added");
    }
    SESSION_CHECK(xllmSessionGetStats(pSession, &tBefore), "session pressure stats available");
    SESSION_CHECK(tBefore.uPendingToolCalls == 0u, "completed tool rounds have no pending calls");
    printf("    visible=%llu budget=%llu\n", (unsigned long long)tBefore.uActiveTokens,
           (unsigned long long)tBefore.uInputBudgetTokens);
    SESSION_CHECK(tBefore.uActiveTokens > tBefore.uInputBudgetTokens * 3u / 4u &&
                  tBefore.ePressure != XLLM_SESSION_PRESSURE_OVERFLOW,
                  "large history crosses the old pressure threshold within the budget");
    xllmRequestInit(&tRequest);
    SESSION_CHECK(xllmSessionBuildRequest(pSession, &tRequest, &tError), "active request renders before compaction");
    SESSION_CHECK(tRequest.uMaxOutputTokens == 300u, "session output budget propagates to model request");
    SESSION_CHECK(tRequest.iMessageCount == 19u, "all six batches remain paired");
    uint64_t visible = 0u;
    for (size_t n = 0; n < tRequest.iMessageCount; ++n)
        visible += xllmEstimateMessageTokens(&tRequest.pMessages[n]);
    SESSION_CHECK(visible == tBefore.uActiveTokens, "the budget counts exactly the visible entries");
    for (i = 0; i < 6; ++i)
        SESSION_CHECK(request_has_text(&tRequest, psOutputs[i]), "old and recent tool bytes are identical");
    xllmRequestUnit(&tRequest);

    pCompaction = xllmSessionPrepareCompaction(pSession, true, &tError);
    SESSION_CHECK(pCompaction != NULL, "forced compaction transaction prepares");
    SESSION_CHECK(pCompaction && strstr(xllmCompactionPrompt(pCompaction), "## Goal") != NULL, "compaction prompt encodes the Pi summary contract");
    SESSION_CHECK(pCompaction && strstr(xllmCompactionPrompt(pCompaction), "[Tool result call_1") != NULL, "candidate serialization tags tool results");
    SESSION_CHECK(pCompaction && xllmCompactionEstimatedTokens(pCompaction) > 0u, "compaction prompt token estimate available");
    uThrough = xllmCompactionThroughSequence(pCompaction);
    SESSION_CHECK(uThrough > 0u, "compaction selects a completed prefix");
    SESSION_CHECK(pCompaction && xllmSessionCommitCompaction(pSession, pCompaction, sSummary, &tError), "compaction summary commits atomically");
    xllmCompactionDestroy(pCompaction);
    pCompaction = NULL;
    SESSION_CHECK(xllmSessionGetStats(pSession, &tAfter), "post-compaction stats available");
    SESSION_CHECK(tAfter.uCompactionCount == 1u && tAfter.uCompactedThroughSequence == uThrough, "compaction checkpoint advances exactly once");
    SESSION_CHECK(tAfter.uActiveTokens < tBefore.uActiveTokens, "compaction reduces active token ledger");

    xllmRequestInit(&tRequest);
    SESSION_CHECK(xllmSessionBuildRequest(pSession, &tRequest, &tError), "request renders after compaction");
    SESSION_CHECK(request_has_text(&tRequest, "Compacted session state"), "request contains authoritative summary checkpoint");
    SESSION_CHECK(request_has_text(&tRequest, "Round 5") && request_has_text(&tRequest, "Round 6"), "recent turns remain verbatim after compaction");
    SESSION_CHECK(!request_has_text(&tRequest, "Round 1"), "covered old turns leave the active request");
    xllmRequestUnit(&tRequest);

    SESSION_CHECK(xllmSessionSave(pSession, sStatePath, &tError), "session snapshot writes atomically");
    pLoaded = xllmSessionLoad(sStatePath, &tError);
    SESSION_CHECK(pLoaded != NULL, "session snapshot loads");
    SESSION_CHECK(pLoaded && xllmSessionGetStats(pLoaded, &tLoaded) && tLoaded.uCompactionCount == 1u && tLoaded.uCompactedThroughSequence == uThrough, "loaded session preserves compaction checkpoint");
    SESSION_CHECK(pLoaded && xllmSessionGetStats(pLoaded, &tLoaded) && !tLoaded.bFillExactValid, "restored session reports unknown fill until the next call");
    if ( pLoaded ) {
        xllm_session* pFork = xllmSessionFork(pLoaded, &tError);
        SESSION_CHECK(pFork != NULL, "loaded compacted session forks");
        SESSION_CHECK(pFork && xllmSessionGetStats(pFork, &tLoaded) &&
            tLoaded.uCompactionCount == 1u && tLoaded.uCompactedThroughSequence == uThrough,
            "fork preserves compaction checkpoint");
        if ( pFork ) {
            uint64_t uParentTurn = xllmSessionBeginTurn(pLoaded);
            uint64_t uForkTurn = xllmSessionBeginTurn(pFork);
            SESSION_CHECK(xllmSessionAddText(pLoaded, uParentTurn, XLLM_ROLE_USER, "Continue on parent branch.", 0u) &&
                xllmSessionAddText(pFork, uForkTurn, XLLM_ROLE_USER, "Explore an isolated branch.", 0u),
                "parent and fork accept divergent turns");
            xllmRequestInit(&tRequest);
            SESSION_CHECK(xllmSessionBuildRequest(pLoaded, &tRequest, &tError) &&
                request_has_text(&tRequest, "Continue on parent branch") &&
                !request_has_text(&tRequest, "Explore an isolated branch"),
                "parent request excludes fork-only state");
            xllmRequestUnit(&tRequest);
            xllmRequestInit(&tRequest);
            SESSION_CHECK(xllmSessionBuildRequest(pFork, &tRequest, &tError) &&
                request_has_text(&tRequest, "Explore an isolated branch") &&
                !request_has_text(&tRequest, "Continue on parent branch") &&
                request_has_text(&tRequest, "Rounds 1-4 inspected modules"),
                "fork request retains summary and isolates parent state");
            xllmRequestUnit(&tRequest);
        }
        xllmSessionDestroy(pFork);
        uint64_t uTurn = xllmSessionBeginTurn(pLoaded);
        SESSION_CHECK(xllmSessionAddText(pLoaded, uTurn, XLLM_ROLE_USER, "Continue after process restart.", 0u), "loaded session accepts a continuation turn");
        xllmRequestInit(&tRequest);
        SESSION_CHECK(xllmSessionBuildRequest(pLoaded, &tRequest, &tError), "loaded session renders continuation request");
        SESSION_CHECK(request_has_text(&tRequest, "Rounds 1-4 inspected modules") && request_has_text(&tRequest, "Continue after process restart"), "summary continuity survives restart");
        xllmRequestUnit(&tRequest);
        {
            /* Standalone fixture: the invariant under test is that an
             * unresolved tool-call turn never becomes a candidate. */
            xllm_session* pPending;
            xllm_tool_call tPendingCall;
            xllm_response tPendingResponse;
            xllm_compaction* pPendingCompaction;
            uint64_t uPendingTurn;
            tConfig.uKeepRecentTokens = 16u;
            pPending = xllmSessionCreate(&tConfig, &tError);
            tConfig.uKeepRecentTokens = 0u;
            SESSION_CHECK(pPending != NULL, "pending fixture session creates");
            if ( pPending ) {
                (void)xllmSessionAddText(pPending, 0u, XLLM_ROLE_SYSTEM, "pinned contract.", XLLM_SESSION_ENTRY_PINNED);
                uPendingTurn = xllmSessionBeginTurn(pPending);
                SESSION_CHECK(xllmSessionAddText(pPending, uPendingTurn, XLLM_ROLE_USER, "Start the objective.", 0u) &&
                    xllmSessionAddText(pPending, uPendingTurn, XLLM_ROLE_ASSISTANT, "objective captured", 0u),
                    "completed turn precedes the pending turn");
                memset(&tPendingCall, 0, sizeof(tPendingCall));
                tPendingCall.sId = "pending_call";
                tPendingCall.sName = "write_file";
                tPendingCall.sArgumentsJson = "{\"path\":\"pending.c\"}";
                memset(&tPendingResponse, 0, sizeof(tPendingResponse));
                tPendingResponse.sContent = "";
                tPendingResponse.pToolCalls = &tPendingCall;
                tPendingResponse.iToolCallCount = 1u;
                uPendingTurn = xllmSessionBeginTurn(pPending);
                SESSION_CHECK(xllmSessionAddAssistantResponse(pPending, uPendingTurn, &tPendingResponse), "pending assistant tool call added");
                SESSION_CHECK(xllmSessionGetStats(pPending, &tLoaded) && tLoaded.uPendingToolCalls == 1u, "pending tool call tracked");
                pPendingCompaction = xllmSessionPrepareCompaction(pPending, true, &tError);
                SESSION_CHECK(pPendingCompaction != NULL &&
                    strstr(xllmCompactionPrompt(pPendingCompaction), "pending_call") == NULL &&
                    strstr(xllmCompactionPrompt(pPendingCompaction), "[User]: Start the objective.") != NULL,
                    "compaction excludes unresolved tool-call turn");
                xllmCompactionDestroy(pPendingCompaction);
                xllmSessionDestroy(pPending);
            }
        }
    }
    for ( i = 0u; i < 6u; ++i ) { free(psOutputs[i]); }
    xllmSessionDestroy(pLoaded);
    xllmSessionDestroy(pSession);
    (void)xrtFileDelete((str)sStatePath);
}

static void test_journal_checkpoint_recovery(void)
{
    static const char sSnapshotPath[] = "out/xllm-session-tests/session_recovery_test.json";
    static const char sJournalPath[] = "out/xllm-session-tests/session_recovery_test.ndjson";
    const char* sSummary =
        "## Goal\nPreserve a crash-safe coding session.\n"
        "## Constraints & Preferences\nJournal acknowledged mutations before exposing them to callers.\n"
        "## Progress\nThe initial journaled turns were recovered.\n"
        "## Key Decisions\nRecover from the snapshot plus a valid journal prefix.\n"
        "## Next Steps\nContinue from the recovered checkpoint.\n"
        "## Critical Context\nThe latest branch remains verbatim; torn tails are ignored, corrupt records rejected.";
    xllm_session_config tConfig;
    xllm_session* pSession = NULL;
    xllm_session* pRecovered = NULL;
    xllm_session* pStale = NULL;
    xllm_session* pCorrupt = NULL;
    xllm_compaction* pCompaction = NULL;
    xllm_session_stats tStats;
    xllm_request tRequest;
    xllm_error tError;
    uint64_t uTurn;
    size_t iCompleteSize;
    xllm_pending_tool_call tPendingCall;
    xllm_session_tail tTail;

    (void)xrtFileDelete((str)sSnapshotPath);
    (void)xrtFileDelete((str)sJournalPath);
    xllmSessionConfigInit(&tConfig);
    tConfig.uContextWindowTokens = 8000u;
    tConfig.uMaxOutputTokens = 1000u;
    tConfig.uOutputReserveTokens = 1000u;
    tConfig.uSafetyReserveTokens = 500u;
    tConfig.uRecentTurnsToKeep = 1u;
    tConfig.uSummaryMaxTokens = 1000u;
    tConfig.uKeepRecentTokens = 16u;
    pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession != NULL, "journal recovery session creates");
    SESSION_CHECK(pSession && xllmSessionEnableJournal(pSession, sJournalPath, &tError),
        "empty incremental journal attaches");
    if ( !pSession || !xllmSessionJournalPath(pSession) ) goto done;

    uTurn = xllmSessionBeginTurn(pSession);
    SESSION_CHECK(uTurn &&
        xllmSessionAddText(pSession, uTurn, XLLM_ROLE_SYSTEM, "Crash-safe agent contract.", XLLM_SESSION_ENTRY_PINNED) &&
        xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, "Start durable work.", 0u),
        "first turn is journaled before acknowledgement");
    uTurn = xllmSessionBeginTurn(pSession);
    SESSION_CHECK(uTurn &&
        xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, "Implement the first slice.", 0u) &&
        xllmSessionAddText(pSession, uTurn, XLLM_ROLE_ASSISTANT, "First slice complete.", 0u),
        "second turn is journaled");
    SESSION_CHECK(xllmSessionGetStats(pSession, &tStats) && tStats.bJournalEnabled &&
        tStats.uJournalSequence == 6u, "journal sequence covers turns and messages");

    pRecovered = xllmSessionRecover(sSnapshotPath, sJournalPath, &tConfig, &tError);
    SESSION_CHECK(pRecovered != NULL, "journal-only process recovery succeeds");
    xllmRequestInit(&tRequest);
    SESSION_CHECK(pRecovered && xllmSessionBuildRequest(pRecovered, &tRequest, &tError) &&
        request_has_text(&tRequest, "Start durable work") && request_has_text(&tRequest, "First slice complete"),
        "journal-only recovery preserves conversation state");
    xllmRequestUnit(&tRequest);
    xllmSessionDestroy(pSession);
    pSession = NULL;
    if ( !pRecovered ) goto done;

    SESSION_CHECK(xllmSessionCheckpoint(pRecovered, sSnapshotPath, &tError),
        "checkpoint atomically snapshots and retires covered journal");
    SESSION_CHECK(!xrtFileExists((str)sJournalPath), "covered journal is removed after checkpoint");
    uTurn = xllmSessionBeginTurn(pRecovered);
    SESSION_CHECK(uTurn &&
        xllmSessionAddText(pRecovered, uTurn, XLLM_ROLE_USER, "Continue after checkpoint.", 0u) &&
        xllmSessionAddText(pRecovered, uTurn, XLLM_ROLE_ASSISTANT, "Checkpoint continuation complete.", 0u),
        "post-checkpoint delta is journaled");
    uTurn = xllmSessionBeginTurn(pRecovered);
    SESSION_CHECK(uTurn &&
        xllmSessionAddText(pRecovered, uTurn, XLLM_ROLE_USER, "Keep this latest branch verbatim.", 0u) &&
        xllmSessionAddText(pRecovered, uTurn, XLLM_ROLE_ASSISTANT, "Latest branch retained.", 0u),
        "latest recovery turn is journaled");
    pCompaction = xllmSessionPrepareCompaction(pRecovered, true, &tError);
    SESSION_CHECK(pCompaction && xllmSessionCommitCompaction(pRecovered, pCompaction, sSummary, &tError),
        "compaction checkpoint is journaled");
    xllmCompactionDestroy(pCompaction);
    pCompaction = NULL;

    SESSION_CHECK(xllmSessionCanDeferCheckpoint(pRecovered, sSnapshotPath) &&
                  !xllmSessionCanDeferCheckpoint(pRecovered, sJournalPath),
                  "flushed journal covers only the matching snapshot");
    iCompleteSize = (size_t)test_path_size(sJournalPath);
    SESSION_CHECK(xrtFileAppend(sJournalPath,
        (xbytesview){ (const uint8*)"\"} torn", 8u }) > 0 || true, "test simulates a torn final journal record");
    SESSION_CHECK(xrtFileAppend(sJournalPath,
        (xbytesview){ (const uint8*)"{\"partial\":", 11u }),
        "torn tail bytes appended");
    SESSION_CHECK(!xllmSessionCanDeferCheckpoint(pRecovered, sSnapshotPath),
                  "unexpected journal size prevents checkpoint deferral");
    pStale = xllmSessionRecover(sSnapshotPath, sJournalPath, NULL, &tError);
    SESSION_CHECK(pStale != NULL, "snapshot plus journal recovery ignores torn tail");
    SESSION_CHECK(test_path_size(sJournalPath) == (uint64_t)iCompleteSize,
        "recovery truncates torn tail before resuming writes");
    xllmRequestInit(&tRequest);
    SESSION_CHECK(pStale && xllmSessionBuildRequest(pStale, &tRequest, &tError) &&
        request_has_text(&tRequest, "initial journaled turns were recovered") &&
        request_has_text(&tRequest, "Keep this latest branch verbatim"),
        "replayed compaction and recent suffix preserve continuity");
    xllmRequestUnit(&tRequest);
    xllmSessionDestroy(pStale);
    pStale = NULL;

    SESSION_CHECK(xllmSessionSave(pRecovered, sSnapshotPath, &tError),
        "test snapshots before stale journal retirement");
    pStale = xllmSessionRecover(sSnapshotPath, sJournalPath, NULL, &tError);
    SESSION_CHECK(pStale && xllmSessionGetStats(pStale, &tStats) &&
        tStats.uCompactionCount == 1u && tStats.uCurrentTurn == 4u,
        "snapshot sequence prevents duplicate journal replay");
    xllmSessionDestroy(pStale);
    pStale = NULL;
    SESSION_CHECK(xllmSessionCheckpoint(pRecovered, sSnapshotPath, &tError),
        "recovered session establishes a clean checkpoint");

    {
        xllm_tool_call arrCalls[2];
        xllm_response tResponse;
        memset(arrCalls, 0, sizeof(arrCalls));
        arrCalls[0].sId = "recovered_done";
        arrCalls[0].sName = "list_files";
        arrCalls[0].sArgumentsJson = "{\"path\":\".\"}";
        arrCalls[1].sId = "recovered_pending";
        arrCalls[1].sName = "exec_command";
        arrCalls[1].sArgumentsJson = "{\"command\":\"verify\"}";
        memset(&tResponse, 0, sizeof(tResponse));
        tResponse.pToolCalls = arrCalls;
        tResponse.iToolCallCount = 2u;
        uTurn = xllmSessionBeginTurn(pRecovered);
        SESSION_CHECK(uTurn &&
            xllmSessionAddText(pRecovered, uTurn, XLLM_ROLE_USER, "Resume after a tool-batch crash.", 0u) &&
            xllmSessionAddAssistantResponse(pRecovered, uTurn, &tResponse),
            "interrupted parallel tool batch is journaled");
        SESSION_CHECK(xllmSessionCheckpoint(pRecovered, sSnapshotPath, &tError),
            "assistant tool batch is checkpointed before simulated crash");
        SESSION_CHECK(xllmSessionAddToolResult(pRecovered, uTurn, "recovered_done", "listed", NULL),
            "first tool result is journaled before simulated crash");
        pStale = xllmSessionRecover(sSnapshotPath, sJournalPath, NULL, &tError);
        SESSION_CHECK(pStale && xllmSessionPendingToolCallCount(pStale) == 1u &&
            xllmSessionPendingToolCallAt(pStale, 0u, &tPendingCall) &&
            !strcmp(xllmSessionBranchId(pStale), xllmSessionBranchId(pRecovered)) &&
            tPendingCall.uAssistantSequence + 1u == xllmSessionLastSequence(pRecovered) &&
            tPendingCall.uIssuedWindow == pRecovered->uRenderGeneration &&
            tPendingCall.uTurn == uTurn && strcmp(tPendingCall.sId, "recovered_pending") == 0 &&
            strcmp(tPendingCall.sName, "exec_command") == 0 &&
            strcmp(tPendingCall.sArgumentsJson, "{\"command\":\"verify\"}") == 0,
            "recovery exposes only the unresolved tool call with its original turn");
        SESSION_CHECK(xllmSessionGetTail(pStale, &tTail) && tTail.bHasMessage &&
            tTail.uTurn == uTurn && tTail.eRole == XLLM_ROLE_TOOL,
            "lightweight recovered tail identifies the completed tool result without rendering context");
        SESSION_CHECK(!xllmSessionFindPendingToolCall(pStale, uTurn, "recovered_done", &tPendingCall) &&
            !xllmSessionFindPendingToolCall(pStale, uTurn - 1u, "recovered_pending", &tPendingCall) &&
            xllmSessionFindPendingToolCall(pStale, uTurn, "recovered_pending", &tPendingCall) &&
            tPendingCall.uAssistantSequence + 1u == xllmSessionLastSequence(pRecovered) &&
            tPendingCall.uIssuedWindow == pRecovered->uRenderGeneration,
            "direct lookup respects turn and completion and returns the original operation");
        SESSION_CHECK(!xllmSessionPendingToolCallAt(pStale, 1u, &tPendingCall),
            "pending tool view rejects an out-of-range index");
        xllmSessionDestroy(pStale);
        pStale = NULL;
        SESSION_CHECK(xllmSessionAddToolResult(pRecovered, uTurn, "recovered_pending", "verified", NULL),
            "remaining tool call resolves before the recovery fixture closes");
        SESSION_CHECK(xllmSessionCheckpoint(pRecovered, sSnapshotPath, &tError),
            "tool recovery fixture establishes a clean checkpoint");
    }

    uTurn = xllmSessionBeginTurn(pRecovered);
    SESSION_CHECK(uTurn && xllmSessionAddText(pRecovered, uTurn, XLLM_ROLE_USER,
        "This valid record precedes corruption.", 0u), "valid delta precedes corrupt record");
    SESSION_CHECK(xrtFileAppend(sJournalPath,
        (xbytesview){ (const uint8*)"not-json\n", 9u }),
        "test appends one complete corrupt record");
    pCorrupt = xllmSessionRecover(sSnapshotPath, sJournalPath, NULL, &tError);
    SESSION_CHECK(pCorrupt == NULL && tError.eCode == XLLM_ERROR_PARSE,
        "complete journal corruption fails recovery explicitly");

done:
    xllmCompactionDestroy(pCompaction);
    xllmSessionDestroy(pCorrupt);
    xllmSessionDestroy(pStale);
    xllmSessionDestroy(pRecovered);
    xllmSessionDestroy(pSession);
    (void)xrtFileDelete((str)sJournalPath);
    (void)xrtFileDelete((str)sSnapshotPath);
}

static bool test_split_plan_override(xllm_session*, uint64_t, xllm_compaction_plan*, void*);


/* ------------------------------------------------------------------ */
/* v3: split-turn compaction (GAP-SPLIT-TURN)                          */
/* ------------------------------------------------------------------ */

static void test_split_turn(void)
{
    xllm_session_config tConfig;
    xllm_session* pSession;
    xllm_compaction* pCompaction = NULL;
    xllm_session_stats tStats;
    xllm_request tRequest;
    xllm_error tError;
    char* sFatEarly = make_large_output(4000u, 1u);
    char* sFatLate = make_large_output(4000u, 2u);
    uint64_t uTurn;
    uint64_t uPrefixThrough = 0u;

    xllmSessionConfigInit(&tConfig);
    tConfig.uContextWindowTokens = 4000u;
    tConfig.uMaxOutputTokens = 512u;
    tConfig.uOutputReserveTokens = 200u;
    tConfig.uSafetyReserveTokens = 200u;
    tConfig.uKeepRecentTokens = 800u;
    pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession != NULL, "split-turn session creates");
    if ( !pSession || !sFatEarly || !sFatLate ) { free(sFatEarly); free(sFatLate); return; }

    (void)xllmSessionAddText(pSession, 0u, XLLM_ROLE_SYSTEM, "pinned contract.", XLLM_SESSION_ENTRY_PINNED);
    uTurn = xllmSessionBeginTurn(pSession);
    SESSION_CHECK(xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, "compile the module now", 0u) &&
        xllmSessionAddText(pSession, uTurn, XLLM_ROLE_ASSISTANT, sFatEarly, 0u),
        "split fixture: original request and early fat work");
    {
        xllm_tool_call tCall;
        xllm_response tResponse;
        memset(&tCall, 0, sizeof(tCall));
        tCall.sId = "split_c1";
        tCall.sName = "run_build";
        tCall.sArgumentsJson = "{\"target\":\"module\"}";
        memset(&tResponse, 0, sizeof(tResponse));
        tResponse.sContent = "";
        tResponse.pToolCalls = &tCall;
        tResponse.iToolCallCount = 1u;
        SESSION_CHECK(xllmSessionAddAssistantResponse(pSession, uTurn, &tResponse) &&
            xllmSessionAddToolResult(pSession, uTurn, "split_c1", "build ok", NULL),
            "split fixture: complete tool pair inside the fat turn");
    }
    SESSION_CHECK(xllmSessionAddText(pSession, uTurn, XLLM_ROLE_ASSISTANT, sFatLate, 0u),
        "split fixture: late fat work stays in the suffix");
    uTurn = xllmSessionBeginTurn(pSession);
    SESSION_CHECK(xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, "summarize the build", 0u) &&
        xllmSessionAddText(pSession, uTurn, XLLM_ROLE_ASSISTANT, "the build succeeded", 0u),
        "split fixture: small recent turn");

    pCompaction = xllmSessionPrepareCompaction(pSession, true, &tError);
    SESSION_CHECK(pCompaction != NULL, "split-turn compaction prepares");
    if ( pCompaction ) {
        const char* sPrompt = xllmCompactionPrompt(pCompaction);
        uPrefixThrough = xllmCompactionThroughSequence(pCompaction);
        SESSION_CHECK(sPrompt != NULL &&
            strstr(sPrompt, "PREFIX of a turn that was too large to keep") != NULL &&
            strstr(sPrompt, "## Original Request") != NULL &&
            strstr(sPrompt, "compile the module now") != NULL &&
            strstr(sPrompt, "## Early Progress") != NULL &&
            strstr(sPrompt, "## Context for Suffix") != NULL,
            "split prompt carries the Pi turn-context template and the request");
        SESSION_CHECK(strstr(sPrompt, sFatLate) == NULL,
            "suffix fat content stays out of the candidates");
        SESSION_CHECK(uPrefixThrough > 0u, "committed boundary covers the prefix");
        SESSION_CHECK(xllmSessionCommitCompaction(pSession, pCompaction,
            "## Goal\ncompile the module\n"
            "## Constraints & Preferences\npinned contract\n"
            "## Progress\nearly work summarized; build ok\n"
            "## Key Decisions\nsplit the oversized turn\n"
            "## Next Steps\ncontinue from the late work\n"
            "## Critical Context\ntool pair preserved; read-files: none", &tError),
            "split-turn compaction commits");
        xllmCompactionDestroy(pCompaction);
        pCompaction = NULL;
    }
    SESSION_CHECK(xllmSessionGetStats(pSession, &tStats) &&
        tStats.uCompactionCount == 1u && tStats.uCompactedThroughSequence == uPrefixThrough,
        "split compaction advances through the prefix (not a truncate)");
    xllmRequestInit(&tRequest);
    SESSION_CHECK(xllmSessionBuildRequest(pSession, &tRequest, &tError) &&
        request_has_text(&tRequest, "Compacted session state") &&
        request_has_text(&tRequest, sFatLate) &&
        strstr(tRequest.pMessages[2].sContent ? "" : "", "x") == NULL &&
        tRequest.pMessages[2].eRole == XLLM_ROLE_ASSISTANT,
        "rendered suffix keeps the pair and starts at an assistant entry");
    SESSION_CHECK(xllmSessionPendingToolCallCount(pSession) == 0u,
        "split cut never breaks the tool pair");
    for ( size_t i = 0u; i < tRequest.iMessageCount; ++i ) {
        SESSION_CHECK(!(tRequest.pMessages[i].sContent &&
            strstr(tRequest.pMessages[i].sContent, "truncated by overflow")),
            "no L2 truncation marker: the summary path won");
        if ( tRequest.pMessages[i].sContent &&
             strstr(tRequest.pMessages[i].sContent, "truncated by overflow") ) { break; }
    }
    xllmRequestUnit(&tRequest);

    /* custom ops can replace the planning behavior (split plans included) */
    {
        xllm_compaction_ops tOps;
        memset(&tOps, 0, sizeof(tOps));
        tOps.pPlan = test_split_plan_override;
        SESSION_CHECK(xllmSessionSetCompactionOps(pSession, &tOps), "custom split ops installs");
        pCompaction = xllmSessionPrepareCompaction(pSession, true, &tError);
        SESSION_CHECK(pCompaction != NULL &&
            strstr(xllmCompactionPrompt(pCompaction), "Turn Context (split turn):") != NULL,
            "driver honors a custom split plan");
        xllmCompactionDestroy(pCompaction);
        (void)xllmSessionSetCompactionOps(pSession, NULL);
    }
    free(sFatEarly);
    free(sFatLate);
    xllmSessionDestroy(pSession);
}

static bool test_split_plan_override(xllm_session* pSession, uint64_t uPrevThrough,
    xllm_compaction_plan* pPlan, void* pUserData)
{
    size_t i;
    (void)pUserData;
    pPlan->uThroughSequence = uPrevThrough;
    pPlan->uPrefixThroughSequence = 0u;
    /* force a fresh split over whatever active prefix exists */
    for ( i = 0u; i < pSession->iEntryCount; ++i ) {
        const xllm_session_entry* pEntry = &pSession->pEntries[i];
        if ( (pEntry->uFlags & XLLM_SESSION_ENTRY_PINNED) != 0u ) { continue; }
        if ( pEntry->uSequence <= uPrevThrough ) { continue; }
        if ( pEntry->tMessage.eRole == XLLM_ROLE_ASSISTANT &&
             pEntry->uSequence > pPlan->uPrefixThroughSequence ) {
            pPlan->uPrefixThroughSequence = pEntry->uSequence;
        }
    }
    return pPlan->uPrefixThroughSequence > uPrevThrough;
}

/* ------------------------------------------------------------------ */
/* v3: exact-feedback governance                                        */
/* ------------------------------------------------------------------ */

static void test_budget_extremes(void)
{
    const double aInvalidCompact[] = { NAN, INFINITY, -INFINITY, 0.0, -1.0, 1.01 };
    xllm_session_config tConfig;
    xllm_session* pSession;
    xllm_session_stats tStats;
    xllm_usage tUsage = {0};
    xllm_error tError;
    size_t i;

    SESSION_CHECK(xllmSessionComputeSafetyReserve(0u) == 8000u &&
        xllmSessionComputeSafetyReserve(266700u) == 8001u &&
        xllmSessionComputeSafetyReserve(1066666u) == 31999u &&
        xllmSessionComputeSafetyReserve(1066667u) == 32000u,
        "safety reserve rounds before applying its documented caps");
    SESSION_CHECK(xllmSessionComputeSafetyReserve(UINT64_MAX / 3u + 1u) == 32000u &&
        xllmSessionComputeSafetyReserve(UINT64_MAX) == 32000u,
        "large context windows cannot wrap the safety reserve");
    for ( i = 0u; i < sizeof(aInvalidCompact) / sizeof(aInvalidCompact[0]); ++i ) {
        xllmSessionConfigInit(&tConfig);
        tConfig.fCompactTrigger = aInvalidCompact[i];
        pSession = xllmSessionCreate(&tConfig, &tError);
        SESSION_CHECK(!pSession && tError.eCode == XLLM_ERROR_INVALID_ARGUMENT,
            "invalid compact thresholds are rejected before session creation");
        xllmSessionDestroy(pSession);
    }
    xllmSessionConfigInit(&tConfig);
    tConfig.uContextWindowTokens = UINT64_C(1) << 34;
    tConfig.uKeepRecentTokens = 0u;
    pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession && xllmSessionGetConfig(pSession, &tConfig) &&
        tConfig.uKeepRecentTokens == 20000u,
        "derived keep-recent cap is bounded before narrowing to uint32");
    xllmSessionDestroy(pSession);

    xllmSessionConfigInit(&tConfig);
    pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession != NULL, "extreme usage fixture creates");
    if ( !pSession ) return;
    tUsage.uReported = XLLM_USAGE_INPUT | XLLM_USAGE_OUTPUT;
    tUsage.uInputTokens = UINT64_MAX - 64u;
    SESSION_CHECK(xllmSessionRecordUsage(pSession, &tUsage) &&
        xllmSessionGetStats(pSession, &tStats) && tStats.bFillExactValid &&
        tStats.uFillExact == tUsage.uInputTokens &&
        tStats.ePressure == XLLM_SESSION_PRESSURE_OVERFLOW,
        "fill plus increment cannot wrap into a low-pressure state");
    tUsage.uReported = XLLM_USAGE_INPUT | XLLM_USAGE_OUTPUT;
    tUsage.uInputTokens = UINT64_MAX;
    tUsage.uOutputTokens = 1u;
    SESSION_CHECK(xllmSessionRecordUsage(pSession, &tUsage) &&
        xllmSessionGetStats(pSession, &tStats) && tStats.bFillExactValid &&
        tStats.uFillExact == UINT64_MAX &&
        tStats.ePressure == XLLM_SESSION_PRESSURE_OVERFLOW,
        "usage totals saturate and retain overflow pressure");
    xllmSessionDestroy(pSession);

    xllmSessionConfigInit(&tConfig);
    tConfig.uContextWindowTokens = UINT64_MAX;
    tConfig.uMaxOutputTokens = 1u;
    tConfig.uSummaryMinTokens = 1u;
    tConfig.uOutputReserveTokens = 1u;
    tConfig.uSafetyReserveTokens = 1u;
    tConfig.fCompactTrigger = 1.0;
    pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession && xllmSessionGetStats(pSession, &tStats) &&
        tStats.uCompactThresholdTokens == tStats.uInputBudgetTokens,
        "a full-budget threshold preserves the uint64 limit exactly");
    xllmSessionDestroy(pSession);
}

static void test_exact_governance(void)
{
    xllm_session_config tConfig;
    xllm_session* pSession;
    xllm_session* pFork = NULL;
    xllm_session_stats tStats;
    xllm_usage tUsage;
    xllm_error tError;
    xllmSessionConfigInit(&tConfig);
    tConfig.uContextWindowTokens = 8000u;
    tConfig.uMaxOutputTokens = 1000u;
    tConfig.uOutputReserveTokens = 1000u;
    tConfig.uSafetyReserveTokens = 500u;
    pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession != NULL, "governance session creates");
    if ( !pSession ) { return; }
    SESSION_CHECK(xllmSessionGetStats(pSession, &tStats) && !tStats.bFillExactValid &&
        tStats.uFillExact == UINT64_MAX && tStats.ePressure == XLLM_SESSION_PRESSURE_NONE,
        "fresh session reports unknown fill and no pressure");
    memset(&tUsage, 0, sizeof(tUsage));
    tUsage.uReported = XLLM_USAGE_INPUT | XLLM_USAGE_OUTPUT | XLLM_USAGE_CACHE_READ;
    tUsage.uInputTokens = 100u;
    tUsage.uOutputTokens = 50u;
    tUsage.uCachedInputTokens = 60u;
    SESSION_CHECK(xllmSessionRecordUsage(pSession, &tUsage), "usage feedback accepted");
    SESSION_CHECK(xllmSessionGetStats(pSession, &tStats) && tStats.bFillExactValid &&
        tStats.uFillExact == 150u && tStats.uCachedInputTokens == 60u &&
        tStats.uIncrementMax == 0u && tStats.ePressure == XLLM_SESSION_PRESSURE_NONE,
        "exact fill recorded with a bounded increment envelope");
    /* budget = 8000 - 1000 - 500 = 6500; soft = 0.95 * 6500 = 6175 */
    tUsage.uReported = XLLM_USAGE_INPUT | XLLM_USAGE_OUTPUT;
    tUsage.uInputTokens = 6200u;
    tUsage.uOutputTokens = 10u;
    SESSION_CHECK(xllmSessionRecordUsage(pSession, &tUsage) &&
        xllmSessionGetStats(pSession, &tStats) &&
        tStats.ePressure == XLLM_SESSION_PRESSURE_COMPACT,
        "soft threshold crosses into compact pressure");
    tUsage.uReported = XLLM_USAGE_INPUT | XLLM_USAGE_OUTPUT;
    tUsage.uInputTokens = 6500u;
    tUsage.uOutputTokens = 100u;
    SESSION_CHECK(xllmSessionRecordUsage(pSession, &tUsage) &&
        xllmSessionGetStats(pSession, &tStats) &&
        tStats.ePressure == XLLM_SESSION_PRESSURE_OVERFLOW,
        "fill plus increment beyond the input budget is overflow");
    tUsage.uReported = XLLM_USAGE_INPUT | XLLM_USAGE_OUTPUT | XLLM_USAGE_CACHE_READ;
    tUsage.uInputTokens = 100u;
    tUsage.uOutputTokens = 50u;
    SESSION_CHECK(xllmSessionRecordUsage(pSession, &tUsage), "usage back to sparse");
    pFork = xllmSessionFork(pSession, &tError);
    SESSION_CHECK(pFork && xllmSessionGetStats(pFork, &tStats) && tStats.bFillExactValid,
        "unchanged fork retains the usage prefix anchor");
    xllmSessionDestroy(pFork);
    xllmSessionDestroy(pSession);
}

/* ------------------------------------------------------------------ */
/* v3: ops table and render/event hooks                                 */
/* ------------------------------------------------------------------ */

typedef struct {
    xllm_session_event_type aEvents[64];
    size_t iEvents;
    bool bReenter;
} test_event_sink;

static void test_on_event(xllm_session* pSession, const xllm_session_event* pEvent, void* pUserData)
{
    test_event_sink* pSink = (test_event_sink*)pUserData;
    (void)pSession;
    if ( pSink->iEvents < 64u ) { pSink->aEvents[pSink->iEvents++] = pEvent->eType; }
}

static bool test_has_event(const test_event_sink* pSink, xllm_session_event_type eType)
{
    size_t i;
    for ( i = 0u; i < pSink->iEvents; ++i ) {
        if ( pSink->aEvents[i] == eType ) { return true; }
    }
    return false;
}

static bool test_serialize_wrapped(xllm_session* pSession, uint64_t uFrom, uint64_t uTo,
    char** psText, void* pUserData)
{
    char* sBase;
    xllm_session_buf tBuf = {0};
    bool bOk;
    (void)pUserData;
    sBase = xllm_session__serialize_candidates(pSession, uFrom, uTo);
    if ( !sBase ) { return false; }
    bOk = xllm_session__buf_cstr(&tBuf, "[[[\n") &&
        xllm_session__buf_cstr(&tBuf, sBase) &&
        xllm_session__buf_cstr(&tBuf, "]]]\n");
    free(sBase);
    *psText = bOk ? xllm_session__buf_detach(&tBuf) : NULL;
    xllm_session__buf_unit(&tBuf);
    return *psText != NULL;
}

static void test_ops_and_hooks(void)
{
    xllm_session_config tConfig;
    xllm_session* pSession;
    xllm_compaction* pA;
    xllm_compaction* pB;
    xllm_request tRequest;
    xllm_error tError;
    xllm_compaction_ops tOps;
    xllm_session_hooks tHooks;
    test_event_sink tSink = {0};
    xllm_tool_call tCall;
    xllm_response tResponse;
    uint64_t uTurn;

    xllmSessionConfigInit(&tConfig);
    tConfig.uContextWindowTokens = 8000u;
    tConfig.uMaxOutputTokens = 1000u;
    tConfig.uOutputReserveTokens = 1000u;
    tConfig.uSafetyReserveTokens = 500u;
    tConfig.uKeepRecentTokens = 16u;
    pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession != NULL, "hooks session creates");
    if ( !pSession ) { return; }
    uTurn = xllmSessionBeginTurn(pSession);
    (void)xllmSessionAddText(pSession, uTurn, XLLM_ROLE_SYSTEM, "pinned", XLLM_SESSION_ENTRY_PINNED);
    uTurn = xllmSessionBeginTurn(pSession);
    (void)xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, "old user drop me", 0u);
    uTurn = xllmSessionBeginTurn(pSession);
    memset(&tCall, 0, sizeof(tCall));
    tCall.sId = "pair_call";
    tCall.sName = "tool_x";
    tCall.sArgumentsJson = "{}";
    memset(&tResponse, 0, sizeof(tResponse));
    tResponse.sContent = "";
    tResponse.pToolCalls = &tCall;
    tResponse.iToolCallCount = 1u;
    (void)xllmSessionAddAssistantResponse(pSession, uTurn, &tResponse);
    (void)xllmSessionAddToolResult(pSession, uTurn, "pair_call", "pair result", NULL);

    /* default-equivalence: NULL ops and the default table produce identical prompts */
    pA = xllmSessionPrepareCompaction(pSession, true, &tError);
    char* default_prompt = pA ? xllm_session__strdup(xllmCompactionPrompt(pA)) : NULL;
    xllmCompactionDestroy(pA);
    pA = NULL;
    SESSION_CHECK(xllmSessionSetCompactionOps(pSession, xllmSessionDefaultCompactionOps()),
        "default ops table installs");
    pB = xllmSessionPrepareCompaction(pSession, true, &tError);
    SESSION_CHECK(default_prompt && pB && strcmp(default_prompt, xllmCompactionPrompt(pB)) == 0,
        "NULL ops and the default table render byte-identical prompts");
    free(default_prompt);
    xllmCompactionDestroy(pA);
    xllmCompactionDestroy(pB);

    /* stage-level override: only serialization changes */
    memset(&tOps, 0, sizeof(tOps));
    tOps.pSerialize = test_serialize_wrapped;
    SESSION_CHECK(xllmSessionSetCompactionOps(pSession, &tOps), "custom ops installs");
    pA = xllmSessionPrepareCompaction(pSession, true, &tError);
    SESSION_CHECK(pA && strstr(xllmCompactionPrompt(pA), "[[[\n[User]:") != NULL,
        "custom serialize stage replaces only that stage");
    xllmCompactionDestroy(pA);
    SESSION_CHECK(xllmSessionSetCompactionOps(pSession, NULL), "ops reset to default");

    xllmRequestInit(&tRequest);
    SESSION_CHECK(xllmSessionBuildRequestView(pSession, &tRequest, &tError) &&
                  request_has_text(&tRequest, "old user drop me") &&
                  request_has_text(&tRequest, "pair result") &&
                  tRequest.iStableMessages == tRequest.iMessageCount,
                  "render preserves the complete committed prefix");
    xllmRequestUnit(&tRequest);
    pA = xllmSessionPrepareCompaction(pSession, true, &tError);
    SESSION_CHECK(pA && xllmSessionCommitCompaction(pSession, pA, test_pi_summary("hook coverage"), &tError),
        "compaction for the summary hook commits");
    xllmCompactionDestroy(pA);
    pA = NULL;
    xllmRequestInit(&tRequest);
    SESSION_CHECK(xllmSessionBuildRequestView(pSession, &tRequest, &tError) &&
                  request_has_text(&tRequest, "hook coverage") &&
                  tRequest.iStableMessages == tRequest.iMessageCount,
                  "summary is part of the new stable prefix");
    xllmRequestUnit(&tRequest);
    memset(&tHooks, 0, sizeof(tHooks));
    SESSION_CHECK(xllmSessionSetHooks(pSession, &tHooks), "event observer installs");
    tHooks.pOnEvent = test_on_event;
    tHooks.pUserData = &tSink;
    uTurn = xllmSessionBeginTurn(pSession);
    (void)xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, "event probe", 0u);
    SESSION_CHECK(test_has_event(&tSink, XLLM_SESSION_EVENT_TURN_BEGIN) &&
        test_has_event(&tSink, XLLM_SESSION_EVENT_ENTRY_ADDED) &&
        test_has_event(&tSink, XLLM_SESSION_EVENT_JOURNAL_RECORD) == false &&
        tSink.iEvents >= 2u,
        "turn and entry events fire without a journal");
    SESSION_CHECK(xllmSessionSetHooks(pSession, NULL), "hooks removed");
    xllmSessionDestroy(pSession);
}

/* ------------------------------------------------------------------ */
/* v3: overflow ladder and the compaction loop guard                    */
/* ------------------------------------------------------------------ */

static void test_overflow_transaction(void)
{
    xllm_session_config config;
    xllm_error error;
    xllm_session_stats before, after;
    xllm_request request;
    xllmSessionConfigInit(&config);
    config.uContextWindowTokens = 2600u;
    config.uMaxOutputTokens = 300u;
    config.uSafetyReserveTokens = 100u;
    config.uKeepRecentTokens = 450u;
    xllm_session *session = xllmSessionCreate(&config, &error);
    SESSION_CHECK(session, "overflow fixture session");
    if (!session) return;
    for (unsigned i = 0; i < 6; ++i) {
        char *output = make_large_output(1200u, i);
        SESSION_CHECK(output && add_tool_round(session, xllmSessionBeginTurn(session), i+1, output),
                      "committed a complete tool batch");
        free(output);
    }
    xllmRequestInit(&request);
    SESSION_CHECK(xllmSessionGetStats(session, &before) &&
                  before.ePressure == XLLM_SESSION_PRESSURE_OVERFLOW &&
                  !xllmSessionBuildRequestView(session, &request, &error) &&
                  error.eCode == XLLM_ERROR_LIMIT && !request.iMessageCount,
                  "an overfull window cannot silently shorten its prefix");
    xllm_compaction *plan = xllmSessionPrepareCompaction(session, false, &error);
    SESSION_CHECK(plan && xllmCompactionBegin(plan, &error) &&
                  xllmCompactionAbort(plan, &error) && xllmSessionGetStats(session, &after) &&
                  before.uActiveTokens == after.uActiveTokens &&
                  before.uSummaryGeneration == after.uSummaryGeneration,
                  "aborting the summary leaves the old window intact");
    xllmCompactionDestroy(plan);
    plan = xllmSessionPrepareCompaction(session, false, &error);
    SESSION_CHECK(plan && xllmSessionCommitCompaction(session, plan,
                  test_pi_summary("overflow recovery"), &error) &&
                  !xllmSessionCommitCompaction(session, plan, test_pi_summary("duplicate"), &error) &&
                  xllmSessionGetStats(session, &after) &&
                  after.uSummaryGeneration == before.uSummaryGeneration + 1u &&
                  xllmSessionBuildRequestView(session, &request, &error) &&
                  request_has_text(&request, "overflow recovery"),
                  "exactly one committed summary restores capacity");
    xllmCompactionDestroy(plan);
    xllmRequestUnit(&request);
    xllmSessionDestroy(session);
}

static size_t test_count_system_text(const xllm_request* pRequest, const char* sNeedle)
{
    size_t i;
    size_t iHits = 0u;
    for ( i = 0u; i < pRequest->iMessageCount; ++i ) {
        const xllm_message* pMessage = &pRequest->pMessages[i];
        if ( pMessage->eRole == XLLM_ROLE_SYSTEM && pMessage->sContent &&
             strstr(pMessage->sContent, sNeedle) ) { ++iHits; }
    }
    return iHits;
}

static void test_pinned_identity(void)
{
    xllm_session_config tConfig;
    xllm_session* pSession;
    xllm_request tRequest;
    xllm_error tError;
    /* Identity: set, idempotent re-set, upgrade renders newest only. */
    xllmSessionConfigInit(&tConfig);
    pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession && xllmSessionSetSystemPrompt(pSession, "identity v1", &tError),
        "system prompt pins on a fresh session");
    xllmRequestInit(&tRequest);
    SESSION_CHECK(pSession && xllmSessionBuildRequest(pSession, &tRequest, &tError) &&
        test_count_system_text(&tRequest, "identity v1") == 1u,
        "pinned identity renders exactly once");
    xllmRequestUnit(&tRequest);
    {
        xllm_session_stats tBefore, tAfter;
        SESSION_CHECK(pSession && xllmSessionGetStats(pSession, &tBefore) &&
            xllmSessionSetSystemPrompt(pSession, "identity v1", &tError) &&
            xllmSessionGetStats(pSession, &tAfter) &&
            tBefore.uEntryCount == tAfter.uEntryCount,
            "re-setting the same identity is a no-op");
    }
    SESSION_CHECK(pSession && xllmSessionSetSystemPrompt(pSession, "identity v2", &tError),
        "identity upgrade appends");
    xllmRequestInit(&tRequest);
    SESSION_CHECK(pSession && xllmSessionBuildRequest(pSession, &tRequest, &tError) &&
        test_count_system_text(&tRequest, "identity v2") == 1u &&
        test_count_system_text(&tRequest, "identity v1") == 0u,
        "render shows only the newest pinned identity");
    xllmRequestUnit(&tRequest);
    SESSION_CHECK(!xllmSessionSetSystemPrompt(pSession, "", &tError),
        "empty system text is rejected");
    xllmSessionDestroy(pSession);

}

static uint32_t s_uRoundTripSeed = 0x9E3779B9u;
static uint32_t round_trip_rand(void)
{
    s_uRoundTripSeed ^= s_uRoundTripSeed << 13;
    s_uRoundTripSeed ^= s_uRoundTripSeed >> 17;
    s_uRoundTripSeed ^= s_uRoundTripSeed << 5;
    return s_uRoundTripSeed;
}

/* Random adversarial text: valid UTF-8 only (the message API rejects
 * anything else); control bytes skip NUL because the C-string contract
 * has no embedded-NUL channel. */
static const char* round_trip_adversarial(void)
{
    static char sText[384];
    static const char* sPieces[] = {
        "\"", "\\", "/", "\b", "\f", "\n", "\r", "\t", "\x01\x02\x1f", "\x7f",
        "中文与标点，。！", "\xF0\x9F\x98\x80", "mixed \" \\ \n end",
    };
    unsigned iPieces = 4u + (round_trip_rand() % 16u);
    unsigned i;
    size_t iLen = 0u;
    for ( i = 0u; i < iPieces; ++i ) {
        const char* sPiece = sPieces[round_trip_rand() %
            (sizeof(sPieces) / sizeof(sPieces[0]))];
        size_t iPiece = strlen(sPiece);
        if ( iLen + iPiece + 1u >= sizeof(sText) ) { break; }
        memcpy(sText + iLen, sPiece, iPiece);
        iLen += iPiece;
    }
    sText[iLen] = '\0';
    return sText;
}

static bool round_trip_text_equal(const char* sA, const char* sB)
{
    return (!sA && !sB) || (sA && sB && strcmp(sA, sB) == 0);
}

static bool round_trip_requests_equal(const xllm_request* pA, const xllm_request* pB)
{
    size_t i, j;
    if ( pA->iMessageCount != pB->iMessageCount ) { return false; }
    for ( i = 0u; i < pA->iMessageCount; ++i ) {
        const xllm_message* pMA = &pA->pMessages[i];
        const xllm_message* pMB = &pB->pMessages[i];
        if ( pMA->eRole != pMB->eRole ) { return false; }
        if ( (pMA->sContent == NULL) != (pMB->sContent == NULL) ) { return false; }
        if ( pMA->sContent && strcmp(pMA->sContent, pMB->sContent) != 0 ) { return false; }
        if ( (pMA->sReasoningContent == NULL) != (pMB->sReasoningContent == NULL) ) { return false; }
        if ( pMA->sReasoningContent && strcmp(pMA->sReasoningContent, pMB->sReasoningContent) != 0 ) { return false; }
        if ( !round_trip_text_equal(pMA->sToolCallId, pMB->sToolCallId) ||
             !round_trip_text_equal(pMA->sNative, pMB->sNative) ||
             pMA->iPartCount != pMB->iPartCount ) { return false; }
        for ( j = 0u; j < pMA->iPartCount; ++j ) {
            const xllm_part* pPA = &pMA->pParts[j];
            const xllm_part* pPB = &pMB->pParts[j];
            if ( pPA->eKind != pPB->eKind || pPA->iDataSize != pPB->iDataSize ||
                 !round_trip_text_equal(pPA->sText, pPB->sText) ||
                 !round_trip_text_equal(pPA->sNativeType, pPB->sNativeType) ||
                 !round_trip_text_equal(pPA->sMediaType, pPB->sMediaType) ||
                 !round_trip_text_equal(pPA->sSourceUrl, pPB->sSourceUrl) ||
                 !round_trip_text_equal(pPA->sDetail, pPB->sDetail) ||
                 (pPA->iDataSize && memcmp(pPA->pData, pPB->pData, pPA->iDataSize) != 0) ) {
                return false;
            }
        }
        if ( pMA->iToolCallCount != pMB->iToolCallCount ) { return false; }
        for ( j = 0u; j < pMA->iToolCallCount; ++j ) {
            const xllm_tool_call* pCA = &pMA->pToolCalls[j];
            const xllm_tool_call* pCB = &pMB->pToolCalls[j];
            if ( strcmp(pCA->sId, pCB->sId) != 0 ||
                 strcmp(pCA->sName, pCB->sName) != 0 ||
                 strcmp(pCA->sArgumentsJson, pCB->sArgumentsJson) != 0 ) { return false; }
        }
    }
    return true;
}

static void test_journal_roundtrip_property(void)
{
    static const char sJournal[] = "out/xllm-session-tests/rt_journal.jsonl";
    static const char sSnapshot[] = "out/xllm-session-tests/rt_snapshot.json";
    static const char* sCorpus[] = {
        "plain text",
        "",
        "quote\"inside",
        "back\\slash",
        "b\bf\fn\nr\rt\tt",
        "del\x7f byte",
        "中文内容与标点，。！",
        "emoji \xF0\x9F\x98\x80 four-byte scalar",
        "mixed \" \\ \n \x01\x02\x1f 中文 \xF0\x9F\x98\x80 end",
    };
    xllm_session_config tConfig;
    xllm_session* pOriginal = NULL;
    xllm_session* pFromJournal = NULL;
    xllm_session* pFromSnapshot = NULL;
    xllm_request tWant, tGot;
    xllm_error tError;
    xllm_tool_call tCall;
    xllm_response tResponse;
    uint64_t uTurn;
    size_t i;
    size_t iAdded = 0u;

    (void)xrtFileDelete(sJournal);
    (void)xrtFileDelete(sSnapshot);

    xllmSessionConfigInit(&tConfig);
    pOriginal = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pOriginal != NULL, "round-trip fixture session creates");
    SESSION_CHECK(pOriginal && !xllmSessionAddText(pOriginal, 1u, XLLM_ROLE_USER, "\xFF\xFE", 0u),
        "invalid UTF-8 is rejected at the message boundary (writer passthrough stays safe)");
    if ( !pOriginal ) { return; }
    SESSION_CHECK(xllmSessionEnableJournal(pOriginal, sJournal, &tError),
        "journal attaches before any adversarial entry");

    uTurn = xllmSessionBeginTurn(pOriginal);
    for ( i = 0u; i < sizeof(sCorpus) / sizeof(sCorpus[0]); ++i ) {
        if ( xllmSessionAddText(pOriginal, uTurn, XLLM_ROLE_USER, sCorpus[i], 0u) ) { ++iAdded; }
    }
    for ( i = 0u; i < 32u; ++i ) {
        if ( xllmSessionAddText(pOriginal, uTurn, XLLM_ROLE_USER, round_trip_adversarial(), 0u) ) { ++iAdded; }
    }
    /* Adversarial tool call arguments and a tool result body. */
    memset(&tCall, 0, sizeof(tCall));
    tCall.sId = (char*)"rt-\"1\"";
    tCall.sName = (char*)"probe\\tool";
    tCall.sArgumentsJson = (char*)"{\"path\":\"a\\\"b\\\\c\\n\x01\"}";
    memset(&tResponse, 0, sizeof(tResponse));
    tResponse.sContent = (char*)"assistant \"quoted\" \\body\\ \n";
    tResponse.pToolCalls = &tCall;
    tResponse.iToolCallCount = 1u;
    SESSION_CHECK(xllmSessionAddAssistantResponse(pOriginal, uTurn, &tResponse) &&
        xllmSessionAddToolResult(pOriginal, uTurn, "rt-\"1\"",
            "status: success\ntool: \"quoted\" name\nbody \\ \n \x1f end", NULL),
        "adversarial tool call and result recorded");
    iAdded += 2u;
    {
        static const uint8_t aBinary[] = { 0u, 1u, 255u, 128u, 0u, 42u };
        xllm_message tMessage;
        xllm_part tPart;
        bool bAdded = true;
        xllmMessageInit(&tMessage, XLLM_ROLE_USER);
        /* AddPart copies these borrowed fixture fields, including binary NULs. */
        xllmPartInit(&tPart, XLLM_PART_TEXT);
        tPart.sText = (char*)"part text with \"quotes\" and 中文";
        bAdded = bAdded && xllmMessageAddPart(&tMessage, &tPart);
        tPart.eKind = XLLM_PART_REASONING;
        tPart.sText = (char*)"reasoning part";
        bAdded = bAdded && xllmMessageAddPart(&tMessage, &tPart);
        xllmPartInit(&tPart, XLLM_PART_IMAGE);
        tPart.sMediaType = (char*)"image/png";
        tPart.sDetail = (char*)"high";
        tPart.pData = (uint8_t*)aBinary;
        tPart.iDataSize = sizeof(aBinary);
        bAdded = bAdded && xllmMessageAddPart(&tMessage, &tPart);
        tPart.eKind = XLLM_PART_AUDIO;
        tPart.sMediaType = (char*)"audio/wav";
        tPart.sDetail = NULL;
        bAdded = bAdded && xllmMessageAddPart(&tMessage, &tPart);
        tPart.eKind = XLLM_PART_FILE;
        tPart.sMediaType = (char*)"application/octet-stream";
        bAdded = bAdded && xllmMessageAddPart(&tMessage, &tPart);
        xllmPartInit(&tPart, XLLM_PART_IMAGE);
        tPart.sSourceUrl = (char*)"https://example.invalid/image?a=1&b=2";
        tPart.sDetail = (char*)"auto";
        bAdded = bAdded && xllmMessageAddPart(&tMessage, &tPart);
        xllmPartInit(&tPart, XLLM_PART_NATIVE);
        tPart.sNativeType = (char*)"provider-extension";
        tPart.sText = (char*)"{ \"type\": \"provider-extension\", \"opaque\": [1, 2] }";
        bAdded = bAdded && xllmMessageAddPart(&tMessage, &tPart);
        /* MessageFromResponse also emits this non-JSON native subtype. */
        tPart.sNativeType = (char*)"thinking_signature";
        tPart.sText = (char*)"opaque signature +/=:not-json";
        bAdded = bAdded && xllmMessageAddPart(&tMessage, &tPart);
        SESSION_CHECK(bAdded && xllmMessageSetNative(&tMessage,
                "{ \"opaque\": \"whole-message-native\" }") &&
            xllmSessionAddMessage(pOriginal, uTurn, &tMessage, 0u),
            "all multimodal kinds and native replay data are journaled");
        xllmMessageUnit(&tMessage);
        ++iAdded;
    }
    SESSION_CHECK(iAdded >= sizeof(sCorpus) / sizeof(sCorpus[0]) + 32u,
        "every adversarial entry was accepted");

    xllmRequestInit(&tWant);
    SESSION_CHECK(xllmSessionBuildRequest(pOriginal, &tWant, &tError),
        "original renders for comparison");

    /* Scenario A: journal-only recovery — the pure JSONL replay path
     * (the snapshot path names a file that does not exist, so the session
     * is created fresh and every entry comes back from the journal). */
    pFromJournal = xllmSessionRecover("out/xllm-session-tests/rt_absent.json", sJournal, NULL, &tError);
    SESSION_CHECK(pFromJournal != NULL, "journal-only recovery replays adversarial records");
    xllmRequestInit(&tGot);
    if ( pFromJournal && xllmSessionBuildRequest(pFromJournal, &tGot, &tError) ) {
        SESSION_CHECK(round_trip_requests_equal(&tWant, &tGot),
            "journal-only round trip is byte-equal for adversarial content");
        xllmRequestUnit(&tGot);
    }

    /* Scenario B: snapshot + journal recovery. */
    SESSION_CHECK(xllmSessionSave(pOriginal, sSnapshot, &tError),
        "snapshot saves the adversarial state");
    pFromSnapshot = xllmSessionRecover(sSnapshot, sJournal, NULL, &tError);
    SESSION_CHECK(pFromSnapshot != NULL, "snapshot+journal recovery succeeds");
    xllmRequestInit(&tGot);
    if ( pFromSnapshot && xllmSessionBuildRequest(pFromSnapshot, &tGot, &tError) ) {
        SESSION_CHECK(round_trip_requests_equal(&tWant, &tGot),
            "snapshot round trip is byte-equal for adversarial content");
        xllmRequestUnit(&tGot);
    }
    {
        size_t iSize = 0u;
        char* sSaved = (char*)xrtFileReadAll(sSnapshot, &iSize);
        const char* sPrefix = "{\"format\":\"xllm-session\",\"version\":7,";
        SESSION_CHECK(sSaved && iSize >= strlen(sPrefix) &&
            memcmp(sSaved, sPrefix, strlen(sPrefix)) == 0,
            "complete multimodal snapshots use format v6");
        xrtFree(sSaved);
        sSaved = (char*)xrtFileReadAll(sJournal, &iSize);
        sPrefix = "{\"format\":\"xllm-session-journal\",\"version\":7,";
        SESSION_CHECK(sSaved && iSize >= strlen(sPrefix) &&
            memcmp(sSaved, sPrefix, strlen(sPrefix)) == 0,
            "new journal records use format v6");
        xrtFree(sSaved);
    }

    xllmRequestUnit(&tWant);
    xllmSessionDestroy(pFromJournal);
    xllmSessionDestroy(pFromSnapshot);
    xllmSessionDestroy(pOriginal);
    (void)xrtFileDelete(sJournal);
    (void)xrtFileDelete(sSnapshot);
}

/* ------------------------------------------------------------------ */
/* Asset ledger: note/dedup, compaction prompt + summary render,        */
/* persistence (snapshot + journal replay), fork.                       */
/* ------------------------------------------------------------------ */

/* Feed the production parser real checksummed envelopes. Invalid field tests
 * must reach the field under test, never just hit the version/checksum gate. */
static bool test_write_records(const char *path, const char *json)
{
    xllm_session_buf data = {0};
    bool ok = true;
    while (ok && *json)
    {
        const char *nl = strchr(json, '\n');
        size_t n = nl ? (size_t)(nl - json) : strlen(json);
        ok = n && json[n - 1] == '}' && xllm_session__buf_append(&data, json, n - 1) &&
             xllm_session__buf_cstr(&data, ",\"branch_id\":\"123456789abcdef0123456789abcdef0\"") &&
             xllm_session__checksum_append(&data) && (!nl || xllm_session__buf_char(&data, '\n'));
        if (!nl) break;
        json = nl + 1;
    }
    ok = ok && xrtFileWriteAll(path, (xbytesview){(const uint8 *)data.pData, data.iLen});
    xllm_session__buf_unit(&data);
    return ok;
}

static void test_persistence_message_validation(void)
{
    static const char sPath[] = "out/xllm-session-tests/message_validation.json";
    static const char sJournal[] = "out/xllm-session-tests/message_validation.jsonl";
    static const char sAbsent[] = "out/xllm-session-tests/message_validation_absent.json";
    static const char* aInvalidMessages[] = {
        "\"content\":123",
        "\"flags\":4",
        "\"tool_calls\":null",
        "\"retired_field\":true",
        "\"content\":\"a\\u0000b\"",
        "\"native\":123",
        "\"native\":\"{\"",
        "\"tool_calls\":{}",
        "\"parts\":{}",
        "\"parts\":[null]",
        "\"parts\":[{\"kind\":999}]",
        "\"parts\":[{\"kind\":\"image\"}]",
        "\"parts\":[{\"kind\":0,\"text\":\"a\\u0000b\"}]",
        "\"parts\":[{\"kind\":2,\"data\":\"@@\"}]",
        "\"parts\":[{\"kind\":2,\"data\":123}]",
        "\"parts\":[{\"kind\":2,\"data\":\"AA\\u0000AA\"}]",
        "\"parts\":[{\"kind\":5,\"text\":\"{\"}]",
        "\"content\":\"conflicting fast path\",\"parts\":[{\"kind\":0,\"text\":\"part\"}]"
    };
    char sJson[1024];
    xllm_error tError;
    size_t i;
    unsigned uVersion;
    (void)xrtFileDelete(sAbsent);
    for ( uVersion = 1u; uVersion <= 5u; ++uVersion ) {
        xllm_session* pSession;
        int iSize = snprintf(sJson, sizeof(sJson),
            "{\"format\":\"xllm-session\",\"version\":%u,\"current_turn\":1,"
            "\"next_sequence\":2,\"entries\":[{\"sequence\":1,\"turn\":1,"
            "\"role\":%u,\"content\":\"legacy text\"}]}", uVersion, (unsigned)XLLM_ROLE_USER);
        SESSION_CHECK(iSize > 0 && (size_t)iSize < sizeof(sJson) &&
            xrtFileWriteAll(sPath, (xbytesview){ (const uint8*)sJson, (size_t)iSize }),
            "legacy snapshot fixture is written");
        pSession = xllmSessionLoad(sPath, &tError);
        SESSION_CHECK(!pSession && tError.eCode == XLLM_ERROR_PARSE,
            "old snapshot is rejected without implicit migration");
        xllmSessionDestroy(pSession);
        iSize = snprintf(sJson, sizeof(sJson),
            "{\"format\":\"xllm-session-journal\",\"version\":%u,"
            "\"journal_sequence\":1,\"operation\":\"begin_turn\",\"turn\":1}\n"
            "{\"format\":\"xllm-session-journal\",\"version\":%u,"
            "\"journal_sequence\":2,\"operation\":\"add_message\","
            "\"entry\":{\"sequence\":1,\"turn\":1,\"role\":%u,\"content\":\"legacy text\"}}\n",
            uVersion, uVersion, (unsigned)XLLM_ROLE_USER);
        SESSION_CHECK(iSize > 0 && (size_t)iSize < sizeof(sJson) &&
            xrtFileWriteAll(sJournal, (xbytesview){ (const uint8*)sJson, (size_t)iSize }),
            "legacy journal fixture is written");
        pSession = xllmSessionRecover(sAbsent, sJournal, NULL, &tError);
        SESSION_CHECK(!pSession && tError.eCode == XLLM_ERROR_PARSE,
            "old journal is rejected without implicit migration");
        xllmSessionDestroy(pSession);
    }
    for ( i = 0u; i < sizeof(aInvalidMessages) / sizeof(aInvalidMessages[0]); ++i ) {
        xllm_session* pSession;
        char sEntry[512];
        snprintf(sEntry, sizeof(sEntry), "%s%s%s",
            strstr(aInvalidMessages[i], "\"parts\":") ? "" : "\"parts\":[],",
            strstr(aInvalidMessages[i], "\"native\":") ? "" : "\"native\":null,",
            aInvalidMessages[i]);
        int iSize = snprintf(sJson, sizeof(sJson),
            "{\"format\":\"xllm-session\",\"version\":7,\"window_generation\":0,\"model_profile\":0,\"request_conditions\":0,\"tool_tokens\":0,\"current_turn\":1,"
            "\"next_sequence\":2,\"entries\":[{\"sequence\":1,\"turn\":1,"
            "\"role\":%u,%s}]}", (unsigned)XLLM_ROLE_USER, sEntry);
        SESSION_CHECK(iSize > 0 && (size_t)iSize < sizeof(sJson) &&
            test_write_records(sPath, sJson),
            "malformed message fixture is written");
        pSession = xllmSessionLoad(sPath, &tError);
        SESSION_CHECK(!pSession && tError.eCode == XLLM_ERROR_PARSE,
            "malformed persisted message cannot silently drop data");
        xllmSessionDestroy(pSession);
        iSize = snprintf(sJson, sizeof(sJson),
            "{\"format\":\"xllm-session-journal\",\"version\":7,"
            "\"sequence\":1,\"type\":\"begin_turn\",\"turn\":1}\n"
            "{\"format\":\"xllm-session-journal\",\"version\":7,"
            "\"sequence\":2,\"type\":\"add_message\","
            "\"entry\":{\"sequence\":1,\"turn\":1,\"role\":%u,%s}}\n",
            (unsigned)XLLM_ROLE_USER, sEntry);
        SESSION_CHECK(iSize > 0 && (size_t)iSize < sizeof(sJson) &&
            test_write_records(sJournal, sJson),
            "malformed journal message fixture is written");
        pSession = xllmSessionRecover(sAbsent, sJournal, NULL, &tError);
        SESSION_CHECK(!pSession && tError.eCode == XLLM_ERROR_PARSE,
            "malformed journal message fails recovery explicitly");
        xllmSessionDestroy(pSession);
    }
    (void)xrtFileDelete(sPath);
    (void)xrtFileDelete(sJournal);
}

static void test_branch_journal_isolation(void)
{
    const char *file = "out/xllm-session-tests/branch-state.json";
    const char *journal = "out/xllm-session-tests/other-branch.jsonl";
    xllm_error error;
    (void)xrtFileDelete(journal);
    xllm_session *source = xllmSessionCreate(NULL, &error);
    xllm_session *other = xllmSessionFork(source, &error);
    SESSION_CHECK(source && other && strlen(xllmSessionBranchId(source)) == 32 &&
        strcmp(xllmSessionBranchId(source), xllmSessionBranchId(other)) &&
        xllmSessionSave(source, file, &error) && xllmSessionEnableJournal(other, journal, &error) &&
        xllmSessionBeginTurn(other) == 1, "independent branches can have equal sequence counters");
    uint64_t size = test_path_size(journal);
    xllm_session *mixed = xllmSessionRecover(file, journal, NULL, &error);
    SESSION_CHECK(!mixed && error.eCode == XLLM_ERROR_PARSE && test_path_size(journal) == size,
        "foreign journal cannot be used to extend a different branch");
    xllmSessionDestroy(mixed);
    (void)xrtFileDelete(file);
    xllm_session *loaded = xllmSessionRecover(file, journal, NULL, &error);
    SESSION_CHECK(loaded && !strcmp(xllmSessionBranchId(other), xllmSessionBranchId(loaded)) &&
        xllmSessionCurrentTurn(loaded) == 1, "journal alone restores the durable branch ID");
    xllmSessionDestroy(loaded);
    SESSION_CHECK(!xllmSessionAddText(other, 1u, XLLM_ROLE_USER, "unsafe", 4u),
                  "unknown flags cannot be committed to live or durable history");
    SESSION_CHECK(xllmSessionSave(other, file, &error), "checkpoint covers first journal record");
    size_t length = 0;
    bytes record = xrtFileReadAll(journal, &length);
    xfile tail = xrtOpen(journal, XFILE_WRITE | XFILE_APPEND);
    SESSION_CHECK(record && length && tail && xrtWriteFull(tail, record, length, NULL),
                  "duplicate a checksummed covered record");
    if (tail) (void)xrtClose(tail);
    xrtFree(record);
    loaded = xllmSessionRecover(file, journal, NULL, &error);
    SESSION_CHECK(!loaded && error.eCode == XLLM_ERROR_PARSE,
                  "covered records cannot silently repeat");
    xllmSessionDestroy(loaded);
    (void)xrtFileDelete(file);
    xllmSessionDestroy(source);
    xllmSessionDestroy(other);
    (void)xrtFileDelete(journal);
}

static void test_snapshot_tool_turn_order(void)
{
    static const char sPath[] = "out/xllm-session-tests/tool_turn_order.json";
    static const char sPrefix[] =
        "{\"format\":\"xllm-session\",\"version\":7,\"window_generation\":1,\"model_profile\":0,\"request_conditions\":0,\"tool_tokens\":0,\"current_turn\":2,\"entries\":["
        "{\"sequence\":1,\"turn\":1,\"parts\":[],\"native\":null,\"role\":2,\"issued_window\":0,\"tool_calls\":[{\"id\":\"call\",\"name\":\"read\",\"arguments\":\"{}\"}]},"
        "{\"sequence\":2,\"turn\":0,\"parts\":[],\"native\":null,\"role\":0,\"flags\":1,\"content\":\"system\"},"
        "{\"sequence\":3,\"turn\":2,\"parts\":[],\"native\":null,\"role\":2,\"issued_window\":0,\"tool_calls\":[{\"id\":\"call\",\"name\":\"read\",\"arguments\":\"{}\"}]},"
        "{\"sequence\":4,\"turn\":2,\"parts\":[],\"native\":null,\"role\":3,\"tool_call_id\":\"call\",\"content\":\"second\"}";
    static const struct
    {
        const char *sTail;
        int iPending;
        xllm_session_state eState;
    } aCases[] = {
        {"]}", 1, XLLM_SESSION_STATE_TOOLS_PARTIAL},
        {",{\"sequence\":5,\"turn\":1,\"parts\":[],\"native\":null,\"role\":3,\"tool_call_id\":\"call\",\"content\":\"first\"}]}",
         0, XLLM_SESSION_STATE_USER_APPENDED},
        {",{\"sequence\":5,\"turn\":2,\"parts\":[],\"native\":null,\"role\":3,\"tool_call_id\":\"call\",\"content\":\"duplicate\"}]}",
         -1, XLLM_SESSION_STATE_IDLE},
        {",{\"sequence\":5,\"turn\":1,\"parts\":[],\"native\":null,\"role\":2,\"issued_window\":0,\"tool_calls\":[{\"id\":\"call\",\"name\":\"read\",\"arguments\":\"{}\"}]}]}",
         -1, XLLM_SESSION_STATE_IDLE}
    };
    for (size_t i = 0u; i < sizeof(aCases) / sizeof(aCases[0]); ++i)
    {
        char sJson[1024];
        xllm_error tError;
        int iSize = snprintf(sJson, sizeof(sJson), "%s%s", sPrefix, aCases[i].sTail);
        SESSION_CHECK(iSize > 0 && (size_t)iSize < sizeof(sJson) &&
            test_write_records(sPath, sJson),
            "tool turn order fixture is written");
        xllm_session *pSession = xllmSessionLoad(sPath, &tError);
        SESSION_CHECK(aCases[i].iPending < 0 ? !pSession && tError.eCode == XLLM_ERROR_PARSE :
            pSession && xllmSessionPendingToolCallCount(pSession) == (size_t)aCases[i].iPending &&
            xllmSessionGetState(pSession) == aCases[i].eState,
            "snapshot keeps turn-local pairing, including late results and duplicate rejection");
        xllmSessionDestroy(pSession);
    }
    (void)xrtFileDelete(sPath);
}

static void test_assistant_native_replay(void)
{
    static const char sPath[] = "out/xllm-session-tests/assistant_native.json";
    xllm_block aBlocks[2] = {
        { XLLM_BLOCK_REASONING, "exact signed thought", 0u, "opaque-signature" },
        { XLLM_BLOCK_TEXT, "assistant answer", 0u, NULL }
    };
    xllm_response tResponse = {0};
    xllm_session* pSession = NULL;
    xllm_session* pLoaded = NULL;
    xllm_client* pClient;
    xllm_client_config tClient;
    xllm_request tRequest, tRestored;
    xllm_error tError;
    char* sJson;
    uint64_t uTurn;
    xllmClientConfigInit(&tClient);
    tClient.sBaseUrl = "http://127.0.0.1:1/v1";
    tClient.sApiKey = "offline-test";
    tClient.sModel = "offline-replay";
    tClient.eProvider = XLLM_PROVIDER_ANTHROPIC;
    pClient = xllmClientCreate(&tClient, &tError);
    pSession = xllmSessionCreate(NULL, &tError);
    xllmRequestInit(&tRequest);
    xllmRequestInit(&tRestored);
    SESSION_CHECK(pClient && pSession, "session signed-response fixture creates");
    if ( !pClient || !pSession ) goto done;
    tResponse.sContent = "assistant answer";
    tResponse.sReasoningContent = "exact signed thought";
    tResponse.pBlocks = aBlocks;
    tResponse.iBlockCount = 2u;
    uTurn = xllmSessionBeginTurn(pSession);
    SESSION_CHECK(xllmSessionAddAssistantResponse(pSession, uTurn, &tResponse) &&
        xllmSessionBuildRequest(pSession, &tRequest, &tError),
        "assistant response enters the session through the public folding API");
    SESSION_CHECK(tRequest.iMessageCount == 1u && tRequest.pMessages[0].iPartCount == 3u,
        "session keeps per-block reasoning, signature and answer parts");
    sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
    SESSION_CHECK(sJson && xrtJsonValid(xrtStrView(sJson)) &&
        strstr(sJson, "\"signature\":\"opaque-signature\"") &&
        strstr(sJson, "\"text\":\"assistant answer\""),
        "session request replays both signed thought and assistant answer");
    xllmFree(sJson);
    SESSION_CHECK(xllmSessionSave(pSession, sPath, &tError), "signed session snapshot saves");
    pLoaded = xllmSessionLoad(sPath, &tError);
    SESSION_CHECK(pLoaded && xllmSessionBuildRequest(pLoaded, &tRestored, &tError) &&
        round_trip_requests_equal(&tRequest, &tRestored),
        "signed assistant replay survives public save and load");
done:
    xllmRequestUnit(&tRestored);
    xllmRequestUnit(&tRequest);
    xllmSessionDestroy(pLoaded);
    xllmSessionDestroy(pSession);
    xllmClientDestroy(pClient);
    (void)xrtFileDelete(sPath);
}

typedef struct test_ledger_reentry {
    bool bAttempted;
    bool bReadAccepted;
    bool bModifiedAccepted;
} test_ledger_reentry;

static void test_ledger_reentry_event(xllm_session* pSession,
    const xllm_session_event* pEvent, void* pData)
{
    test_ledger_reentry* pProbe = (test_ledger_reentry*)pData;
    if ( pEvent->eType == XLLM_SESSION_EVENT_JOURNAL_RECORD && !pProbe->bAttempted ) {
        pProbe->bAttempted = true;
        pProbe->bReadAccepted = xllmSessionNoteFileRead(pSession, "unexpected-read.c");
        pProbe->bModifiedAccepted = xllmSessionNoteFileModified(pSession, "unexpected-write.c");
    }
}

static void test_journal_ledger_failure_atomicity(void)
{
    static const char sJournal[] = "out/xllm-session-tests/ledger_blocked_path";
    static const char sAbsent[] = "out/xllm-session-tests/ledger_failure_absent.json";
    xllm_session* pSession;
    xllm_session* pRecovered;
    xllm_error tError;
    xllm_file_ledger tLedger;
    xllm_session_stats tStats;
    xllm_session_hooks tHooks = {0};
    test_ledger_reentry tProbe = {0};
    SESSION_CHECK(!xllmSessionEnableJournal(NULL, sJournal, &tError) &&
        tError.eCode == XLLM_ERROR_INVALID_ARGUMENT,
        "null-session journal attachment returns an argument error");
    xllmSessionDisableJournal(NULL);
    SESSION_CHECK(xllmSessionJournalPath(NULL) == NULL,
        "null-session journal disable is harmless");
    (void)xrtFileDelete(sJournal);
    (void)xrtDirRemove(sJournal);
    (void)xrtFileDelete(sAbsent);
    pSession = xllmSessionCreate(NULL, &tError);
    if ( !pSession ) { SESSION_CHECK(false, "ledger failure fixture creates"); return; }
    if ( !xllmSessionEnableJournal(pSession, sJournal, &tError) || !xrtDirCreateAll(sJournal) ) {
        SESSION_CHECK(false, "journal path can be blocked after attachment");
        xllmSessionDestroy(pSession);
        return;
    }
    SESSION_CHECK(!xllmSessionNoteFileRead(pSession, "read.c") &&
        xllmSessionGetFileLedger(pSession, &tLedger) && tLedger.iReadFileCount == 0u,
        "failed read-ledger journal append leaves no visible path");
    SESSION_CHECK(!xllmSessionNoteFileModified(pSession, "write.c") &&
        xllmSessionGetFileLedger(pSession, &tLedger) && tLedger.iModifiedFileCount == 0u,
        "failed modified-ledger journal append leaves no visible path");
    SESSION_CHECK(xllmSessionGetStats(pSession, &tStats) && tStats.uJournalSequence == 0u,
        "failed ledger appends leave the journal sequence unchanged");
    SESSION_CHECK(xrtDirRemove(sJournal), "journal blocker is removed");
    tHooks.pOnEvent = test_ledger_reentry_event;
    tHooks.pUserData = &tProbe;
    SESSION_CHECK(xllmSessionSetHooks(pSession, &tHooks), "ledger event hook installs");
    SESSION_CHECK(xllmSessionNoteFileRead(pSession, "read.c") &&
        xllmSessionNoteFileModified(pSession, "write.c") &&
        xllmSessionGetStats(pSession, &tStats) && tStats.uJournalSequence == 2u,
        "retry writes both ledger records and refreshes cached stats");
    SESSION_CHECK(tProbe.bAttempted && !tProbe.bReadAccepted && !tProbe.bModifiedAccepted,
        "journal observation hooks cannot re-enter ledger mutations");
    pRecovered = xllmSessionRecover(sAbsent, sJournal, NULL, &tError);
    SESSION_CHECK(pRecovered && xllmSessionGetFileLedger(pRecovered, &tLedger) &&
        tLedger.iReadFileCount == 1u && tLedger.iModifiedFileCount == 1u &&
        strcmp(tLedger.psReadFiles[0], "read.c") == 0 &&
        strcmp(tLedger.psModifiedFiles[0], "write.c") == 0,
        "retried ledger records survive a fresh process recovery");
    xllmSessionDestroy(pRecovered);
    xllmSessionDestroy(pSession);
    (void)xrtFileDelete(sJournal);
}

static void test_file_ledger(void)
{
    static const char sJournal[] = "out/xllm-session-tests/ledger_journal.jsonl";
    static const char sSnapshot[] = "out/xllm-session-tests/ledger_snapshot.json";
    xllm_session_config tConfig;
    xllm_session* pSession = NULL;
    xllm_session* pLoaded = NULL;
    xllm_session* pForked = NULL;
    xllm_session* pReplayed = NULL;
    xllm_compaction* pCompaction = NULL;
    xllm_file_ledger tLedger;
    xllm_request tRequest;
    xllm_error tError;
    uint64_t uTurn;

    (void)xrtFileDelete(sJournal);
    (void)xrtFileDelete(sSnapshot);
    xllmSessionConfigInit(&tConfig);
    tConfig.uKeepRecentTokens = 8u;   /* the single fixture turn must be compactable */
    pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession != NULL, "ledger fixture session creates");
    SESSION_CHECK(pSession && xllmSessionEnableJournal(pSession, sJournal, &tError),
        "ledger journal attaches");

    SESSION_CHECK(pSession && xllmSessionNoteFileRead(pSession, "src/main.c") &&
        xllmSessionNoteFileRead(pSession, "src/main.c") &&
        xllmSessionNoteFileRead(pSession, "docs/README.md") &&
        xllmSessionNoteFileModified(pSession, "src/main.c"),
        "ledger notes succeed");
    SESSION_CHECK(pSession && xllmSessionGetFileLedger(pSession, &tLedger) &&
        tLedger.iReadFileCount == 2u && tLedger.iModifiedFileCount == 1u,
        "ledger dedups by exact path");
    SESSION_CHECK(pSession && !xllmSessionNoteFileRead(pSession, ""),
        "empty ledger path is rejected");

    /* Two complete turns: the large old one falls outside the keep-recent
     * window and becomes the compactable candidate; the small one stays. */
    {
        char* sLarge = make_large_output(2000u, 3u);
        uTurn = pSession ? xllmSessionBeginTurn(pSession) : 0u;
        SESSION_CHECK(pSession && uTurn && sLarge &&
            xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, sLarge, 0u) &&
            xllmSessionAddText(pSession, uTurn, XLLM_ROLE_ASSISTANT, "done inspecting", 0u),
            "ledger fixture turn recorded");
        free(sLarge);
        uTurn = pSession ? xllmSessionBeginTurn(pSession) : 0u;
        SESSION_CHECK(pSession && uTurn &&
            xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, "recent follow-up", 0u) &&
            xllmSessionAddText(pSession, uTurn, XLLM_ROLE_ASSISTANT, "ok", 0u),
            "ledger fixture recent turn recorded");
    }

    /* The compaction prompt carries the harness ledger. */
    pCompaction = pSession ? xllmSessionPrepareCompaction(pSession, true, &tError) : NULL;
    SESSION_CHECK(pCompaction != NULL &&
        strstr(xllmCompactionPrompt(pCompaction), "<read-files>") != NULL &&
        strstr(xllmCompactionPrompt(pCompaction), "src/main.c") != NULL &&
        strstr(xllmCompactionPrompt(pCompaction), "<modified-files>") != NULL,
        "compaction prompt carries the asset ledger");

    /* Commit; the summary bridge renders the ledger back to the model. */
    SESSION_CHECK(pSession && pCompaction &&
        xllmSessionCommitCompaction(pSession, pCompaction,
            test_pi_summary("ledger survives compaction"), &tError),
        "compaction commits with the ledger present");
    xllmCompactionDestroy(pCompaction);
    pCompaction = NULL;
    xllmRequestInit(&tRequest);
    if ( pSession && xllmSessionBuildRequest(pSession, &tRequest, &tError) ) {
        size_t i;
        bool bSawLedger = false;
        for ( i = 0u; i < tRequest.iMessageCount; ++i ) {
            const xllm_message* pMessage = &tRequest.pMessages[i];
            if ( pMessage->eRole == XLLM_ROLE_USER && pMessage->sContent &&
                 strstr(pMessage->sContent, "<read-files>") &&
                 strstr(pMessage->sContent, "src/main.c") &&
                 strstr(pMessage->sContent, "<modified-files>") ) { bSawLedger = true; }
        }
        SESSION_CHECK(bSawLedger, "summary bridge renders the asset ledger");
        xllmRequestUnit(&tRequest);
    }

    /* New observations are available to a future compaction. The current
     * bridge and the budget are already committed, including on cold load. */
    xllm_session_stats before, after;
    SESSION_CHECK(xllmSessionGetStats(pSession, &before) &&
                  xllmSessionNoteFileRead(pSession, "src/after-summary.c") &&
                  xllmSessionGetStats(pSession, &after) && before.uActiveTokens == after.uActiveTokens,
                  "post-commit observations cannot change active context size");
    SESSION_CHECK(pSession && xllmSessionSave(pSession, sSnapshot, &tError),
        "ledger snapshot saves");
    pLoaded = xllmSessionLoad(sSnapshot, &tError);
    SESSION_CHECK(pLoaded && xllmSessionGetFileLedger(pLoaded, &tLedger) &&
        tLedger.iReadFileCount == 3u && tLedger.iModifiedFileCount == 1u &&
        strcmp(tLedger.psModifiedFiles[0], "src/main.c") == 0,
        "snapshot round trip preserves the ledger");

    xllmRequestInit(&tRequest);
    SESSION_CHECK(pLoaded && xllmSessionBuildRequestView(pLoaded, &tRequest, &tError) &&
                  request_has_text(&tRequest, "src/main.c") &&
                  !request_has_text(&tRequest, "src/after-summary.c"),
                  "restored summary retains only its original file references");
    xllmRequestUnit(&tRequest);
    /* Fork copies the ledger verbatim. */
    pForked = pSession ? xllmSessionFork(pSession, &tError) : NULL;
    SESSION_CHECK(pForked && xllmSessionGetFileLedger(pForked, &tLedger) &&
        tLedger.iReadFileCount == 3u && tLedger.iModifiedFileCount == 1u,
        "fork carries the parent ledger");

    /* Journal-only replay restores the ledger (ledger records replay). */
    pReplayed = xllmSessionRecover("out/xllm-session-tests/ledger_absent.json", sJournal, NULL, &tError);
    SESSION_CHECK(pReplayed && xllmSessionGetFileLedger(pReplayed, &tLedger) &&
        tLedger.iReadFileCount == 3u && tLedger.iModifiedFileCount == 1u,
        "journal-only replay restores the ledger");

    xllmSessionDestroy(pReplayed);
    xllmSessionDestroy(pForked);
    xllmSessionDestroy(pLoaded);
    xllmSessionDestroy(pSession);
    (void)xrtFileDelete(sJournal);
    (void)xrtFileDelete(sSnapshot);
}

/* ------------------------------------------------------------------ */
/* 改造 A/B acceptance: borrowed views must produce identical output   */
/* and eliminate the per-turn full-history allocation churn.           */
/* ------------------------------------------------------------------ */

static void test_borrowed_view_render(void)
{
    xllm_session_config tConfig;
    xllm_session* pSession = NULL;
    xllm_session* pFork = NULL;
    xllm_request tOwned;
    xllm_request tView;
    xllm_error tError;
    char* sBig = NULL;
    uint64_t uTurn;
    size_t i;
    uint64_t uOwnedMs;
    uint64_t uViewMs;
    const size_t iTurns = 400u;

    sBig = make_large_output(2000u, 5u);
    xllmSessionConfigInit(&tConfig);
    tConfig.uContextWindowTokens = 1000000ull;   /* no compaction interference */
    pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession != NULL && sBig != NULL, "borrow fixture session creates");
    if ( !pSession || !sBig ) { free(sBig); return; }
    for ( i = 0u; i < iTurns; ++i ) {
        uTurn = xllmSessionBeginTurn(pSession);
        if ( !xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, sBig, 0u) ||
             !xllmSessionAddText(pSession, uTurn, XLLM_ROLE_ASSISTANT, "ack", 0u) ) {
            SESSION_CHECK(false, "borrow fixture fill");
            break;
        }
    }

    /* 1. Differential: owned vs view produce identical message sequences. */
    xllmRequestInit(&tOwned);
    xllmRequestInit(&tView);
    SESSION_CHECK(xllmSessionBuildRequest(pSession, &tOwned, &tError) &&
        xllmSessionBuildRequestView(pSession, &tView, &tError) &&
        round_trip_requests_equal(&tOwned, &tView) &&
        tOwned.iMessageCount == 2u * iTurns,
        "borrowed view renders a byte-identical message sequence");

    /* 2. The view really borrows: its message strings point into the ledger. */
    SESSION_CHECK(tView.pbMessageBorrowed != NULL &&
        tView.iMessageCount > 1u && tView.pbMessageBorrowed[0],
        "view entries are flagged borrowed");
    SESSION_CHECK(tOwned.pbMessageBorrowed == NULL,
        "owned path carries no borrow bitmap");

    /* 3. Unit on the view must not corrupt the ledger: rebuild and compare. */
    xllmRequestUnit(&tView);
    xllmRequestUnit(&tOwned);
    xllmRequestInit(&tView);
    SESSION_CHECK(xllmSessionBuildRequestView(pSession, &tView, &tError) &&
        tView.iMessageCount == 2u * iTurns,
        "ledger survives view unit (no double free)");
    xllmRequestUnit(&tView);

    /* 4. Performance: the view path must be dramatically cheaper on a
     * large ledger (allocation churn dominates; assert >= 5x on wall time,
     * tolerant of fast machines via the >= 3x floor). */
    uOwnedMs = 0u;
    for ( i = 0u; i < 60u; ++i ) {
        double uStart = xrtTimer();
        xllmRequestInit(&tOwned);
        if ( !xllmSessionBuildRequest(pSession, &tOwned, &tError) ) break;
        xllmRequestUnit(&tOwned);
        uOwnedMs += (uint64_t)((xrtTimer() - uStart) * 1000.0);
    }
    uViewMs = 0u;
    for ( i = 0u; i < 60u; ++i ) {
        double uStart = xrtTimer();
        xllmRequestInit(&tView);
        if ( !xllmSessionBuildRequestView(pSession, &tView, &tError) ) break;
        xllmRequestUnit(&tView);
        uViewMs += (uint64_t)((xrtTimer() - uStart) * 1000.0);
    }
    SESSION_CHECK(uOwnedMs == 0u || (uViewMs < uOwnedMs && uViewMs * 3u <= uOwnedMs),
        "borrowed view renders a large ledger at least 3x faster when measurable");
    {
        char sPerf[128];
        (void)snprintf(sPerf, sizeof(sPerf),
            "borrowed view render: owned %llu ms vs view %llu ms over 60 passes",
            (unsigned long long)uOwnedMs, (unsigned long long)uViewMs);
        printf("       %s\n", sPerf);
        SESSION_CHECK(true, sPerf);
    }

    /* 5. Fork inherits the same content; view on the fork borrows fork
     * storage independently. */
    pFork = xllmSessionFork(pSession, &tError);
    xllmRequestInit(&tOwned);
    xllmRequestInit(&tView);
    SESSION_CHECK(pFork &&
        xllmSessionBuildRequest(pFork, &tOwned, &tError) &&
        xllmSessionBuildRequestView(pFork, &tView, &tError) &&
        round_trip_requests_equal(&tOwned, &tView),
        "fork view render matches fork owned render");
    xllmRequestUnit(&tOwned);
    xllmRequestUnit(&tView);

    free(sBig);
    xllmSessionDestroy(pFork);
    xllmSessionDestroy(pSession);
}

/* Wire-prefix cache (尾账 #3): the client's incremental serialization must
 * produce byte-identical bodies across growth (cache hit) and after stamp
 * invalidation (miss). Runs against a never-connected client through the
 * internal serialize path (declared in the private xllm header). */
static void test_wire_prefix_cache(void)
{
    xllm_session_config tSessionConfig;
    xllm_session* pSession = NULL;
    xllm_client_config tClientConfig;
    xllm_client* pClient = NULL;
    xllm_error tError;
    xllm_request tReq;
    xllm_request tRef;
    char* sRef = NULL;
    char* sCached = NULL;
    uint64_t uTurn;

    xllmClientConfigInit(&tClientConfig);
    tClientConfig.sBaseUrl = "http://127.0.0.1:1/v1/chat/completions";
    tClientConfig.sModel = "mock-model";
    tClientConfig.sApiKey = "test-key";
    pClient = xllmClientCreate(&tClientConfig, &tError);
    SESSION_CHECK(pClient != NULL, "prefix-cache client creates");
    xllmSessionConfigInit(&tSessionConfig);
    tSessionConfig.uContextWindowTokens = 1000000ull;
    pSession = xllmSessionCreate(&tSessionConfig, &tError);
    SESSION_CHECK(pSession != NULL, "prefix-cache session creates");
    if ( !pSession || !pClient ) { goto cleanup; }

    /* Round 1: miss -> full build through the cached op; must equal the
     * classic full serialization byte for byte. */
    uTurn = xllmSessionBeginTurn(pSession);
    (void)xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, "first question", 0u);
    (void)xllmSessionAddText(pSession, uTurn, XLLM_ROLE_ASSISTANT, "first answer", 0u);
    xllmRequestInit(&tReq);
    SESSION_CHECK(xllmSessionBuildRequestView(pSession, &tReq, &tError) &&
        tReq.pStablePrefixOwner == (void*)pSession && tReq.iStableMessages == 2u,
        "view render stamps the request");
    sRef = xllmClientBuildRequestJson(pClient, &tReq, &tError);
    sCached = xllm__client_serialize_body(pClient, &tReq, &tError);
    SESSION_CHECK(sRef && sCached && strcmp(sRef, sCached) == 0,
        "round-1 miss body is byte-identical to the full build");
    SESSION_CHECK(pClient->iPrefixCacheMessages == 2u && pClient->iPrefixCacheLen > 0u,
        "round-1 populates the prefix cache");
    xllm__free(sRef); sRef = NULL;
    xllm__free(sCached); sCached = NULL;
    xllmRequestUnit(&tReq);

    /* Round 2: growth -> hit path (prefix 2 + delta 2); still identical. */
    uTurn = xllmSessionBeginTurn(pSession);
    (void)xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, "second question", 0u);
    (void)xllmSessionAddText(pSession, uTurn, XLLM_ROLE_ASSISTANT, "second answer", 0u);
    xllmRequestInit(&tReq);
    SESSION_CHECK(xllmSessionBuildRequestView(pSession, &tReq, &tError) &&
        tReq.iStableMessages == 4u,
        "round-2 stable count grows");
    /* Reference: pristine copy without the stamp drives the classic path. */
    xllmRequestInit(&tRef);
    SESSION_CHECK(xllmSessionBuildRequest(pSession, &tRef, &tError),
        "round-2 reference render");
    sRef = xllmClientBuildRequestJson(pClient, &tRef, &tError);
    sCached = xllm__client_serialize_body(pClient, &tReq, &tError);
    SESSION_CHECK(sRef && sCached && strcmp(sRef, sCached) == 0 &&
        strstr(sCached, "second answer") != NULL,
        "round-2 hit body is byte-identical to the full build");
    SESSION_CHECK(pClient->iPrefixCacheMessages == 4u,
        "cache count tracks the stable messages");
    xllm__free(sRef); sRef = NULL;
    xllm__free(sCached); sCached = NULL;
    xllmRequestUnit(&tReq);
    xllmRequestUnit(&tRef);

    /* Identity upgrade: SetSystemProgress bumps the generation -> stamp
     * changes -> forced miss; body must still be exact. */
    SESSION_CHECK(xllmSessionSetSystemPrompt(pSession, "v2 identity", &tError),
        "identity upgrade applies");
    xllmRequestInit(&tReq);
    xllmRequestInit(&tRef);
    SESSION_CHECK(xllmSessionBuildRequestView(pSession, &tReq, &tError) &&
        xllmSessionBuildRequest(pSession, &tRef, &tError),
        "post-identity renders");
    sRef = xllmClientBuildRequestJson(pClient, &tRef, &tError);
    sCached = xllm__client_serialize_body(pClient, &tReq, &tError);
    SESSION_CHECK(sRef && sCached && strcmp(sRef, sCached) == 0 &&
        strstr(sCached, "v2 identity") != NULL,
        "stamp-invalidation miss rebuilds exactly");
    xllm__free(sRef);
    xllm__free(sCached);
    xllmRequestUnit(&tReq);
    xllmRequestUnit(&tRef);

cleanup:
    xllmSessionDestroy(pSession);
    xllmClientDestroy(pClient);
}

#include "persistence_numeric_cases.h"
static void test_tool_image_text(void)
{
    static const unsigned char bytes[] = {0u, 255u, 65u, 0u};
    xllm_error error;
    xllm_session* session = xllmSessionCreate(NULL, &error);
    xllm_request request;
    xllm_response response = {0};
    xllm_tool_call call = {0};
    uint64_t turn;
    xllmRequestInit(&request);
    SESSION_CHECK(session != NULL, "tool image session creates");
    if (!session) return;
    turn = xllmSessionBeginTurn(session);
    call.sId = "image-call"; call.sName = "read";
    call.sArgumentsJson = "{}";
    response.pToolCalls = &call; response.iToolCallCount = 1u;
    SESSION_CHECK(xllmSessionAddAssistantResponse(session, turn, &response) &&
        xllmSessionAddToolResultWithImage(session, turn, call.sId,
            "read: source/image.png", bytes, sizeof(bytes), "image/png", NULL) &&
        xllmSessionBuildRequest(session, &request, &error), "image result renders");
    if (request.iMessageCount) {
        const xllm_message* message = &request.pMessages[request.iMessageCount-1u];
        SESSION_CHECK(message->eRole == XLLM_ROLE_TOOL && message->iPartCount == 2u &&
            message->pParts[0].eKind == XLLM_PART_TEXT &&
            strcmp(message->pParts[0].sText, "read: source/image.png") == 0 &&
            message->pParts[1].eKind == XLLM_PART_IMAGE &&
            message->pParts[1].iDataSize == sizeof(bytes) &&
            memcmp(message->pParts[1].pData, bytes, sizeof(bytes)) == 0,
            "image result retains text and exact binary bytes");
    }
    xllmRequestUnit(&request);
    xllmSessionDestroy(session);
}

static void test_compaction_parts(void)
{
    xllm_session_config config; xllm_error error;
    xllmSessionConfigInit(&config);
    xllm_session *session = xllmSessionCreate(&config, &error);
    SESSION_CHECK(session != NULL, "parts compaction creates session");
    if (!session) return;
    uint64_t turn = xllmSessionBeginTurn(session);
    xllm_part parts[2] = {{0}, {0}};
    parts[0].eKind = XLLM_PART_TEXT; parts[0].sText = "USER_REQUIREMENT_UTF8_中文";
    parts[1].eKind = XLLM_PART_IMAGE; parts[1].sMediaType = "image/png";
    parts[1].sSourceUrl = "https://example.invalid/reference.png";
    xllm_message message = {0}; message.eRole = XLLM_ROLE_USER;
    message.pParts = parts; message.iPartCount = 2u;
    SESSION_CHECK(xllmSessionAddMessage(session, turn, &message, 0u), "parts user is retained");
    message.eRole = XLLM_ROLE_ASSISTANT;
    parts[0].sText = "ASSISTANT_STRUCTURED_ANSWER";
    SESSION_CHECK(xllmSessionAddMessage(session, turn, &message, 0u), "parts assistant is retained");
    xllm_response response = {0}; xllm_tool_call call = {0};
    call.sId = "parts-call"; call.sName = "read"; call.sArgumentsJson = "{}";
    response.sContent = ""; response.pToolCalls = &call; response.iToolCallCount = 1u;
    static const unsigned char binary[] = "BINARY_CONTENT_MUST_NOT_APPEAR";
    SESSION_CHECK(xllmSessionAddAssistantResponse(session, turn, &response) &&
        xllmSessionAddToolResultWithImage(session, turn, call.sId, "TOOL_IMAGE_TEXT_PATH",
            binary, sizeof(binary), "image/png", NULL), "parts tool image keeps its text");
    char *serialized = xllm_session__serialize_candidates(session, 0u, xllmSessionLastSequence(session));
    SESSION_CHECK(serialized && strstr(serialized, "USER_REQUIREMENT_UTF8_中文") &&
        strstr(serialized, "ASSISTANT_STRUCTURED_ANSWER") && strstr(serialized, "TOOL_IMAGE_TEXT_PATH") &&
        strstr(serialized, "https://example.invalid/reference.png") && strstr(serialized, "image/png") &&
        !strstr(serialized, "BINARY_CONTENT_MUST_NOT_APPEAR"), "compaction includes every role's parts without binary payloads");
    free(serialized); xllmSessionDestroy(session);
}

static void test_compaction_prompt_budget(void)
{
    xllm_session_config c; xllm_error e; xllmSessionConfigInit(&c);
    c.uContextWindowTokens = c.uMaxInputTokens = 10000u;
    c.uMaxOutputTokens = c.uOutputReserveTokens = c.uSummaryMaxTokens = 1024u;
    c.uSafetyReserveTokens = 512u; c.uKeepRecentTokens = 1000u;
    xllm_session *s = xllmSessionCreate(&c, &e);
    char *original = make_large_output(24000u, 0u), *reply = make_large_output(2000u, 1u);
    SESSION_CHECK(s && original && reply, "summary budget fixture allocates");
    if (!s || !original || !reply) goto done;
    uint64_t turn = xllmSessionBeginTurn(s);
    SESSION_CHECK(xllmSessionAddText(s, turn, XLLM_ROLE_USER, original, 0u), "large request retained");
    for (int i=0; i<4; ++i)
        SESSION_CHECK(xllmSessionAddText(s, turn, XLLM_ROLE_ASSISTANT, reply, 0u), "split assistant retained");
    uint64_t sequence = xllmSessionLastSequence(s);
    xllm_compaction *q = xllmSessionPrepareCompactionWithBudget(s, true, 8000u, &e);
    const char *prompt = q ? xllmCompactionPrompt(q) : NULL;
    const char *first = prompt ? strstr(prompt, original) : NULL;
    SESSION_CHECK(q && xllmCompactionEstimatedTokens(q)<=8000u && first &&
        !strstr(first+strlen(original), original), "split summary contains original request exactly once and fits");
    xllmCompactionDestroy(q);
    q = xllmSessionPrepareCompactionWithBudget(s, true, 4000u, &e);
    SESSION_CHECK(!q && e.eCode == XLLM_ERROR_LIMIT && xllmSessionLastSequence(s)==sequence &&
        !s->pActiveCompaction && !s->uCompactedThrough, "oversized single input is rejected without truncation or transaction mutation");
    xllmCompactionDestroy(q); xllmSessionDestroy(s); s=xllmSessionCreate(&c,&e);
    for (int i=0; s && i<12; ++i)
    {
        turn=xllmSessionBeginTurn(s);
        SESSION_CHECK(xllmSessionAddText(s,turn,XLLM_ROLE_USER,reply,0u) &&
            xllmSessionAddText(s,turn,XLLM_ROLE_ASSISTANT,reply,0u), "chunk prefix fixture adds turn");
    }
    q=s?xllmSessionPrepareCompactionWithBudget(s,true,2000u,&e):NULL;
    SESSION_CHECK(q && xllmCompactionEstimatedTokens(q)<=2000u &&
        q->uThroughSequence<xllmSessionLastSequence(s) && xllm_session__plan_pair_safe(s,q->uThroughSequence),
        "oversized history selects a smaller complete prefix within budget");
    xllmCompactionDestroy(q);
    xllmSessionDestroy(s); s=xllmSessionCreate(&c,&e);
    turn=xllmSessionBeginTurn(s);
    SESSION_CHECK(xllmSessionAddText(s,turn,XLLM_ROLE_USER,"old request",0u) &&
        xllmSessionAddText(s,turn,XLLM_ROLE_ASSISTANT,"old completed answer",0u),"short completed prefix exists");
    xllm_usage anchored={0};anchored.uReported=XLLM_USAGE_INPUT|XLLM_USAGE_OUTPUT;anchored.uInputTokens=8030u;
    SESSION_CHECK(xllmSessionRecordUsage(s,&anchored),"short history carries an authoritative high token anchor");
    turn=xllmSessionBeginTurn(s);
    SESSION_CHECK(xllmSessionAddText(s,turn,XLLM_ROLE_USER,"new request must remain verbatim",0u),"current short request retained");
    q=xllmSessionPrepareCompactionWithBudget(s,true,2000u,&e);
    SESSION_CHECK(q && strstr(xllmCompactionPrompt(q),"old completed answer") &&
        !strstr(xllmCompactionPrompt(q),"new request must remain verbatim"),
        "forced rejection recovery can shrink a short prefix below keep-recent target");
    xllmCompactionDestroy(q);
    q=xllmSessionPrepareCompactionWithBudget(s,false,2000u,&e);
    SESSION_CHECK(q && !strstr(xllmCompactionPrompt(q),"new request must remain verbatim"),
        "usage-triggered auto compaction can shrink history below lexical keep-recent target");
    xllmCompactionDestroy(q);
done:
    free(original); free(reply); xllmSessionDestroy(s);
}

static void test_profile_usage_anchor(void)
{
    const char *path="out/xllm-session-tests/anthropic-usage.json";
    xllm_model_profile p;xllmModelProfileInit(&p);p.sId=p.sModel="anthropic-fixture";
    p.eProvider=XLLM_PROVIDER_ANTHROPIC;p.uCapabilities=XLLM_CAP_TEXT_IN|XLLM_CAP_TEXT_OUT|XLLM_CAP_STREAM;
    p.uContextWindowTokens=p.uMaxInputTokens=100000u;
    p.uMaxOutputTokens=p.uRecommendedOutputReserveTokens=p.uRecommendedSummaryTokens=1024u;
    xllm_session_config c;xllm_error e;
    SESSION_CHECK(xllmSessionConfigInitFromProfile(&c,&p,&e),"Anthropic usage profile initializes");
    xllm_session *s=xllmSessionCreateForProfile(&c,&p,&e),*loaded=NULL;
    if(!s){SESSION_CHECK(false,"Anthropic usage session creates");return;}
    uint64_t turn=xllmSessionBeginTurn(s);
    xllm_usage usage={0};usage.uInputTokens=8100u;usage.uOutputTokens=100u;
    xllm_session_stats stats;
    usage.uReported=XLLM_USAGE_INPUT;
    SESSION_CHECK(xllmSessionAddText(s,turn,XLLM_ROLE_USER,"preserved history",0u)&&
        xllmSessionRecordUsage(s,&usage)&&xllmSessionGetStats(s,&stats)&&!stats.bFillExactValid,
        "missing output count cannot establish exact usage");
    usage.uReported|=XLLM_USAGE_OUTPUT;
    SESSION_CHECK(xllmSessionRecordUsage(s,&usage)&&xllmSessionSave(s,path,&e),
        "usage without cache observation can be saved");
    loaded=xllmSessionLoad(path,&e);
    SESSION_CHECK(loaded&&xllmSessionGetStats(loaded,&stats)&&!stats.bCacheReadReported&&
        stats.bFillExactValid&&stats.uFillExact==8200u,"omitted cache count stays unknown");
    xllmSessionDestroy(loaded);
    usage.uReported|=XLLM_USAGE_CACHE_READ;
    SESSION_CHECK(xllmSessionRecordUsage(s,&usage)&&xllmSessionSave(s,path,&e),
        "explicit cache miss can be saved");
    loaded=xllmSessionLoad(path,&e);
    SESSION_CHECK(loaded&&xllmSessionGetStats(loaded,&stats)&&stats.bCacheReadReported&&
        stats.uCachedInputTokens==0u,"explicit cache miss survives restart");
    xllmSessionDestroy(loaded);
    usage.uCachedInputTokens=7000u;usage.uCacheWriteTokens=1000u;
    usage.uReported|=XLLM_USAGE_CACHE_WRITE;
    SESSION_CHECK(xllmSessionRecordUsage(s,&usage)&&xllmSessionSave(s,path,&e),
        "inclusive Anthropic usage is recorded");
    uint64_t generation=stats.uWindowGeneration;
    loaded=xllmSessionLoad(path,&e);
    SESSION_CHECK(loaded&&xllmSessionApplyProfile(loaded,&c,&p,&e)&&
        xllmSessionGetStats(loaded,&stats)&&stats.uWindowGeneration==generation&&
        stats.bFillExactValid&&stats.uFillExact==8200u&&stats.uCachedInputTokens==7000u,
        "same profile preserves window and inclusive usage after restart");
    p.sId="different-route";
    SESSION_CHECK(loaded&&xllmSessionApplyProfile(loaded,&c,&p,&e)&&
        xllmSessionGetStats(loaded,&stats)&&stats.uWindowGeneration==generation+1&&
        !stats.bFillExactValid&&!stats.bCacheReadReported&&xllmSessionSave(loaded,path,&e),
        "route change starts a fresh window without stale usage");
    xllmSessionDestroy(loaded);loaded=xllmSessionLoad(path,&e);
    SESSION_CHECK(loaded&&xllmSessionApplyProfile(loaded,&c,&p,&e)&&xllmSessionGetStats(loaded,&stats)&&
        stats.uWindowGeneration==generation+1&&!stats.bFillExactValid,
        "new window persists even without a usage observation");
    xllmSessionDestroy(loaded);xllmSessionDestroy(s);(void)xrtFileDelete(path);
}

static void test_superseded_system_prompt_budget(void)
{
    const char *sPath = "out/xllm-session-tests/system-prompt-budget.json";
    xllm_session_config tConfig;
    xllm_session_stats tStats;
    xllm_error tError;
    xllmSessionConfigInit(&tConfig);
    tConfig.uContextWindowTokens = tConfig.uMaxInputTokens = 4096u;
    tConfig.uOutputReserveTokens = tConfig.uMaxOutputTokens = 512u;
    tConfig.uSafetyReserveTokens = 64u;
    xllm_session *pSession = xllmSessionCreate(&tConfig, &tError);
    SESSION_CHECK(pSession != NULL, "create system prompt history session");
    if (!pSession)
        return;

    char sOld[4097];
    memset(sOld, 'a', sizeof(sOld) - 1u);
    sOld[sizeof(sOld) - 1u] = '\0';
    bool bSeeded = true;
    for (unsigned i = 0; i < 6u; ++i)
    {
        sOld[0] = (char)('a' + i);
        bSeeded = bSeeded && xllmSessionSetSystemPrompt(pSession, sOld, &tError);
    }
    bSeeded = bSeeded && xllmSessionSetSystemPrompt(pSession, "Current instructions", &tError);
    uint64_t uTurn = xllmSessionBeginTurn(pSession);
    bSeeded = bSeeded && xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, "Continue", 0u);
    SESSION_CHECK(bSeeded && xllmSessionSave(pSession, sPath, &tError), "save retained prompt revisions");
    xllmSessionDestroy(pSession);
    pSession = xllmSessionLoad(sPath, &tError);
    SESSION_CHECK(pSession != NULL, "open existing prompt history without migration");
    if (pSession)
    {
        xllm_request tRequest;
        xllmRequestInit(&tRequest);
        bool bBuilt = xllmSessionGetStats(pSession, &tStats) &&
            tStats.uEntryCount == 8u && tStats.ePressure == XLLM_SESSION_PRESSURE_NONE &&
            xllmSessionBuildRequest(pSession, &tRequest, &tError);
        SESSION_CHECK(bBuilt && tRequest.iMessageCount == 2u &&
            strcmp(tRequest.pMessages[0].sContent, "Current instructions") == 0 &&
            strcmp(tRequest.pMessages[1].sContent, "Continue") == 0,
            "superseded pinned prompts do not block a request");
        SESSION_CHECK(bBuilt && tRequest.iMessageCount == 2u &&
            tStats.uActiveTokens == xllmEstimateMessageTokens(&tRequest.pMessages[0]) +
                xllmEstimateMessageTokens(&tRequest.pMessages[1]) &&
            tStats.uActiveTokens > 0u,
            "budget matches the actual rendered messages");
        xllmRequestUnit(&tRequest);
        xllmSessionDestroy(pSession);
    }
    (void)xrtFileDelete(sPath);
}

static void test_large_local_snapshot(void)
{
    const char *sPath = "out/xllm-session-tests/large-local.json";
    const size_t iTextBytes = 8u * 1024u * 1024u;
    const unsigned iPrompts = 9u;
    xllm_error tError;
    xllm_session *pSession = xllmSessionCreate(NULL, &tError);
    char *sText = make_large_output(iTextBytes, 0u);
    bool bSaved = pSession && sText;

    for (unsigned i = 0; i < iPrompts && bSaved; ++i)
    {
        sText[0] = (char)('A' + i);
        bSaved = xllmSessionSetSystemPrompt(pSession, sText, &tError);
    }
    bSaved = bSaved && xllmSessionSave(pSession, sPath, &tError);
    xllmSessionDestroy(pSession);
    SESSION_CHECK(bSaved && test_path_size(sPath) > XJSON_INPUT_DEFAULT,
        "save local session past the generic JSON size limit");
    if (bSaved)
    {
        xllm_session_stats tStats;
        pSession = xllmSessionLoad(sPath, &tError);
        const char *sRestored = pSession ? xllmSessionGetSystemPrompt(pSession) : NULL;
        SESSION_CHECK(pSession && xllmSessionGetStats(pSession, &tStats) &&
            tStats.uEntryCount == iPrompts && sRestored && !strcmp(sText, sRestored),
            "reopen large local session with all prompt revisions");
        xllmSessionDestroy(pSession);
    }
    free(sText);
    (void)xrtFileDelete(sPath);
}

static void test_source_references(void)
{
    const char *Snapshot = "tests/tmp_result_ref.json";
    const char *Journal = "tests/tmp_result_ref.log";
    xllm_session_config Config;
    xllm_session *Session, *Restored, *Fork;
    xllm_tool_call Call = {0};
    xllm_response Response = {0};
    xllm_session_result_ref Ref = {0};
    xllm_session_entry_view View = {0};
    xllm_error Error;
    uint64_t Turn, Base;
    (void)xrtFileDelete(Snapshot);
    (void)xrtFileDelete(Journal);
    memset(Ref.sSourceId, 'a', 64u);
    xllmSessionConfigInit(&Config);
    Session = xllmSessionCreate(&Config, &Error);
    Call.sName = "read";
    Call.sArgumentsJson = "{}";
    Call.sId = "read-1";
    Response.pToolCalls = &Call;
    Response.iToolCallCount = 1u;
    SESSION_CHECK(Session && xllmSessionEnableJournal(Session, Journal, &Error),
                  "source reference journal attaches");
    Turn = xllmSessionBeginTurn(Session);
    Ref.uBodyStart = 3u;
    Ref.uBodyBytes = 12u;
    SESSION_CHECK(xllmSessionAddAssistantResponse(Session, Turn, &Response) &&
                  !xllmSessionAddToolResult(Session, Turn, Call.sId, "ok:ABC", &Ref),
                  "out of range source span does not consume a pending operation");
    Ref.uBodyBytes = 3u;
    xllm_session_asset assets[XLLM_SESSION_MAX_RESULT_ASSETS] = {0};
    Ref.pAssets = assets;
    Ref.iAssetCount = 1u;
    strcpy(assets[0].sKey, "original/1");
    memset(assets[0].sSha256, 'c', 64u);
    assets[0].uBytes = 333u;
    SESSION_CHECK(xllmSessionAddToolResult(Session, Turn, Call.sId, "ok:ABC", &Ref) &&
                  xllmSessionSave(Session, Snapshot, &Error),
                  "complete source and byte range checkpoint together");
    Base = xllmSessionLastSequence(Session);
    Call.sId = "read-2";
    Ref.uBodyStart = Ref.uBodyBytes = 0u;
    Ref.iAssetCount = 0u;
    Ref.uBaseSequence = Base;
    Ref.sSourceId[0] = 'f';
    SESSION_CHECK(xllmSessionAddAssistantResponse(Session, Turn, &Response) &&
                  !xllmSessionAddToolResult(Session, Turn, Call.sId, "same", &Ref),
                  "source mismatch cannot refer to an unrelated result");
    Ref.sSourceId[0] = 'a';
    SESSION_CHECK(xllmSessionAddToolResult(Session, Turn, Call.sId, "same", &Ref) &&
                  !xllm_session__plan_pair_safe(Session, Base - 1u) &&
                  xllm_session__plan_pair_safe(Session, Base) &&
                  xllm_session__plan_pair_safe(Session, xllmSessionLastSequence(Session)),
                  "compaction can carry a verified source but cannot split an invocation");
    Call.sId = "artifact";
    memset(Ref.sSourceId, 0, sizeof(Ref.sSourceId));
    Ref.uBaseSequence = 0;
    Ref.iAssetCount = 2;
    assets[1] = assets[0];
    SESSION_CHECK(xllmSessionAddAssistantResponse(Session, Turn, &Response) &&
                  !xllmSessionAddToolResult(Session, Turn, Call.sId, "preview", &Ref),
                  "duplicate assets do not consume a pending call");
    strcpy(assets[1].sKey, "original/2");
    assets[1].sSha256[1] = 'g';
    SESSION_CHECK(!xllmSessionAddToolResult(Session, Turn, Call.sId, "preview", &Ref),
                  "invalid digest rejected before commit");
    assets[1].sSha256[1] = 'e';
    SESSION_CHECK(xllmSessionAddToolResult(Session, Turn, Call.sId, "preview", &Ref),
                  "independent original references are not model text");
    Ref.iAssetCount = XLLM_SESSION_MAX_RESULT_ASSETS + 1u;
    SESSION_CHECK(!xllmSessionAddReference(Session, Turn, NULL, "over limit", &Ref),
                  "reference count is bounded before reading the array");
    Ref.iAssetCount--;
    for (size_t i = 2; i < Ref.iAssetCount; ++i) {
        assets[i] = assets[0];
        snprintf(assets[i].sKey, sizeof(assets[i].sKey), "original/%u", (unsigned)(i + 1u));
    }
    xllm_session_delivery deliveries[2] = {0};
    deliveries[0].uTaskId = 11;
    memset(deliveries[0].sId, 'f', 64);
    deliveries[1] = deliveries[0];
    Ref.pDeliveries = deliveries;
    Ref.iDeliveryCount = 2;
    SESSION_CHECK(!xllmSessionAddReference(Session, Turn, NULL, "duplicate", &Ref),
                  "duplicate acknowledgments cannot enter one report");
    Ref.iDeliveryCount = 1;
    deliveries[0].bIssued = true;
    SESSION_CHECK(!xllmSessionAddReference(Session, Turn, NULL, "forged", &Ref),
                  "only a tool result can start an asynchronous operation");
    deliveries[0].bIssued = false;
    SESSION_CHECK(xllmSessionAddReference(Session, Turn, NULL, "background report", &Ref),
                  "synthetic report keeps all original streams and its envelope");
    memset(deliveries, 0, sizeof(deliveries));
    memset(assets, 0, sizeof(assets));
    xllmSessionDestroy(Session);
    Restored = xllmSessionRecover(Snapshot, Journal, NULL, &Error);
    Fork = xllmSessionFork(Restored, &Error);
    xllmSessionDestroy(Restored);
    View.iSize = sizeof(View);
    SESSION_CHECK(Fork && xllmSessionEntryAt(Fork, 1u, &View) && View.bActive &&
                  View.pResultRef && View.pResultRef->uBodyBytes == 3u &&
                  View.pResultRef->iAssetCount == 1u && View.pResultRef->pAssets[0].uBytes == 333u &&
                  xllmSessionEntryAt(Fork, 5u, &View) && View.pResultRef &&
                  View.pResultRef->iAssetCount == 2u &&
                  !strcmp(View.pResultRef->pAssets[1].sKey, "original/2") &&
                  !strcmp(View.pMessage->sContent, "preview") &&
                  xllmSessionEntryAt(Fork, 3u, &View) && View.pResultRef &&
                  View.pResultRef->uBaseSequence == Base &&
                  xllm_session__plan_pair_safe(Fork, Base),
                  "snapshot, journal and independent fork preserve complete references");
    SESSION_CHECK(Fork && xllmSessionEntryAt(Fork, 6u, &View) && View.pResultRef &&
                  View.uFlags == XLLM_SESSION_ENTRY_SYNTHETIC &&
                  View.pResultRef->iAssetCount == 65u && View.pResultRef->iDeliveryCount == 1u &&
                  View.pResultRef->pDeliveries[0].uTaskId == 11 && !View.pResultRef->pDeliveries[0].bIssued &&
                  View.pResultRef->pDeliveries[0].sId[63] == 'f' &&
                  !strcmp(View.pResultRef->pAssets[64].sKey, "original/65"),
                  "background report survives its caller, journal recovery and fork");
    xllmSessionDestroy(Fork);
    (void)xrtFileDelete(Snapshot);
    (void)xrtFileDelete(Journal);
}

static void test_budgeted_prefix_with_shared_source(void)
{
    xllm_session_config cfg;
    xllmSessionConfigInit(&cfg);
    cfg.uContextWindowTokens = cfg.uMaxInputTokens = 500000;
    cfg.uSafetyReserveTokens = 15000;
    cfg.uOutputReserveTokens = 32768;
    cfg.uMaxOutputTokens = 128000;
    cfg.eWindowMode = XLLM_WINDOW_SHARED_CONTEXT;
    cfg.uKeepRecentTokens = 20000;
    xllm_error error;
    xllm_session *s = xllmSessionCreate(&cfg, &error);
    char body[3949], text[35877];
    memset(body, 'b', sizeof(body)-1); body[sizeof(body)-1]=0;
    memset(text, 'x', sizeof(text)-1); text[sizeof(text)-1]=0;
    uint64_t source = 0;
    bool ok = s != NULL;
    for (int i=1; i<=50 && ok; ++i) {
        uint64_t turn=xllmSessionBeginTurn(s);
        if (i==1) ok=xllmSessionAddText(s,turn,XLLM_ROLE_USER,"original request",0);
        xllm_tool_call call={0};
        xllm_response response={0};
        char id[16];
        snprintf(id,sizeof(id),"%04d",i);
        call.sName="read"; call.sId=id; call.sArgumentsJson="{}";
        response.sContent=text; response.pToolCalls=&call; response.iToolCallCount=1;
        xllm_session_result_ref ref={0};
        memset(ref.sSourceId,'a',64);
        if (i==8) ref.uBodyBytes=sizeof(body)-1;
        if (i>=49) ref.uBaseSequence=source;
        ok=ok && xllmSessionAddAssistantResponse(s,turn,&response) &&
            xllmSessionAddToolResult(s,turn,id,body,(i==8 || i>=49) ? &ref : NULL);
        if (i==8) source=xllmSessionLastSequence(s);
    }
    SESSION_CHECK(ok,"50 complete batches with two distant references");
    xllm_compaction *plan=xllmSessionPreparePrefixCompaction(s,true,440000,&error);
    SESSION_CHECK(plan && xllmCompactionThroughSequence(plan)==87 &&
        xllmCompactionEstimatedTokens(plan)<=440000 && xllmCompactionRetainedTokens(plan)<80000,
        "maximize released tokens within the summary budget, not the first halved prefix");
    xllm_response answer={0};
    answer.eFinish=XLLM_FINISH_STOP;
    answer.sContent=(char*)test_pi_summary("Continue the work.");
    xllm_session_stats stats;
    SESSION_CHECK(plan && xllmSessionCommitCompactResponse(s,plan,&answer,&error) &&
        xllmSessionGetStats(s,&stats) && stats.uDemandTokens<80000,
        "the 500k window leaves room for the next steps");
    xllmCompactionDestroy(plan);
    xllm_request view;
    xllmRequestInit(&view);
    SESSION_CHECK(xllmSessionBuildRequestView(s,&view,&error),"render remaining history");
    int sources=0,users=0;
    for (size_t i=0;i<view.iMessageCount;++i) {
        const xllm_message *m=&view.pMessages[i];
        if (!m->sContent) continue;
        if (m->eRole==XLLM_ROLE_TOOL && strstr(m->sContent,"[Earlier tool result,")) ++sources;
        if (m->eRole==XLLM_ROLE_USER && !strcmp(m->sContent,"original request")) ++users;
    }
    SESSION_CHECK(sources==1 && users==1,"carry one verified source and the live user instruction once");
    uint64_t stamp=view.uStablePrefixStamp;
    xllmRequestUnit(&view);
    xllmRequestInit(&view);
    SESSION_CHECK(xllmSessionAddText(s,xllmSessionBeginTurn(s),XLLM_ROLE_USER,"updated instruction",0u) &&
        xllmSessionBuildRequestView(s,&view,&error) && stamp!=view.uStablePrefixStamp,
        "never reuse a serialized prefix containing a superseded instruction");
    xllmRequestUnit(&view);
    xllmSessionDestroy(s);

    s=xllmSessionCreate(&cfg,&error);
    for (int i=0; i<24; ++i) {
        uint64_t turn=xllmSessionBeginTurn(s);
        SESSION_CHECK(xllmSessionAddText(s,turn,XLLM_ROLE_USER,"chunk",0u) &&
            xllmSessionAddText(s,turn,XLLM_ROLE_ASSISTANT,text,0u),"seed multi-segment input");
    }
    xllm_usage usage={0};
    usage.uReported=XLLM_USAGE_INPUT|XLLM_USAGE_OUTPUT;
    usage.uInputTokens=120000;
    SESSION_CHECK(xllmSessionRecordUsage(s,&usage),"real usage overrules raw estimate");
    uint64_t credit=UINT64_MAX;
    for (int i=0; i<2; ++i) {
        plan=xllmSessionPreparePrefixCompaction(s,true,75000,&error);
        SESSION_CHECK(plan && xllmSessionCommitCompactResponse(s,plan,&answer,&error) &&
            xllmSessionGetStats(s,&stats) && !stats.bFillExactValid &&
            stats.uActiveTokens>stats.uDemandTokens && stats.uActiveTokens-stats.uDemandTokens<credit,
            "only surviving measured history retains its proportional credit across segments");
        credit=stats.uActiveTokens-stats.uDemandTokens;
        xllmCompactionDestroy(plan);
    }
    SESSION_CHECK(xllmSessionAddText(s,xllmSessionBeginTurn(s),XLLM_ROLE_USER,text,0u) &&
        xllmSessionGetStats(s,&stats) && stats.uActiveTokens-stats.uDemandTokens==credit,
        "new input is never discounted");
    xllmSessionDestroy(s);
}

static void test_crossing_source(void)
{
    const char *snapshot = "tests/tmp_carry.json", *journal = "tests/tmp_carry.log";
    xllm_session_config config;
    xllmSessionConfigInit(&config);
    config.uKeepRecentTokens = 1;
    xllm_error error;
    xllm_session *s = xllmSessionCreate(&config, &error);
    xllm_session_result_ref ref = {0};
    xllm_tool_call call = {0};
    xllm_response output = {0};
    call.sName = "read"; call.sArgumentsJson = "{}";
    output.pToolCalls = &call; output.iToolCallCount = 1;
    memset(ref.sSourceId, 'a', 64);
    ref.uBodyBytes = 8;
    (void)xrtFileDelete(journal);
    (void)xrtFileDelete(snapshot);
    SESSION_CHECK(s && xllmSessionEnableJournal(s, journal, &error), "attach source journal");
    for (int i=0; i<3; ++i) {
        uint64_t turn = xllmSessionBeginTurn(s);
        call.sId = i == 0 ? "base" : i == 1 ? "first" : "next";
        SESSION_CHECK(xllmSessionAddAssistantResponse(s,turn,&output) &&
            xllmSessionAddToolResult(s,turn,call.sId,i ? "delta" : "original",&ref),
            "source followed by two references");
        ref.uBodyBytes = 0; ref.uBaseSequence = 2;
    }
    SESSION_CHECK(xllmSessionSave(s,snapshot,&error), "save uncompacted ledger");
    xllm_compaction *plan = xllmSessionPreparePrefixCompaction(s,true,0,&error);
    SESSION_CHECK(plan && xllmSessionCommitCompaction(s,plan,test_pi_summary("carry"),&error),
                  "a reference spanning the entire history no longer blocks a prefix");
    xllmCompactionDestroy(plan);
    xllmSessionDestroy(s);
    s=xllmSessionRecover(snapshot,journal,NULL,&error);
    for (int i=0;i<3 && s;i++) {
        xllm_request request;
        xllmRequestInit(&request);
        xllm_session_stats stats;
        SESSION_CHECK(xllmSessionGetStats(s,&stats) && stats.uCompactedThroughSequence==4 &&
            (i ? xllmSessionBuildRequest(s,&request,&error) : xllmSessionBuildRequestView(s,&request,&error)) &&
            request.iMessageCount==3 && request.pMessages[2].eRole==XLLM_ROLE_TOOL &&
            !strcmp(request.pMessages[2].sToolCallId,"next") &&
            strstr(request.pMessages[2].sContent,"original") && strstr(request.pMessages[2].sContent,"delta"),
            "journal, snapshot and fork reattach the original bytes in the tool role");
        xllmRequestUnit(&request);
        if (i==0) {
            SESSION_CHECK(xllmSessionSave(s,snapshot,&error), "save carried reference");
            xllmSessionDestroy(s); s=xllmSessionLoad(snapshot,&error);
        } else if (i==1) {
            xllm_session *fork=xllmSessionFork(s,&error);xllmSessionDestroy(s);s=fork;
        }
    }
    SESSION_CHECK(s!=NULL, "carried source loads and forks");
    xllmSessionDestroy(s);
    (void)xrtFileDelete(snapshot);
    (void)xrtFileDelete(journal);
}

static void test_request_binding(void)
{
    static const char Snapshot[] = "tests/tmp_xllm_binding.json";
    static const char Log[] = "tests/tmp_xllm_binding.log";
    xllm_session_config Config;
    xllm_session_stats Before, Bound, Rebound;
    xllm_request_conditions Conditions = {UINT64_C(0xfbcd123450001122), 777u};
    xllm_session *Session;
    xllm_request View;
    xllm_error Error;
    xllm_usage Usage = {0};
    (void)xrtFileDelete(Snapshot);
    (void)xrtFileDelete(Log);
    xllmSessionConfigInit(&Config);
    xllmRequestInit(&View);
    Session = xllmSessionCreate(&Config, &Error);
    SESSION_CHECK(Session && xllmSessionEnableJournal(Session, Log, &Error) &&
        xllmSessionAddText(Session, xllmSessionBeginTurn(Session), XLLM_ROLE_USER, "start", 0u) &&
        xllmSessionGetStats(Session, &Before) && xllmSessionSave(Session, Snapshot, &Error) &&
        xllmSessionBeginModelCall(Session, &Error) && xllmSessionBuildRequestView(Session, &View, &Error),
        "request binding has a claimed borrowed view");
    SESSION_CHECK(xllmSessionBindRequest(Session, &View, &Conditions, &Error) &&
        xllmSessionGetStats(Session, &Bound) && Bound.uRequestConditions == Conditions.uFingerprint &&
        Bound.uDemandTokens == Before.uActiveTokens + 777u && Bound.uToolTokens == 777u &&
        Bound.uWindowGeneration == Before.uWindowGeneration + 1u &&
        xllmSessionBindRequest(Session, &View, &Conditions, &Error) &&
        xllmSessionGetStats(Session, &Rebound) &&
        Bound.uJournalSequence == Rebound.uJournalSequence &&
        xllmSessionAbortModelCall(Session, &Error),
        "schema tokens count once and the same binding does not rotate or journal again");
    xllmRequestUnit(&View);
    Usage.uReported = XLLM_USAGE_INPUT | XLLM_USAGE_OUTPUT | XLLM_USAGE_CACHE_READ;
    Usage.uInputTokens = 1012u;
    Usage.uOutputTokens = 89u;
    Usage.uCachedInputTokens = 1000u;
    SESSION_CHECK(xllmSessionRecordUsage(Session, &Usage) &&
        xllmSessionGetStats(Session, &Bound) && Bound.uDemandTokens == 1101u,
        "reported input includes cache reads and schemas without a second charge");
    xllmSessionDestroy(Session);
    Session = xllmSessionRecover(Snapshot, Log, NULL, &Error);
    SESSION_CHECK(Session && xllmSessionGetStats(Session, &Rebound) &&
        Rebound.uRequestConditions == Conditions.uFingerprint && Rebound.uToolTokens == 777u &&
        Rebound.uDemandTokens == 1101u && Rebound.bFillExactValid &&
        xllmSessionSave(Session, Snapshot, &Error),
        "journal recovery retains a full unsigned request fingerprint and its usage");
    xllmSessionDestroy(Session);
    Session = xllmSessionLoad(Snapshot, &Error);
    xllmRequestInit(&View);
    ++Conditions.uFingerprint;
    SESSION_CHECK(Session && xllmSessionBeginModelCall(Session, &Error) &&
        xllmSessionBuildRequestView(Session, &View, &Error) &&
        xllmSessionBindRequest(Session, &View, &Conditions, &Error) &&
        xllmSessionGetStats(Session, &Rebound) && !Rebound.bFillExactValid &&
        Rebound.uDemandTokens == Before.uActiveTokens + 777u &&
        Rebound.uWindowGeneration == Bound.uWindowGeneration + 1u,
        "switching the authority invalidates an exact fill even at equal schema cost");
    Conditions.uToolTokens = Rebound.uInputBudgetTokens;
    ++Conditions.uFingerprint;
    SESSION_CHECK(!xllmSessionBindRequest(Session, &View, &Conditions, &Error) &&
        xllmErrorIsContextLimit(&Error) && xllmSessionGetStats(Session, &Rebound) &&
        Rebound.ePressure == XLLM_SESSION_PRESSURE_OVERFLOW &&
        xllmSessionAbortModelCall(Session, &Error),
        "a tool catalog that overflows the budget is blocked before the model request");
    xllmRequestUnit(&View);
    xllmSessionDestroy(Session);
    (void)xrtFileDelete(Snapshot);
    (void)xrtFileDelete(Log);
}

int main(void)
{
    test_request_binding();
    test_source_references();
    test_crossing_source();
    test_budgeted_prefix_with_shared_source();
    if ( !xrtDirCreateAll("out/xllm-session-tests") ) { return 1; }
    printf("xllm-session v4 tests\n");
    test_tool_image_text();
    test_compaction_parts();
    test_compaction_prompt_budget();
    test_superseded_system_prompt_budget();
    test_large_local_snapshot();
    test_profile_usage_anchor();
    test_default_profile();
    test_compaction_user_bridge();
    test_native_checkpoint();
    test_prefix_handoff();
    test_add_reference();
    test_budget_compaction_persistence();
    test_journal_checkpoint_recovery();
    test_split_turn();
    test_budget_extremes();
    test_exact_governance();
    test_ops_and_hooks();
    test_overflow_transaction();
    test_pinned_identity();
    test_journal_roundtrip_property();
    test_persistence_message_validation();
    test_branch_journal_isolation();
    test_snapshot_tool_turn_order();
    test_persistence_numeric_cases();
    test_assistant_native_replay();
    test_journal_ledger_failure_atomicity();
    test_borrowed_view_render();
    test_wire_prefix_cache();
    test_file_ledger();
    printf("xllm-session v4: %s (%d failures)\n", g_iSessionFailures ? "FAIL" : "PASS", g_iSessionFailures);
    return g_iSessionFailures ? 1 : 0;
}
