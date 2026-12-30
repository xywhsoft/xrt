#include <xrt/detail/wait.h>
#include <inttypes.h>
#include "../../xllm/src/internal/xllm_internal.h"
#include "../../xllm-session/src/internal/xllm_session_internal.h"
#include "../src/internal/xwork_internal.h"
#include "model_peer.h"
TEST_PEER(context_recovery_complete)
TEST_PEER(overlap_model)
TEST_PEER(delegate_model_call)
TEST_PEER(mock_complete)
TEST_PEER(no_safe_history_complete)
TEST_PEER(recovery_model)
TEST_PEER(style_summary_complete)
TEST_PEER(subagent_complete)
TEST_PEER(t1_script_call)


/* Built against the modular API and the generated implementation header. */
_Static_assert(XWORK_MCP_TRANSPORT_STDIO == 0 &&
    XWORK_MCP_TRANSPORT_STREAMABLE_HTTP == 1 &&
    XWORK_MCP_TRANSPORT_SSE == 2 &&
    XWORK_MCP_TRANSPORT_LAN_HTTP == 3, "MCP transport API mismatch");


static int test_task_id(const char* text, void* id)
{
    xvalue* value = xrtJsonParse(xrtStrView(text));
    int64 number = 0;
    bool ok = value && xrtValueGetInt(xrtValueObjectGet(value, XRT_STR_LITERAL("task_id")), &number) && number > 0;
    xrtValueRelease(value);
    if (ok) { uint64_t value = (uint64_t)number; memcpy(id, &value, sizeof(value)); }
    return ok ? 1 : 0;
}

static xwork_result test_entry_execute(const xwork_tool_entry* tool, void* data,
    const xwork_tool_context* context, const char* args, xwork_tool_output* output, xwork_error* error)
{
    if (tool->OnExecute) return tool->OnExecute(data, context, args, output, error);
    xwork_tool_result_writer writer;
    xllm_tool_call call = {0};
    call.sId = "fixture-call"; call.sName = tool->sName; call.sArgumentsJson = (char*)args;
    xwork__result_writer_init(&writer, output, tool->iMaxResultBytes ? tool->iMaxResultBytes : 1048576u);
    writer.pAgent = context->pAgent; writer.pContext = context; writer.pTool = tool; writer.pCall = &call;
    xwork_result result = tool->OnExecuteV2(data, context, args, &writer, error);
    if (result == XWORK_RESULT_OK && !xwork__result_writer_finish(&writer, error)) result = XWORK_RESULT_ERROR;
    xwork__result_writer_unit(&writer);
    return result;
}
static bool test_wait_task(xwork_agent* agent, uint64_t id, xwork_error* error)
{
    return xworkRuntimeWaitTasks(agent->pRuntime, &id, 1u, XWORK_TASK_WAIT_ALL,
        xllmDeadlineAfterUs(5000000u), NULL, NULL, error) == XWORK_RESULT_OK;
}
static bool test_task_stdout(xwork_agent* agent, uint64_t id, const char* expected, xwork_error* error)
{
    xwork_task_output output; xworkTaskOutputInit(&output);
    bool ok = xworkRuntimeReadTaskOutput(agent->pRuntime,id,0u,0u,0u,4096u,&output,error) &&
        output.bComplete && output.iStdoutSize >= strlen(expected) &&
        memcmp(output.pStdout,expected,strlen(expected)) == 0;
    xworkTaskOutputUnit(&output); return ok;
}
static int g_iFailures = 0;
static const char* g_sSelfPath = NULL;

#define CHECK(expr, name) do { \
    bool xwork_ok__ = !!(expr); \
    printf("  %-62s %s\n", (name), xwork_ok__ ? "PASS" : "FAIL"); \
    if ( !xwork_ok__ ) ++g_iFailures; \
} while (0)

typedef struct mock_model {
    uint32_t uCompactionCalls;
    uint32_t uAgentCalls;
    bool bSawTools;
    bool bSawParallel;
    bool bSawToolResults;
    bool bSawCompactionSummary;
    bool bSawVerificationGate;
    bool bSawContext;
    uint32_t uPermissionCalls;
    bool bSawPathPermission;
    bool bSawCommandPermission;
    bool bSawHighRiskPermission;
    uint32_t uBeforeToolHooks;
    uint32_t uAfterToolHooks;
    xwork_agent* pAgent;
    bool bRegistryMutationBlocked;
} mock_model;

typedef struct test_events {
    uint32_t uTextDeltas;
    uint32_t uToolStarts;
    uint32_t uToolDone;
    uint32_t uToolSuccess;
    uint32_t uToolFailure;
    uint32_t uCompactions;
    uint32_t uRejectedCompactions;
    uint32_t uErrors;
    uint32_t uModelStarts, uWaits, uResumes;
    uint32_t uModelDone;
    bool bRequestMetadata;
    bool bResponseMetadata;
    bool bCompactionQualityMetadata;
    char sLastArtifact[512];
} test_events;

typedef struct subagent_mock {
    uint32_t uModelCalls;
    uint32_t uAgentStarts;
    uint32_t uAgentDone;
    uint32_t uToolStarts;
    uint32_t uToolDone;
    bool bReadOnlyToolSet;
    bool bSawReadableFile;
    bool bSawInternalDenial;
    bool bScopedEvents;
} subagent_mock;

static char* test_strdup(const char* sText)
{
    size_t iLen = strlen(sText);
    char* sCopy = (char*)malloc(iLen + 1u);
    if ( sCopy ) memcpy(sCopy, sText, iLen + 1u);
    return sCopy;
}

static xwork_result registry_probe_execute(
    void* pUserData,
    const xwork_tool_context* pContext,
    const char* sArgumentsJson,
    xwork_tool_output* pOutput,
    xwork_error* pError
)
{
    (void)pUserData;
    (void)pContext;
    (void)sArgumentsJson;
    (void)pError;
    return xworkToolOutputSet(pOutput, true, "dynamic registry probe")
        ? XWORK_RESULT_OK : XWORK_RESULT_ERROR;
}

static xllm_response* mock_response(const char* sContent, size_t iToolCount)
{
    xllm_response* pResponse = (xllm_response*)calloc(1u, sizeof(*pResponse));
    if ( !pResponse ) return NULL;
    pResponse->sContent = test_strdup(sContent ? sContent : "");
    pResponse->sModel = test_strdup("mock-model");
    pResponse->sRequestId = test_strdup("mock-request-id");
    pResponse->sFinishReason = test_strdup(iToolCount ? "tool_calls" : "stop");
    if ( iToolCount ) pResponse->pToolCalls = (xllm_tool_call*)calloc(iToolCount, sizeof(*pResponse->pToolCalls));
    if ( !pResponse->sContent || !pResponse->sModel || !pResponse->sRequestId ||
         !pResponse->sFinishReason || (iToolCount && !pResponse->pToolCalls) ) {
        xllmResponseDestroy(pResponse);
        return NULL;
    }
    pResponse->iToolCallCount = iToolCount;
    pResponse->iToolCallCap = iToolCount;
    pResponse->tUsage.uInputTokens = 100u;
    pResponse->tUsage.uOutputTokens = 20u;
    pResponse->tUsage.uTotalTokens = 120u;
    pResponse->uHttpStatus = 200u;
    pResponse->tDiagnostics.uAttemptCount = 1u;
    pResponse->tDiagnostics.uMaxAttempts = 3u;
    pResponse->tDiagnostics.uTotalDurationMs = 7u;
    pResponse->tDiagnostics.uResponseBodyBytes = 42u;
    return pResponse;
}

static bool mock_set_call(xllm_response* pResponse, size_t i, const char* sId, const char* sName, const char* sArgs)
{
    pResponse->pToolCalls[i].sId = test_strdup(sId);
    pResponse->pToolCalls[i].sName = test_strdup(sName);
    pResponse->pToolCalls[i].sArgumentsJson = test_strdup(sArgs);
    return pResponse->pToolCalls[i].sId && pResponse->pToolCalls[i].sName && pResponse->pToolCalls[i].sArgumentsJson;
}

static bool request_has_role(const xllm_request* pRequest, xllm_role eRole, size_t iAtLeast)
{
    size_t i;
    size_t iCount = 0u;
    for ( i = 0u; i < pRequest->iMessageCount; ++i ) {
        if ( pRequest->pMessages[i].eRole == eRole ) ++iCount;
    }
    return iCount >= iAtLeast;
}

static bool request_has_text(const xllm_request* pRequest, const char* sNeedle)
{
    size_t i;
    for ( i = 0u; i < pRequest->iMessageCount; ++i ) {
        const char* sText = pRequest->pMessages[i].sContent;
        if ( sText && strstr(sText, sNeedle) ) return true;
    }
    return false;
}

static xllm_result subagent_complete(
    void* pUserData,
    const xllm_request* pRequest,
    const xllm_stream_callbacks* pCallbacks,
    xllm_response** ppResponse,
    xllm_error* pError
)
{
    static const char sLongFinal[] =
        "Evidence report: the readable workspace file was inspected and the internal control directory was denied as required. "
        "The child received only the read tool, performed no writes or process execution, and cannot delegate recursively. "
        "Recommended next action: let the parent agent use this bounded evidence while retaining authority for every mutation. "
        "Additional padding verifies that the host byte budget truncates this final response deterministically without creating an artifact.";
    subagent_mock* pMock = (subagent_mock*)pUserData;
    xllm_response* pResponse;
    size_t i;
    bool bNames = pRequest && pRequest->iToolCount == 4u;
    (void)pCallbacks;
    (void)pError;
    *ppResponse = NULL;
    if ( !pRequest || !pMock ) return XLLM_RESULT_ERROR;
    for ( i = 0u; bNames && i < pRequest->iToolCount; ++i ) {
        const char* sName = pRequest->pTools[i].sName;
        if ( strcmp(sName, "read") != 0 && strcmp(sName, "glob") != 0 && strcmp(sName, "grep") != 0 && strcmp(sName, "ls") != 0 ) bNames = false;
    }
    pMock->bReadOnlyToolSet = pMock->bReadOnlyToolSet || bNames;
    ++pMock->uModelCalls;
    if ( pMock->uModelCalls == 1u ) {
        pResponse = mock_response("", 2u);
        if ( !pResponse ||
             !mock_set_call(pResponse, 0u, "sub_read", "read",
                "{\"path\":\"evidence.txt\",\"max_lines\":100}") ||
             !mock_set_call(pResponse, 1u, "sub_internal", "read",
                "{\"path\":\".xcode/secrets.local.json\",\"max_lines\":20}") ) {
            xllmResponseDestroy(pResponse);
            return XLLM_RESULT_ERROR;
        }
    } else {
        pMock->bSawReadableFile = request_has_text(pRequest, "readonly-evidence-marker") &&
            request_has_text(pRequest, "artifact writes disabled");
        pMock->bSawInternalDenial = request_has_text(pRequest, "denied by approval policy");
        pResponse = mock_response(sLongFinal, 0u);
    }
    *ppResponse = pResponse;
    return pResponse ? XLLM_RESULT_OK : XLLM_RESULT_ERROR;
}

static bool subagent_event(void* pUserData, const xwork_event* pEvent)
{
    subagent_mock* pMock = (subagent_mock*)pUserData;
    if ( !pMock || !pEvent ) return false;
    if ( pEvent->uAgentDepth != 1u || pEvent->uDelegationId != 1u ||
         pEvent->uParentAgentTurn != 42u ) pMock->bScopedEvents = false;
    if ( pEvent->eKind == XWORK_EVENT_AGENT_START ) ++pMock->uAgentStarts;
    if ( pEvent->eKind == XWORK_EVENT_AGENT_DONE ) ++pMock->uAgentDone;
    if ( pEvent->eKind == XWORK_EVENT_TOOL_START ) ++pMock->uToolStarts;
    if ( pEvent->eKind == XWORK_EVENT_TOOL_DONE ) ++pMock->uToolDone;
    return true;
}

static xllm_result mock_complete(
    void* pUserData,
    const xllm_request* pRequest,
    const xllm_stream_callbacks* pCallbacks,
    xllm_response** ppResponse,
    xllm_error* pError
)
{
    mock_model* pMock = (mock_model*)pUserData;
    xllm_response* pResponse = NULL;
    char* sLargeArgs = NULL;
    size_t i;
    (void)pError;
    *ppResponse = NULL;
    if ( pRequest->pCancel || pRequest->uDeadline != XLLM_DEADLINE_NEVER )
        pMock->bSawContext = true;
    if (request_has_text(pRequest, "Create a precise continuation summary")) {
        ++pMock->uCompactionCalls;
        if ( pMock->uCompactionCalls == 1u ) {
            pResponse = mock_response("TRUNCATED_SECRET", 0u);
            if (pResponse) {
                free(pResponse->sFinishReason);
                pResponse->sFinishReason = test_strdup("length");
            }
        } else if (pMock->uCompactionCalls == 2u) {
            CHECK(request_has_text(pRequest, "The last summary reached the output limit.") &&
                  !request_has_text(pRequest, "TRUNCATED_SECRET"),
                  "summary length correction omits the draft and keeps the quality budget");
            pResponse = mock_response("Objective: incomplete first compaction candidate.", 0u);
        } else {
            pResponse = mock_response(
                "Objective: test the xwork tool loop after compaction and finish the requested file workflow.\n"
                "Constraints: remain inside the workspace, preserve tool-call pairing, and verify every write.\n"
                "Architecture and decisions: use a durable session checkpoint while retaining the newest complete turn verbatim.\n"
                "Completed work: old synthetic rounds were inspected and their successful outcomes were retained.\n"
                "Current repository state: sandbox paths are active and the requested note workflow remains ready to execute.\n"
                "Verification evidence: the compacted prefix contains only completed turns with no unresolved tool calls.\n"
                "Open issues and risks: the requested edits and command verification are not complete yet.\n"
                "Exact next actions: execute the requested file tools, inspect results, run verification, and then report completion.",
                0u
            );
        }
    } else {
        if ( !pMock->bRegistryMutationBlocked && pMock->pAgent ) {
            xwork_error tRegistryError;
            xworkErrorInit(&tRegistryError);
            pMock->bRegistryMutationBlocked =
                !xworkAgentUnregisterTool(pMock->pAgent, "read", &tRegistryError) &&
                tRegistryError.eCode == XWORK_ERROR_CONTEXT;
        }
        ++pMock->uAgentCalls;
        pMock->bSawTools = pRequest->iToolCount == 12u;
        pMock->bSawParallel = pRequest->bParallelToolCalls;
        if ( pMock->uAgentCalls > 1u && request_has_role(pRequest, XLLM_ROLE_TOOL, 1u) ) pMock->bSawToolResults = true;
        if ( request_has_text(pRequest, "Objective: test the xwork tool loop after compaction") ) pMock->bSawCompactionSummary = true;
        if ( request_has_text(pRequest, "Completion verification gate") ) pMock->bSawVerificationGate = true;
        if ( pMock->uAgentCalls == 1u ) {
            xwork_buf tArgs = {0};
            pResponse = mock_response("", 6u);
            if ( !pResponse ) return XLLM_RESULT_ERROR;
            if ( !xwork__buf_append_cstr(&tArgs, "{\"path\":\"sandbox/note.txt\",\"content\":\"hello-") ) goto oom;
            for ( i = 0u; i < 1600u; ++i ) if ( !xwork__buf_append_char(&tArgs, (char)('a' + (i % 26u))) ) goto oom;
            if ( !xwork__buf_append_cstr(&tArgs, "note tail\",\"mode\":\"create\"}") ) goto oom;
            sLargeArgs = xwork__buf_detach(&tArgs);
            if ( !sLargeArgs ||
                 !mock_set_call(pResponse, 0u, "call_write", "write", sLargeArgs) ||
                 !mock_set_call(pResponse, 1u, "call_read", "read", "{\"path\":\"sandbox/note.txt\",\"max_lines\":20}") ||
                 !mock_set_call(pResponse, 2u, "call_escape", "read", "{\"path\":\"../outside.txt\"}") ||
                 !mock_set_call(pResponse, 3u, "call_list", "read", "{\"path\":\"sandbox/note.txt\",\"max_lines\":5}") ||
                 !mock_set_call(pResponse, 4u, "call_search", "read", "{\"path\":\"sandbox/note.txt\",\"start_line\":2,\"max_lines\":3}") ||
                 !mock_set_call(pResponse, 5u, "call_replace", "edit", "{\"path\":\"sandbox/note.txt\",\"edits\":[{\"old_text\":\"hello-\",\"new_text\":\"HELLO-\"}]}") ) goto oom;
        } else if ( pMock->uAgentCalls == 2u ) {
            pResponse = mock_response("", 1u);
            if ( !pResponse || !mock_set_call(pResponse, 0u, "call_patch", "edit",
                    "{\"path\":\"sandbox/note.txt\",\"edits\":[{\"old_text\":\"HELLO-\",\"new_text\":\"PATCHED-\"},{\"old_text\":\"note tail\",\"new_text\":\"EDITED tail\"}]}") ) goto oom;
        } else if ( pMock->uAgentCalls == 3u ) {
            pResponse = mock_response("The requested edits are complete.", 0u);
        } else if ( pMock->uAgentCalls == 4u ) {
            #if defined(_WIN32) || defined(_WIN64)
                static const char sVerifyArgs[] = "{\"argv\":[\"cmd\",\"/c\",\"type\",\"sandbox\\\\note.txt\"],\"timeout_ms\":10000}";
            #else
                static const char sVerifyArgs[] = "{\"argv\":[\"cat\",\"sandbox/note.txt\"],\"timeout_ms\":10000}";
            #endif
            pResponse = mock_response("", 1u);
            if ( !pResponse || !mock_set_call(pResponse, 0u, "call_exec", "exec",
                    sVerifyArgs) ) goto oom;
        } else {
            pResponse = mock_response("Implemented, inspected, edited, and verified the workspace file successfully.", 0u);
        }
    }
    free(sLargeArgs);
    if ( !pResponse ) return XLLM_RESULT_ERROR;
    if ( pCallbacks && pCallbacks->OnEvent && pResponse->sContent && pResponse->sContent[0] ) {
        xllm_event tEvent;
        memset(&tEvent, 0, sizeof(tEvent));
        tEvent.eKind = XLLM_EVENT_TEXT_DELTA;
        tEvent.as.tText.sData = pResponse->sContent;
        tEvent.as.tText.iLen = strlen(pResponse->sContent);
        if ( !pCallbacks->OnEvent(pCallbacks->pUserData, &tEvent) ) {
            xllmResponseDestroy(pResponse);
            return XLLM_RESULT_CANCELLED;
        }
    }
    *ppResponse = pResponse;
    return XLLM_RESULT_OK;
oom:
    free(sLargeArgs);
    xllmResponseDestroy(pResponse);
    return XLLM_RESULT_ERROR;
}

static bool on_event(void* pUserData, const xwork_event* pEvent)
{
    test_events* pEvents = (test_events*)pUserData;
    switch ( pEvent->eKind ) {
        case XWORK_EVENT_RECOVERY_WAIT:
            if (pEvent->tDiagnostics.uRetryAfterMs) ++pEvents->uWaits;
            else ++pEvents->uResumes;
            break;
        case XWORK_EVENT_MODEL_START:
            ++pEvents->uModelStarts;
            if ( pEvent->sModel && strcmp(pEvent->sModel, "mock-model") == 0 &&
                 pEvent->sRequestFingerprint && strlen(pEvent->sRequestFingerprint) == 16u &&
                 pEvent->iMessageCount > 0u && pEvent->iToolDefinitionCount == 12u &&
                 pEvent->uMaxOutputTokens > 0u ) pEvents->bRequestMetadata = true;
            break;
        case XWORK_EVENT_MODEL_TEXT_DELTA: ++pEvents->uTextDeltas; break;
        case XWORK_EVENT_MODEL_DONE:
            ++pEvents->uModelDone;
            if ( pEvent->sModel && strcmp(pEvent->sModel, "mock-model") == 0 &&
                 pEvent->sProviderRequestId && strcmp(pEvent->sProviderRequestId, "mock-request-id") == 0 &&
                 pEvent->sFinishReason && pEvent->uHttpStatus == 200u &&
                 pEvent->tDiagnostics.uAttemptCount == 1u && pEvent->tDiagnostics.uMaxAttempts == 1u ) {
                pEvents->bResponseMetadata = true;
            }
            break;
        case XWORK_EVENT_TOOL_START: ++pEvents->uToolStarts; break;
        case XWORK_EVENT_TOOL_DONE:
            ++pEvents->uToolDone;
            if ( pEvent->bSuccess ) ++pEvents->uToolSuccess;
            else ++pEvents->uToolFailure;
            if ( pEvent->sArtifactPath ) snprintf(pEvents->sLastArtifact, sizeof(pEvents->sLastArtifact), "%s", pEvent->sArtifactPath);
            break;
        case XWORK_EVENT_COMPACTION_REJECTED:
            ++pEvents->uRejectedCompactions;
            if ( pEvent->uCompactionAttempt == 1u &&
                 pEvent->tCompactionQuality.uMissingSections != 0u &&
                 !pEvent->tCompactionQuality.bAccepted ) pEvents->bCompactionQualityMetadata = true;
            break;
        case XWORK_EVENT_COMPACTION_DONE:
            ++pEvents->uCompactions;
            break;
        case XWORK_EVENT_ERROR: ++pEvents->uErrors; break;
        default: break;
    }
    return true;
}

static xwork_permission_decision on_permission(void* pUserData, const xwork_permission_request* pRequest)
{
    mock_model* pMock = (mock_model*)pUserData;
    ++pMock->uPermissionCalls;
    for (size_t resource=0; resource<pRequest->iResourceCount; ++resource) {
    if ( pRequest->pResources[resource].eKind == XWORK_RESOURCE_PATH && pRequest->pResources[resource].sResource && strstr(pRequest->pResources[resource].sResource, "sandbox") ) {
        pMock->bSawPathPermission = true;
    }
    if ( pRequest->pResources[resource].eKind == XWORK_RESOURCE_COMMAND && pRequest->pResources[resource].sResource && strstr(pRequest->pResources[resource].sResource, "sandbox") ) {
        pMock->bSawCommandPermission = true;
    }
    }
    if ( pRequest->eRisk == XWORK_RISK_HIGH ) pMock->bSawHighRiskPermission = true;
    return XWORK_PERMISSION_DEFAULT;
}

static xwork_hook_action on_hook(void* pUserData, const xwork_hook_event* pEvent)
{
    mock_model* pMock = (mock_model*)pUserData;
    if ( pEvent->ePhase == XWORK_HOOK_BEFORE_TOOL ) ++pMock->uBeforeToolHooks;
    else if ( pEvent->ePhase == XWORK_HOOK_AFTER_TOOL ) {
        ++pMock->uAfterToolHooks;
        if ( !pEvent->sOutput ) return XWORK_HOOK_CANCEL;
    }
    return XWORK_HOOK_CONTINUE;
}

static char* make_text(size_t iSize, char ch)
{
    char* sText = (char*)malloc(iSize + 1u);
    if ( !sText ) return NULL;
    memset(sText, ch, iSize);
    sText[iSize] = '\0';
    return sText;
}

static void test_process_text_normalization(void)
{
    static const unsigned char sOverlong[] = {0xC0u, 0xAFu};
    static const unsigned char sSurrogate[] = {0xEDu, 0xA0u, 0x80u};
    static const unsigned char sTooHigh[] = {0xF4u, 0x90u, 0x80u, 0x80u};
    static const unsigned char sTruncated[] = {0xE2u, 0x82u};
    static const unsigned char sLocalBytes[] = {
        0xCFu, 0xB5u, 0xCDu, 0xB3u, 0xD5u, 0xD2u, 0xB2u, 0xBBu,
        0xB5u, 0xBDu, 0xD6u, 0xB8u, 0xB6u, 0xA8u, 0xB5u, 0xC4u
    };
    static const unsigned char sBinary[] = {'a', 0u, 0xFFu, 'b'};
    xwork_buf tText = {0};

    CHECK(xrtUtf8Valid((xstrview){ "valid UTF-8: \xE4\xB8\xAD\xE6\x96\x87", 19u }, NULL), "strict UTF-8 accepts valid Unicode text");
    CHECK(!xrtUtf8Valid((xstrview){ (const char*)sOverlong, sizeof(sOverlong) }, NULL), "strict UTF-8 rejects overlong encodings");
    CHECK(!xrtUtf8Valid((xstrview){ (const char*)sSurrogate, sizeof(sSurrogate) }, NULL), "strict UTF-8 rejects surrogate code points");
    CHECK(!xrtUtf8Valid((xstrview){ (const char*)sTooHigh, sizeof(sTooHigh) }, NULL), "strict UTF-8 rejects code points above U+10FFFF");
    CHECK(!xrtUtf8Valid((xstrview){ (const char*)sTruncated, sizeof(sTruncated) }, NULL), "strict UTF-8 rejects truncated sequences");

    CHECK(xwork__buf_append_process_text(&tText, sLocalBytes, sizeof(sLocalBytes)), "local process bytes normalize without loss of control flow");
    CHECK(tText.pData && xrtUtf8Valid((xstrview){ tText.pData, tText.iLen }, NULL), "normalized process output is valid UTF-8");
    xwork__buf_unit(&tText);

    CHECK(xwork__buf_append_process_text(&tText, sBinary, sizeof(sBinary)), "binary-like process output is safely represented");
    CHECK(tText.pData && strstr(tText.pData, "\\x00") && strstr(tText.pData, "\\xFF"), "binary bytes are escaped instead of entering JSON");
    CHECK(tText.pData && xrtUtf8Valid((xstrview){ tText.pData, tText.iLen }, NULL), "escaped binary representation remains valid UTF-8");
    xwork__buf_unit(&tText);
}

static void test_agent_loop(void)
{
    static const char sWorkspace[] = "tests/tmp_xwork";
    static const char sSessionPath[] = "tests/tmp_xwork/.xcode/session.json";
    xllm_session_config tSessionConfig;
    xllm_session* pSession;
    xllm_error tLlmError;
    xwork_agent_config tAgentConfig;
    xwork_agent* pAgent;
    xwork_mcp_client* pMcpClient = NULL;
    xcancel* pCancel = NULL;
    xwork_error tError;
    xwork_run_result tResult;
    mock_model tMock;
    test_events tEvents;
    /* Leave space for the real builtin schemas during the later one-call
     * resume check, while still crossing the initial compaction threshold. */
    char* sOld = make_text(1700u, 'x');
    char* sFile = NULL;
    char* sArtifactAbsolute = NULL;
    size_t iFileSize = 0u;
    uint32_t uCompactionsBeforeExplicit = 0u;
    const xwork_tool_entry* pPatchTool;
    const xwork_tool_entry* pStartTool;
    const xwork_tool_entry* pWriteProcessTool;
    const xwork_tool_entry* pPollTool;
    const xwork_tool_entry* pExecTool;
    xwork_tool_context tPatchContext;
    xwork_tool_output tPatchOutput;
    xwork_tool_output tProcessOutput;
    unsigned long long uManagedId = 0u;
    xwork_result eAgentRun;
    uint64_t uInterruptedTurn = 0u;
    unsigned i;

    memset(&tMock, 0, sizeof(tMock));
    memset(&tEvents, 0, sizeof(tEvents));
    memset(&tResult, 0, sizeof(tResult));
    (void)xrtDirRemoveAll(sWorkspace);
    CHECK(xrtDirCreateAll((str)sWorkspace), "test workspace created");

    xllmSessionConfigInit(&tSessionConfig);
    /* The mock compaction script speaks the v2 durable 8-section format;
     * session v3 defaults to the Pi coding style, so select durable here. */
    tSessionConfig.sSummaryStyle = "durable";
    tSessionConfig.uContextWindowTokens = 8000u;
    tSessionConfig.uMaxOutputTokens = 600u;
    tSessionConfig.uSafetyReserveTokens = 100u;
    tSessionConfig.uRecentTurnsToKeep = 1u;
    tSessionConfig.uSummaryMaxTokens = 400u;
    tSessionConfig.fCompactTrigger = 0.80;
    pSession = xllmSessionCreate(&tSessionConfig, &tLlmError);
    CHECK(pSession != NULL, "small session created for deterministic compaction");
    if ( !pSession || !sOld ) goto cleanup;
    CHECK(xllmSessionAddText(pSession, 0u, XLLM_ROLE_SYSTEM, "Pinned test agent contract.", XLLM_SESSION_ENTRY_PINNED), "pinned system message added");
    for ( i = 0u; i < 7u; ++i ) {
        uint64_t uTurn = xllmSessionBeginTurn(pSession);
        CHECK(xllmSessionAddText(pSession, uTurn, XLLM_ROLE_USER, sOld, 0u), "old user context added");
        CHECK(xllmSessionAddText(pSession, uTurn, XLLM_ROLE_ASSISTANT, sOld, 0u), "old assistant context added");
    }

    xworkAgentConfigInit(&tAgentConfig);
    CHECK(tAgentConfig.uMaxAgentTurns == 0u, "agent turns are unlimited by default");
    tAgentConfig.pSession = pSession;
    tAgentConfig.sWorkspaceRoot = sWorkspace;
    tAgentConfig.sSessionPath = sSessionPath;
    tAgentConfig.sModel = "mock-model";
    tAgentConfig.sReasoningEffort = "high";
    pCancel = xrtCancelCreate();
    tAgentConfig.pCancel = pCancel;
    tAgentConfig.OnAcquireModel = acquire_mock_complete;
    tAgentConfig.pModelUserData = &tMock;
    tAgentConfig.OnEvent = on_event;
    tAgentConfig.pEventUserData = &tEvents;
    tAgentConfig.OnPermission = on_permission;
    tAgentConfig.pPermissionUserData = &tMock;
    tAgentConfig.OnHook = on_hook;
    tAgentConfig.pHookUserData = &tMock;
    tAgentConfig.ResultLimits.MaxBytes = 300u;
    pAgent = xworkAgentCreate(&tAgentConfig, &tError);
    CHECK(pAgent != NULL, "agent creates with injected model boundary");
    CHECK(pAgent && xworkAgentToolCount(pAgent) == 12u, "eleven practical builtin tools registered");
    if ( !pAgent ) goto cleanup;
    tMock.pAgent = pAgent;

    {
        xwork_tool_info tInfo;
        xwork_tool_definition tDynamic;
        uint64_t uGeneration = xworkAgentToolRegistryGeneration(pAgent);
        size_t iRemoved = 0u;
        memset(&tInfo, 0, sizeof(tInfo));
        memset(&tDynamic, 0, sizeof(tDynamic));
        tDynamic.sName = "registry_probe";
        tDynamic.sDescription = "Exercise dynamic registry lifecycle.";
        tDynamic.sParametersJson = "{\"type\":\"object\",\"additionalProperties\":false}";
        tDynamic.bStrict = true;
        tDynamic.uEffects = XWORK_TOOL_EFFECT_READ_ONLY;
        tDynamic.OnExecute = registry_probe_execute;
        tDynamic.sSource = "test.dynamic";
        CHECK(xworkAgentToolAt(pAgent, 0u, &tInfo) && tInfo.sSource &&
            strcmp(tInfo.sSource, "builtin") == 0,
            "tool registry enumeration exposes stable source metadata");
        CHECK(xworkAgentRegisterTool(pAgent, &tDynamic, &tError) &&
            xworkAgentToolCount(pAgent) == 13u &&
            xworkAgentToolRegistryGeneration(pAgent) == uGeneration + 1u,
            "dynamic tool registration advances the registry generation");
        xworkErrorInit(&tError);
        CHECK(xworkAgentUnregisterToolsBySource(pAgent, "test.dynamic", &iRemoved, &tError) &&
            iRemoved == 1u && xworkAgentToolCount(pAgent) == 12u &&
            xworkAgentToolRegistryGeneration(pAgent) == uGeneration + 2u,
            "bulk source removal atomically retires dynamic tools");
    }

    {
        const char* arrMcpArgs[] = {"--mcp-test-server"};
        xwork_mcp_stdio_config tMcpConfig;
        xwork_mcp_info tMcpInfo;
        const xwork_tool_entry* pMcpTool;
        xwork_tool_context tMcpToolContext;
        xwork_tool_output tMcpOutput;
        size_t iRemoved = 0u;
        xworkMcpStdioConfigInit(&tMcpConfig);
        tMcpConfig.sServerName = "phase3";
        tMcpConfig.sProtocolVersion = "2025-11-25";
        tMcpConfig.sProgram = g_sSelfPath;
        tMcpConfig.psArguments = arrMcpArgs;
        tMcpConfig.iArgumentCount = 1u;
        tMcpConfig.uRequestTimeoutMs = 5000u;
        pMcpClient = xworkMcpClientCreate(&tMcpConfig, &tError);
        CHECK(pMcpClient && xworkMcpClientConnect(pMcpClient, &tError),
            "MCP stdio client completes initialize and initialized handshake");
        CHECK(pMcpClient && xworkMcpClientRefreshTools(pMcpClient, pAgent, &tError) &&
            xworkAgentToolCount(pAgent) == 13u,
            "MCP tools/list dynamically registers namespaced proxy tools");
        pMcpTool = xwork__find_tool(pAgent, "mcp__phase3__echo");
        memset(&tMcpToolContext, 0, sizeof(tMcpToolContext));
        tMcpToolContext.pAgent = pAgent;
        tMcpToolContext.sWorkspaceRoot = sWorkspace;
        xworkToolOutputInit(&tMcpOutput);
        CHECK(pMcpTool && strcmp(pMcpTool->sSource, "mcp:phase3") == 0 &&
            pMcpTool->uEffects == XWORK_TOOL_EFFECT_EXTERNAL_SERVICE,
            "MCP proxies retain source ownership and distrust read-only hints by default");
        CHECK(pMcpTool && test_entry_execute(pMcpTool,
                pMcpTool->pUserData, &tMcpToolContext,
                "{\"text\":\"hello mcp\"}", &tMcpOutput, &tError) == XWORK_RESULT_OK &&
            tMcpOutput.bSuccess && tMcpOutput.sContent &&
            strstr(tMcpOutput.sContent, "echo: hello mcp") &&
            strstr(tMcpOutput.sContent, "structured_content"),
            "MCP tools/call returns text and structured content through the proxy");
        xworkToolOutputUnit(&tMcpOutput);
        memset(&tMcpInfo, 0, sizeof(tMcpInfo));
        CHECK(xworkMcpClientGetInfo(pMcpClient, &tMcpInfo) && tMcpInfo.bConnected &&
            tMcpInfo.iToolCount == 1u && tMcpInfo.uRequestsCompleted == 3u &&
            strcmp(tMcpInfo.sProtocolVersion, "2025-11-25") == 0,
            "MCP diagnostics expose negotiated version, tool count, and request count");
        {
            double uStartedMs = xrtTimer();
            xwork_result eMcpDeadlineResult;
            uint64_t uElapsedMs;
            xworkToolOutputInit(&tMcpOutput);
            eMcpDeadlineResult = xworkMcpClientCallTool(
                pMcpClient, "echo", "{\"text\":\"delay\"}", NULL,xllmDeadlineAfterUs(100000u), &tMcpOutput, &tError);
            uElapsedMs = (xrtTimer() - uStartedMs) * 1000.0;
            if ( eMcpDeadlineResult != XWORK_RESULT_TIMEOUT ||
                 tError.eCode != XWORK_ERROR_TIMEOUT || uElapsedMs >= 2000u ) {
                fprintf(stderr, "MCP deadline: result=%d error=%d elapsed=%llu message=%s\n",
                    (int)eMcpDeadlineResult, (int)tError.eCode,
                    (unsigned long long)uElapsedMs, tError.sMessage);
            }
            CHECK(eMcpDeadlineResult == XWORK_RESULT_TIMEOUT &&
                tError.eCode == XWORK_ERROR_TIMEOUT &&
                uElapsedMs < 2000u,
                "MCP tool calls honor operation deadlines and send cancellation promptly");
            xworkToolOutputUnit(&tMcpOutput);
        }
        CHECK(xworkAgentUnregisterToolsBySource(
                pAgent, "mcp:phase3", &iRemoved, &tError) && iRemoved == 1u &&
            xworkAgentToolCount(pAgent) == 12u,
            "MCP source can be detached without disturbing builtin tools");
        xworkMcpClientDestroy(pMcpClient);
        pMcpClient = NULL;
    }

    eAgentRun = xworkAgentRun(pAgent, "Create and verify the requested note file.", &tResult, &tError);
    if ( eAgentRun != XWORK_RESULT_OK ) {
        fprintf(stderr, "agent loop error: result=%d code=%s message=%s\n",
            (int)eAgentRun, xworkErrorCodeName(tError.eCode), tError.sMessage);
    }
    CHECK(eAgentRun == XWORK_RESULT_OK, "multi-turn tool loop completes");
    CHECK(tMock.bRegistryMutationBlocked,
        "tool registry mutation is rejected while an agent run is active");
    CHECK(tResult.sFinalText && strstr(tResult.sFinalText, "verified"), "final assistant response returned");
    CHECK(tResult.uAgentTurns == 5u && tResult.uToolCalls == 8u, "verification gate adds one model turn while eight tool calls run");
    CHECK(tResult.uCompactions >= 1u && tMock.uCompactionCalls == tResult.uCompactions + 2u &&
        tResult.uRejectedCompactionSummaries == 1u,
        "rejected compaction is corrected before the durable checkpoint advances");
    CHECK(tEvents.uCompactions == tResult.uCompactions && tEvents.uRejectedCompactions == 2u &&
        tEvents.bCompactionQualityMetadata && tEvents.uErrors == 0u,
        "compaction quality and completion events are balanced");
    CHECK(tEvents.uModelStarts == tResult.uAgentTurns && tEvents.uModelDone == tResult.uAgentTurns &&
          tEvents.bRequestMetadata && tEvents.bResponseMetadata,
        "model lifecycle events expose reproducible request and provider diagnostics");
    CHECK(tMock.bSawTools && tMock.bSawParallel && tMock.bSawToolResults && tMock.bSawContext,
        "tools, parallel flag, continuity, and operation context reach model");
    CHECK(tMock.bSawCompactionSummary, "post-compaction model turns receive the summary checkpoint");
    CHECK(tMock.bSawVerificationGate, "premature completion receives a durable verification-gate prompt");
    CHECK(tMock.uPermissionCalls == 8u && tMock.bSawPathPermission && tMock.bSawCommandPermission && tMock.bSawHighRiskPermission,
        "structured permission callback sees every tool plus path, command, and risk metadata");
    CHECK(tMock.uBeforeToolHooks == 8u && tMock.uAfterToolHooks == 8u, "before/after tool hooks bracket every executed tool");
    CHECK(tEvents.uToolStarts == 8u && tEvents.uToolDone == 8u, "tool lifecycle events are balanced");
    CHECK(tEvents.uToolSuccess == 7u && tEvents.uToolFailure == 1u, "seven builtin operations succeed and escape is a tool-level failure");
    CHECK(tEvents.sLastArtifact[0] != '\0', "oversized tool output spills to an artifact");
    CHECK(xrtFileExists((str)sSessionPath), "session autosaves atomically during the run");

    memset(&tPatchContext, 0, sizeof(tPatchContext));
    xworkToolOutputInit(&tPatchOutput);
    pPatchTool = xwork__find_tool(pAgent, "edit");
    tPatchContext.pAgent = pAgent;
    /* 0-match edit returns candidate context lines (self-correction). */
    CHECK(pPatchTool && test_entry_execute(pPatchTool, pPatchTool->pUserData, &tPatchContext,
        "{\"path\":\"sandbox/note.txt\",\"edits\":[{\"old_text\":\"NOT-PRESENT-TEXT\",\"new_text\":\"X\"}]}",
        &tPatchOutput, &tError) == XWORK_RESULT_OK && !tPatchOutput.bSuccess &&
        tPatchOutput.sContent && strstr(tPatchOutput.sContent, "context") &&
        strstr(tPatchOutput.sContent, "0 matches"),
        "0-match edit returns numbered candidate lines for self-correction");
    xworkToolOutputUnit(&tPatchOutput);
    xworkToolOutputInit(&tPatchOutput);
    /* Ambiguous edit (no replace_all) lists the matching lines. */
    CHECK(pPatchTool && test_entry_execute(pPatchTool, pPatchTool->pUserData, &tPatchContext,
        "{\"path\":\"sandbox/note.txt\",\"edits\":[{\"old_text\":\"abc\",\"new_text\":\"X\"}]}",
        &tPatchOutput, &tError) == XWORK_RESULT_OK && !tPatchOutput.bSuccess &&
        tPatchOutput.sContent && strstr(tPatchOutput.sContent, "times"),
        "ambiguous edit reports match count and candidates");
    xworkToolOutputUnit(&tPatchOutput);

    sFile = (char*)xrtFileReadAll("tests/tmp_xwork/sandbox/note.txt", &iFileSize);
    CHECK(sFile && iFileSize > 1600u && strncmp(sFile, "PATCHED-", 8u) == 0, "workspace file was created then edited by both edit tools");
    CHECK(!xrtFileExists((str)"tests/tmp_xwork/sandbox/note.txt/child.txt"), "failed edit left no partial target behind");

    pStartTool = xwork__find_tool(pAgent, "spawn");
    pWriteProcessTool = xwork__find_tool(pAgent, "stdin");
    pPollTool = xwork__find_tool(pAgent, "poll");
    xworkToolOutputInit(&tProcessOutput);
#if defined(_WIN32)
    CHECK(pStartTool && test_entry_execute(pStartTool, pStartTool->pUserData, &tPatchContext,
        "{\"argv\":[\"findstr\",\"persistent\"]}", &tProcessOutput, &tError) == XWORK_RESULT_OK &&
        tProcessOutput.bSuccess && tProcessOutput.sContent && test_task_id(tProcessOutput.sContent, &uManagedId) == 1,
        "spawn starts and returns a stable task id");
#else
    CHECK(pStartTool && test_entry_execute(pStartTool, pStartTool->pUserData, &tPatchContext,
        "{\"argv\":[\"grep\",\"persistent\"]}", &tProcessOutput, &tError) == XWORK_RESULT_OK &&
        tProcessOutput.bSuccess && tProcessOutput.sContent && test_task_id(tProcessOutput.sContent, &uManagedId) == 1,
        "spawn starts and returns a stable task id");
#endif
    xworkToolOutputUnit(&tProcessOutput);
    xworkToolOutputInit(&tProcessOutput);
    if ( uManagedId ) {
        char sProcessArgs[512];
        snprintf(sProcessArgs, sizeof(sProcessArgs),
            "{\"task_id\":%llu,\"input\":\"persistent hello\",\"append_newline\":true,\"close_stdin\":true}", uManagedId);
        CHECK(pWriteProcessTool && test_entry_execute(pWriteProcessTool, pWriteProcessTool->pUserData, &tPatchContext,
            sProcessArgs, &tProcessOutput, &tError) == XWORK_RESULT_OK && tProcessOutput.bSuccess,
            "stdin writes and an explicit stdin close work");
        xworkToolOutputUnit(&tProcessOutput);
        xworkToolOutputInit(&tProcessOutput);
        CHECK(test_wait_task(pAgent, uManagedId, &tError), "stdin process terminates after EOF");
        snprintf(sProcessArgs, sizeof(sProcessArgs),
            "{\"task_id\":%llu,\"wait_ms\":5000,\"release\":true}", uManagedId);
        CHECK(pPollTool && test_entry_execute(pPollTool, pPollTool->pUserData, &tPatchContext,
            sProcessArgs, &tProcessOutput, &tError) == XWORK_RESULT_OK && tProcessOutput.bSuccess &&
            tProcessOutput.sContent && test_task_stdout(pAgent, uManagedId, "persistent hello", &tError) && strstr(tProcessOutput.sContent, "\"state\":\"succeeded\""),
            "poll returns incremental output and final exit state");
        CHECK(xworkRuntimeReleaseTask(pAgent->pRuntime, uManagedId, &tError) && pAgent->pRuntime->iTaskCount == 0u, "released task leaves no live registry entry");
    }
    xworkToolOutputUnit(&tProcessOutput);

    pExecTool = xwork__find_tool(pAgent, "exec");
    xworkToolOutputInit(&tProcessOutput);
#if defined(_WIN32)
    CHECK(pExecTool && test_entry_execute(pExecTool, pExecTool->pUserData, &tPatchContext,
        "{\"argv\":[\"cmd\",\"/c\",\"exit\",\"7\"],\"expected_exit_codes\":[7]}",
        &tProcessOutput, &tError) == XWORK_RESULT_OK && tProcessOutput.bSuccess &&
        tProcessOutput.sContent && strstr(tProcessOutput.sContent, "\"exit_code\":7") &&
        strstr(tProcessOutput.sContent, "\"exit_expected\":true"),
        "exec accepts an explicitly expected nonzero exit code");
#else
    CHECK(pExecTool && test_entry_execute(pExecTool, pExecTool->pUserData, &tPatchContext,
        "{\"argv\":[\"sh\",\"-c\",\"exit 7\"],\"expected_exit_codes\":[7]}",
        &tProcessOutput, &tError) == XWORK_RESULT_OK && tProcessOutput.bSuccess &&
        tProcessOutput.sContent && strstr(tProcessOutput.sContent, "\"exit_code\":7") &&
        strstr(tProcessOutput.sContent, "\"exit_expected\":true"),
        "exec accepts an explicitly expected nonzero exit code");
#endif
    xworkToolOutputUnit(&tProcessOutput);
    xworkToolOutputInit(&tProcessOutput);
#if defined(_WIN32)
    CHECK(pExecTool && test_entry_execute(pExecTool, pExecTool->pUserData, &tPatchContext,
        "{\"argv\":[\"cmd\",\"/c\",\"exit\",\"7\"]}", &tProcessOutput, &tError) == XWORK_RESULT_OK &&
        !tProcessOutput.bSuccess && tProcessOutput.sContent && strstr(tProcessOutput.sContent, "\"exit_expected\":false"),
        "exec still rejects a nonzero exit code by default");
#else
    CHECK(pExecTool && test_entry_execute(pExecTool, pExecTool->pUserData, &tPatchContext,
        "{\"argv\":[\"sh\",\"-c\",\"exit 7\"]}", &tProcessOutput, &tError) == XWORK_RESULT_OK &&
        !tProcessOutput.bSuccess && tProcessOutput.sContent && strstr(tProcessOutput.sContent, "\"exit_expected\":false"),
        "exec still rejects a nonzero exit code by default");
#endif
    xworkToolOutputUnit(&tProcessOutput);
    xworkToolOutputInit(&tProcessOutput);
    CHECK(pExecTool && test_entry_execute(pExecTool, pExecTool->pUserData, &tPatchContext,
        "{\"argv\":[\"echo\",\"invalid\"],\"expected_exit_codes\":[]}",
        &tProcessOutput, &tError) == XWORK_RESULT_OK && !tProcessOutput.bSuccess &&
        tProcessOutput.sContent && strstr(tProcessOutput.sContent, "expected_exit_codes"),
        "exec command rejects an empty expected exit-code contract");
    xworkToolOutputUnit(&tProcessOutput);

    if ( tEvents.sLastArtifact[0] ) {
        sArtifactAbsolute = xrtPathJoin(sWorkspace, tEvents.sLastArtifact);
        CHECK(sArtifactAbsolute && xrtFileExists((str)sArtifactAbsolute), "full oversized output artifact exists");
    }
    CHECK(!xrtFileExists((str)"tests/outside.txt"), "workspace escape tool call could not access outside path");
    CHECK(tError.eCode == XWORK_ERROR_NONE, "successful run does not leak a stale recoverable tool error");
    uCompactionsBeforeExplicit = tMock.uCompactionCalls;
    CHECK(xworkAgentCompact(pAgent, &tError) == XWORK_RESULT_ERROR &&
          strstr(tError.sMessage, "would not reduce") != NULL,
          "replacing a short prefix by a longer checkpoint is rejected before commit");
    CHECK(tMock.uCompactionCalls == uCompactionsBeforeExplicit + 1u &&
        tEvents.uCompactions + tEvents.uRejectedCompactions == tMock.uCompactionCalls,
        "explicit compaction adds one model summary and lifecycle event");

    {
        xllm_tool_call arrInterruptedCalls[2];
        xllm_response tInterruptedResponse;
        xllm_session_stats tInterruptedStats;
        const char* sVerifyArgs;
        memset(arrInterruptedCalls, 0, sizeof(arrInterruptedCalls));
        memset(&tInterruptedResponse, 0, sizeof(tInterruptedResponse));
        arrInterruptedCalls[0].sId = "call_recovered_list";
        arrInterruptedCalls[0].sName = "read";
        arrInterruptedCalls[0].sArgumentsJson = "{\"path\":\"sandbox\"}";
        arrInterruptedCalls[1].sId = "call_recovered_verify";
        arrInterruptedCalls[1].sName = "exec";
#if defined(_WIN32)
        sVerifyArgs = "{\"argv\":[\"cmd\",\"/c\",\"type\",\"sandbox\\\\note.txt\"]}";
#else
        sVerifyArgs = "{\"argv\":[\"cat\",\"sandbox/note.txt\"]}";
#endif
        arrInterruptedCalls[1].sArgumentsJson = (char*)sVerifyArgs;
        tInterruptedResponse.pToolCalls = arrInterruptedCalls;
        tInterruptedResponse.iToolCallCount = 2u;
        uInterruptedTurn = xllmSessionBeginTurn(pSession);
        CHECK(uInterruptedTurn &&
            xllmSessionAddText(pSession, uInterruptedTurn, XLLM_ROLE_USER, "Finish this interrupted verification batch.", 0u) &&
            xllmSessionAddAssistantResponse(pSession, uInterruptedTurn, &tInterruptedResponse) &&
            xllmSessionAddToolResult(pSession, uInterruptedTurn, "call_recovered_list", "status: success", NULL),
            "interrupted batch fixture records one completed and one pending tool");
        CHECK(xllmSessionGetStats(pSession, &tInterruptedStats) && tInterruptedStats.uPendingToolCalls == 1u,
            "interrupted batch exposes one pending tool before resume");
        xworkRunResultUnit(&tResult);
        CHECK(xworkAgentRun(pAgent, "This prompt must not be appended.", &tResult, &tError) == XWORK_RESULT_ERROR &&
            tError.eCode == XWORK_ERROR_CONTEXT && xllmSessionCurrentTurn(pSession) == uInterruptedTurn,
            "normal run refuses to duplicate a prompt over interrupted work");
        xwork_recovery_snapshot* recovery = xworkAgentRecoverySnapshot(pAgent, &tError);
        xwork_recovery_call_info call;
        xwork_recovery_decision decision;
        xwork_resume_options options;
        xworkRecoveryCallInfoInit(&call);
        xworkRecoveryDecisionInit(&decision);
        xworkResumeOptionsInit(&options);
        CHECK(recovery && xworkRecoverySnapshotAt(recovery, 0u, &call), "pending command has a recovery identity");
        decision.sToolCallId = call.sToolCallId;
        memcpy(decision.sExecutionId, call.sExecutionId, sizeof(decision.sExecutionId));
        decision.eAction = XWORK_RECOVERY_RETRY;
        options.pDecisions = &decision;
        options.iDecisionCount = 1u;
        CHECK(xworkAgentResumeWithOptions(pAgent, &options, &tResult, &tError) == XWORK_RESULT_OK,
            "explicit retry resumes the uncertain command and model loop");
        xworkRecoverySnapshotRelease(recovery);
        CHECK(tResult.uToolCalls == 1u && tResult.uModelCalls == 1u &&
            tResult.sFinalText && strstr(tResult.sFinalText, "verified"),
            "resumed run reports only newly recovered work and returns final text");
        CHECK(xllmSessionGetStats(pSession, &tInterruptedStats) && tInterruptedStats.uPendingToolCalls == 0u,
            "resumed run durably resolves the pending tool call");
    }

    xworkRunResultUnit(&tResult);
    xworkAgentDestroy(pAgent);
cleanup:
    xworkMcpClientDestroy(pMcpClient);
    xrtCancelDestroy(pCancel);
    if ( sFile && iFileSize ) xrtFree(sFile);
    if ( sArtifactAbsolute ) xrtFree(sArtifactAbsolute);
    free(sOld);
    xllmSessionDestroy(pSession);
    (void)xrtDirRemoveAll(sWorkspace);
}

static void test_readonly_subagent(void)
{
    static const char sWorkspace[] = "tests/tmp_xwork_subagent";
    char sEvidence[2048];
    xllm_session_config tSessionConfig;
    xllm_session* pSession = NULL;
    xllm_error tLlmError;
    xwork_agent_config tAgentConfig;
    xwork_agent* pParent = NULL;
    xwork_readonly_subagent_config tSubagentConfig;
    xwork_run_result tResult;
    xwork_error tError;
    subagent_mock tMock;
    xwork_result eResult = XWORK_RESULT_ERROR;
    size_t i;
    memset(&tMock, 0, sizeof(tMock));
    tMock.bScopedEvents = true;
    memset(&tResult, 0, sizeof(tResult));
    for ( i = 0u; i + 1u < sizeof(sEvidence); ++i ) {
        static const char sMarker[] = "readonly-evidence-marker ";
        sEvidence[i] = sMarker[i % (sizeof(sMarker) - 1u)];
    }
    sEvidence[sizeof(sEvidence) - 1u] = '\0';
    (void)xrtDirRemoveAll(sWorkspace);
    CHECK(xrtDirCreateAll("tests/tmp_xwork_subagent/.xcode") &&
          xrtFileWriteAtomic("tests/tmp_xwork_subagent/evidence.txt",
            (xbytesview){ (const uint8*)sEvidence, strlen(sEvidence) }) &&
          xrtFileWriteAtomic("tests/tmp_xwork_subagent/.xcode/secrets.local.json",
            (xbytesview){ (const uint8*)"private-fixture", strlen("private-fixture") }),
        "read-only subagent workspace and protected internal fixture created");
    xllmSessionConfigInit(&tSessionConfig);
    pSession = xllmSessionCreate(&tSessionConfig, &tLlmError);
    xworkAgentConfigInit(&tAgentConfig);
    tAgentConfig.pSession = pSession;
    tAgentConfig.sWorkspaceRoot = sWorkspace;
    tAgentConfig.OnAcquireModel = acquire_subagent_complete;
    tAgentConfig.pModelUserData = &tMock;
    tAgentConfig.bRegisterBuiltinTools = false;
    tAgentConfig.ResultLimits.MaxBytes = 128u;
    pParent = xworkAgentCreate(&tAgentConfig, &tError);
    CHECK(pSession && pParent && xworkAgentToolCount(pParent) == 0u,
        "parent fixture creates without exposing tools to the child implicitly");
    xworkReadOnlySubagentConfigInit(&tSubagentConfig);
    tSubagentConfig.uParentAgentTurn = 42u;
    tSubagentConfig.uTimeoutMs = 5000u;
    tSubagentConfig.uMaxAgentTurns = 4u;
    tSubagentConfig.uMaxOutputTokens = 1024u;
    tSubagentConfig.iMaxFinalBytes = 256u;
    tSubagentConfig.OnEvent = subagent_event;
    tSubagentConfig.pEventUserData = &tMock;
    if ( pParent ) {
        eResult = xworkAgentRunReadOnlySubagent(
            pParent, &tSubagentConfig, "Inspect evidence and report isolation.",
            &tResult, &tError);
    }
    CHECK(eResult == XWORK_RESULT_OK && tMock.uModelCalls == 2u &&
          tResult.uAgentTurns == 2u && tResult.uToolCalls == 2u,
        "isolated read-only subagent completes a bounded tool loop");
    CHECK(tMock.bReadOnlyToolSet && tMock.bSawReadableFile && tMock.bSawInternalDenial,
        "subagent exposes only inspection tools and denies internal control paths");
    CHECK(tMock.bScopedEvents && tMock.uAgentStarts == 1u && tMock.uAgentDone == 1u &&
          tMock.uToolStarts == 2u && tMock.uToolDone == 2u &&
          tResult.uAgentDepth == 1u && tResult.uDelegationId == 1u,
        "subagent lifecycle is tagged with depth, delegation, and parent turn");
    CHECK(tResult.sFinalText && strlen(tResult.sFinalText) <= 256u &&
          strstr(tResult.sFinalText, "truncated by host budget") &&
          !xrtDirExists((str)"tests/tmp_xwork_subagent/.xcode/artifacts"),
        "subagent final output is capped without artifact side effects");
    xworkRunResultUnit(&tResult);
    memset(&tResult, 0, sizeof(tResult));
    tMock.uModelCalls = 0u;
    tSubagentConfig.uMaxAgentTurns = 1u;
    tSubagentConfig.OnEvent = NULL;
    tSubagentConfig.pEventUserData = NULL;
    eResult = pParent ? xworkAgentRunReadOnlySubagent(
        pParent, &tSubagentConfig, "Exercise the hard child turn budget.",
        &tResult, &tError) : XWORK_RESULT_ERROR;
    CHECK(eResult == XWORK_RESULT_LIMIT && tError.eCode == XWORK_ERROR_LOOP_GUARD &&
          tResult.uAgentTurns == 1u && tResult.uAgentDepth == 1u &&
          tResult.uDelegationId == 2u,
        "subagent hard turn budget stops an unfinished child deterministically");
    xworkRunResultUnit(&tResult);
    xworkAgentDestroy(pParent);
    xllmSessionDestroy(pSession);
    (void)xrtDirRemoveAll(sWorkspace);
}

typedef struct restart_fixture {
    unsigned attempts;
    bool always_interrupt, veto, renew, separated, step_budget;
    unsigned unavailable, refused, failures;
    bool repeat_refusal;
    uint64_t estimated;
    bool reject;
    unsigned ready, released, retry, storage, waits, cooling, delay;
    unsigned reconnect, probes;
    unsigned stream_limit, stream_retries, header_eof;
} restart_fixture;

static bool restart_include(void *data, const char *name)
{
    (void)data;
    return !strcmp(name, "read");
}

static xwork_model_admission restart_admit(void *data, const xwork_model_view *view, xllm_error *error)
{
    restart_fixture *fixture = data;
    ++fixture->ready;
    CHECK(view->iToolCount == 1 && !strcmp(view->pTools[0].sName, "read") &&
          view->uDemandTokens >= view->uToolTokens && view->uToolTokens &&
          view->uMaxOutputTokens == 128u && view->uRequestConditions &&
          !strcmp(view->sModel, "stream-route") && view->iMessageCount &&
          (fixture->separated || !strcmp(view->pMessages[view->iMessageCount - 1].sContent, "Reply once")),
          "route receives the bound public input and final tool estimate");
    if (fixture->reject) error->eCode = XLLM_ERROR_LIMIT;
    if (fixture->storage) {
        --fixture->storage;
        return XWORK_MODEL_STORAGE_UNAVAILABLE;
    }
    return fixture->reject ? XWORK_MODEL_REFUSE : XWORK_MODEL_ADMIT;
}

static xwork_result restart_storage(void *data, xwork_agent_extension_context *ctx, xwork_error *error)
{
    restart_fixture *fixture = data;
    (void)error;
    if (ctx->ePhase == XWORK_AGENT_EXTENSION_RECOVERY) {
        CHECK(!strcmp(ctx->sRecoveryStage, "storage") && ctx->bRecoverySafe &&
              fixture->ready == fixture->released && !fixture->attempts,
              "admission waiting releases credentials before any exchange");
        ++fixture->waits;
        ctx->bRecoveryHandled = fixture->waits <= 2u;
        ctx->uRecoveryDelayMs = 1;
    }
    return XWORK_RESULT_OK;
}

static void restart_release(void *data, xllm_result result, const xllm_usage *usage,
                            uint64_t estimate, const xllm_error *error)
{
    (void)result; (void)error;
    if (usage) {
        CHECK(!usage->uReported, "offline peer reports no usage");
        ((restart_fixture *)data)->estimated = estimate;
    } else CHECK(!estimate, "no final reply has no output estimate");
    ++((restart_fixture *)data)->released;
}

static void restart_failure(void *data, const xllm_error *error, bool exchanged,
                            xwork_model_failure *failure)
{
    restart_fixture *fixture = data;
    CHECK(error && fixture->ready + fixture->failures == fixture->released + (exchanged ? 1u : 0u),
          "failure policy runs inside lease lifetime");
    if (!exchanged) ++fixture->failures;
    failure->uMinimumDelayMs = fixture->delay;
    if (fixture->veto) failure->eMode = XWORK_MODEL_RETRY_DENY;
    if (fixture->renew) failure->eMode = XWORK_MODEL_RETRY_REACQUIRE;
    if (fixture->reconnect) failure->eMode = XWORK_MODEL_RETRY_RECONNECT;
    if (fixture->stream_limit) {
        failure->eMode = fixture->header_eof > 1 ? XWORK_MODEL_RETRY_HEADER_EOF : XWORK_MODEL_RETRY_STREAM;
        if (fixture->step_budget) failure->eMode = XWORK_MODEL_RETRY_STREAM_STEP;
        failure->uStreamRetryLimit = fixture->stream_limit;
    }
}

static bool restart_acquire(void *data, const xwork_model_attempt *attempt,
                            xwork_model_route *route, xllm_error *error)
{
    (void)error;
    CHECK(attempt->uAgentId != 0, "attempt scoped by agent");
    if (attempt->eKind == XWORK_MODEL_RETRY) ++((restart_fixture *)data)->retry;
    if (attempt->eKind == XWORK_MODEL_STREAM_RETRY) ++((restart_fixture *)data)->stream_retries;
    route->sModel = "stream-route";
    route->uOutputLimit = 128u;
    route->bHasTemperature = true;
    route->fTemperature = 0.5;
    route->bDisableParallel = true;
    route->IncludeTool = restart_include;
    route->Admit = restart_admit;
    route->pLease = data;
    route->OnFailure = restart_failure;
    route->Release = restart_release;
    restart_fixture *fixture = data;
    if (fixture->reconnect) {
        static const xllm_header same = {"Idempotency-Key", "original"};
        static const xllm_header other = {"Idempotency-Key", "other"};
        bool probe = attempt->eKind == XWORK_MODEL_RECONNECT;
        if (probe) ++fixture->probes;
        route->sReplayIdentity = probe && fixture->reconnect == 3 ? "changed" : "owner";
        route->pHeaders = probe && fixture->reconnect == 2 ? &other : &same;
        route->iHeaderCount = fixture->reconnect == 4 ? 0 : 1;
    }
    if (fixture->cooling) {
        --fixture->cooling;
        error->eCode = XLLM_ERROR_RATE_LIMIT;
        error->tDiagnostics.uRetryAfterMs = 40;
        return false;
    }
    if (fixture->unavailable) {
        --fixture->unavailable;
        error->eCode = XLLM_ERROR_AUTH;
        return false;
    }
    return true;
}

static bool restart_exchange(void *data, const xllm_exchange_request *request,
                             xllm_exchange_response *reply, xllm_error *error)
{
    restart_fixture *fixture = (restart_fixture *)data;
    (void)error;
    ++fixture->attempts;
    CHECK(strstr(request->sBody, "stream-route") && strstr(request->sBody, "\"temperature\":0.5") &&
          strstr(request->sBody, "\"max_tokens\":128") && !strstr(request->sBody, "\"name\":\"write\""),
          "wire reflects the leased model, sampling policy and filtered tools");
    CHECK(strstr(request->sBody, "Reply once") && !strstr(request->sBody, "discarded draft") &&
          request->uAttempt == 1u, "draft retry sends only committed input on a single transport attempt");
    if (fixture->header_eof && (fixture->attempts == 1 || fixture->always_interrupt)) {
        error->eCode = XLLM_ERROR_NETWORK;
        error->tCause.eDomain = XLLM_ERROR_DOMAIN_TRANSPORT;
        error->tCause.eStage = XLLM_ERROR_STAGE_HTTP;
        xllm_diagnostics *d = &error->tDiagnostics;
        d->uRequestBytes = request->iBodySize;
        d->uRequestSentMs = fixture->header_eof == 3 ? 0 : 1;
        d->uFirstByteMs = fixture->header_eof == 4 ? 2 : 0;
        d->bIdempotencyKeyPresent = fixture->header_eof == 5;
        if (fixture->header_eof == 6) error->iHttpStatus = 403;
        if (fixture->header_eof == 7) error->tCause.eDomain = XLLM_ERROR_DOMAIN_RESOURCE;
        strcpy(d->sTransportPhase, "headers");
        strcpy(d->sTransportError, "unexpected_eof");
        return false;
    }
    const char *body = fixture->attempts == 1 || fixture->always_interrupt ||
        (fixture->separated && fixture->stream_limit && fixture->attempts == 3)
        ? "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"discarded draft\","
          "\"tool_calls\":[{\"index\":0,\"id\":\"unfinished\",\"type\":\"function\","
          "\"function\":{\"name\":\"write\",\"arguments\":\"{\"}}]}}]}\n\n"
        : "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"replacement\"},"
          "\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    reply->uHttpStatus = 200;
    if (fixture->separated && !fixture->stream_limit && (fixture->attempts == 1 || fixture->attempts == 3)) {
        reply->uHttpStatus = 503;
        body = "{\"error\":{\"code\":\"server_error\"}}";
    } else if (fixture->separated && fixture->attempts == 2) {
        body = "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,"
               "\"id\":\"read_once\",\"type\":\"function\",\"function\":{\"name\":\"read\","
               "\"arguments\":\"{\\\"path\\\":\\\"README.md\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n";
    }
    if (fixture->refused) {
        reply->uHttpStatus = fixture->refused;
        if (!fixture->repeat_refusal) fixture->refused = 0;
        body = "{\"error\":{\"code\":\"invalid_token\",\"message\":\"denied\"}}";
    }
    reply->sBody = test_strdup(body);
    reply->iBodySize = strlen(body);
    return reply->sBody != NULL;
}

typedef struct finish_fixture {
    unsigned mode, attempts, prepares, finishes, retries, restarts, argumentRepairs;
    xwork_result outcome;
} finish_fixture;

static bool recovery_owner_retain(void *Data);
static void recovery_owner_release(void *Data);
static xwork_result finish_lifecycle(void *Data, xwork_agent_extension_context *Context, xwork_error *Error)
{
    finish_fixture *f = Data;
    if (Context->ePhase == XWORK_AGENT_EXTENSION_RUN_PREPARE) {
        ++f->prepares;
        Context->pRunData = f;
        if (f->mode == 5) {
            Error->eCode = XWORK_ERROR_CANCELLED;
            return XWORK_RESULT_CANCELLED;
        }
    } else if (Context->ePhase == XWORK_AGENT_EXTENSION_RUN_FINISHED) {
        CHECK(Context->pRunData == f && Context->pRunError, "finished receives its prepared run state");
        ++f->finishes;
        f->outcome = Context->eRunResult;
        Error->eCode = XWORK_ERROR_TOOL;
        return XWORK_RESULT_ERROR; /* observations cannot overwrite a settled result */
    }
    return XWORK_RESULT_OK;
}

static bool finish_exchange(void *data, const xllm_exchange_request *request,
                            xllm_exchange_response *reply, xllm_error *error)
{
    finish_fixture *f = data;
    const char *body;
    (void)error;
    ++f->attempts;
    if (f->mode >= 15) {
        CHECK(!strstr(request->sBody, "broken-fragment") &&
              (strstr(request->sBody, "invalid JSON arguments") != NULL) == (f->attempts == 2),
              "invalid batch never enters the repair input");
        body = f->attempts == 2 && f->mode == 15 ?
            "data: {\"choices\":[{\"delta\":{\"content\":\"complete\"},\"finish_reason\":\"stop\"}]}\n\n" :
            "data: {\"choices\":[{\"delta\":{\"tool_calls\":["
            "{\"index\":0,\"id\":\"ok\",\"function\":{\"name\":\"read\",\"arguments\":\"{}\"}},"
            "{\"index\":1,\"id\":\"bad\",\"function\":{\"name\":\"write\",\"arguments\":\"{broken-fragment\"}}]},"
            "\"finish_reason\":\"tool_calls\"}]}\n\n";
        reply->uHttpStatus = 200;
        reply->sBody = test_strdup(body);
        reply->iBodySize = strlen(body);
        return reply->sBody != NULL;
    }
    if (f->mode >= 11) {
        CHECK(!strstr(request->sBody, "invisible-draft") &&
              (strstr(request->sBody, "no visible answer") != NULL) == (f->attempts == 2),
              "empty corrections contain only the committed input and repair instruction");
        body = f->attempts == 2 && f->mode != 12 ?
            "data: {\"choices\":[{\"delta\":{\"content\":\"complete\"},\"finish_reason\":\"stop\"}]}\n\n" :
            f->mode == 13 ?
            "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"invisible-draft\"},\"finish_reason\":\"length\"}]}\n\n" :
            "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"invisible-draft\"},\"finish_reason\":\"stop\"}]}\n\n";
        reply->uHttpStatus = 200;
        reply->sBody = test_strdup(body);
        reply->iBodySize = strlen(body);
        return reply->sBody != NULL;
    }
    if (f->mode >= 6) {
        bool retry = f->attempts == 2;
        CHECK(!strstr(request->sBody, "loop-") &&
              (strstr(request->sBody, "repeated the same output continuously") != NULL) == retry,
              "repetition correction excludes partial reasoning and text");
        const char *end = "data: {\"choices\":[{\"delta\":{\"content\":\"complete\"},\"finish_reason\":\"stop\"}]}\n\n";
        if (retry && f->mode == 6) {
            reply->sBody = test_strdup(end);
        } else {
            char *text = malloc(32768);
            if (!text) return false;
            char *out = text;
            for (unsigned i=0; i<20; ++i) {
                const char *key = f->mode == 8 && i >= 10 ? "content" :
                                  f->mode == 7 ? "content" : "reasoning_content";
                if (i==10 && f->mode==10)
                    out += sprintf(out,"data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,"
                        "\"function\":{\"arguments\":\"{}\"}}]}}]}\n\n");
                out += sprintf(out, "data: {\"choices\":[{\"delta\":{\"%s\":\"", key);
                for (unsigned j=0; j<100; ++j) { memcpy(out,"loop-",5); out+=5; }
                if (f->mode == 9 && i == 8) out[-1]='!';
                out+=sprintf(out,"\"}}]}\n\n");
            }
            strcpy(out,end);
            reply->sBody = text;
        }
        reply->uHttpStatus = 200;
        reply->iBodySize = strlen(reply->sBody);
        return true;
    }
    CHECK(!strstr(request->sBody, "private_draft") &&
          (strstr(request->sBody, "output token limit") != NULL) == (f->attempts == 2),
          "correction is append-only and excludes the aborted batch");
    if (f->mode == 0)
        body = "data: {\"choices\":[{\"delta\":{\"content\":\"private_draft\"},\"finish_reason\":\"content_filter\"}]}\n\n";
    else if (f->mode == 1)
        body = "data: {\"choices\":[{\"delta\":{\"content\":\"public fragment\",\"reasoning_content\":\"private_draft\"},\"finish_reason\":\"length\"}]}\n\n";
    else if (f->mode == 2 && f->attempts == 2)
        body = "data: {\"choices\":[{\"delta\":{\"content\":\"complete\"},\"finish_reason\":\"stop\"}]}\n\n";
    else
        body = "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"private_draft\","
               "\"function\":{\"name\":\"read\",\"arguments\":\"{}\"}}]},\"finish_reason\":\"length\"}]}\n\n";
    reply->uHttpStatus = 200;
    reply->sBody = test_strdup(body);
    reply->iBodySize = strlen(body);
    return reply->sBody != NULL;
}

static void finish_failure(void *data, const xllm_error *error, bool exchanged, xwork_model_failure *failure)
{
    finish_fixture *f = data;
    if (exchanged && error->eCode == XLLM_ERROR_TOOL_ARGUMENTS)
        failure->eMode = f->mode == 17 ? XWORK_MODEL_RETRY_DENY : XWORK_MODEL_RETRY_ARGUMENTS;
}

static bool finish_acquire(void *data, const xwork_model_attempt *attempt,
                           xwork_model_route *route, xllm_error *error)
{
    (void)route; (void)error;
    if (attempt->eKind == XWORK_MODEL_CORRECTION) ++((finish_fixture *)data)->retries;
    if (attempt->eKind == XWORK_MODEL_ARGUMENT_CORRECTION) ++((finish_fixture *)data)->argumentRepairs;
    route->pLease = data;
    route->OnFailure = finish_failure;
    return true;
}

static bool finish_notice(void *data, const xwork_event *event)
{
    if (event->eKind == XWORK_EVENT_MODEL_START && event->sText &&
        !strcmp(event->sText, "stream_restart")) ++((finish_fixture *)data)->restarts;
    return true;
}

static void test_finish_policy(void)
{
    for (unsigned i=0; i<18; ++i) {
        xllm_session_config sc;
        xllm_client_config client;
        xwork_agent_config config;
        xwork_error error;
        xwork_run_result result = {0};
        finish_fixture f = {.mode = i};
        xllmSessionConfigInit(&sc);
        xworkAgentConfigInit(&config);
        config.pSession = xllmSessionCreate(&sc, NULL);
        config.sWorkspaceRoot = ".";
        config.uModelRetries = (i == 4 || i == 14 || i == 15) ? 0 : 3;
        config.pOwnerUserData = config.pExtensionUserData = &f;
        config.OnOwnerRetain = recovery_owner_retain;
        config.OnOwnerRelease = recovery_owner_release;
        config.OnExtension = finish_lifecycle;
        config.OnAcquireModel = finish_acquire;
        config.pModelUserData = &f;
        config.OnEvent = finish_notice;
        config.pEventUserData = &f;
        xllmClientConfigInit(&client);
        client.sBaseUrl = "http://127.0.0.1:1/v1";
        client.sModel = "finish";
        client.sApiKey = "offline";
        client.eProvider = XLLM_PROVIDER_OPENAI_COMPAT;
        client.OnExchange = finish_exchange;
        client.pExchangeData = &f;
        config.pClient = xllmClientCreate(&client, NULL);
        xwork_agent *agent = xworkAgentCreate(&config, &error);
        xwork_result r = xworkAgentRun(agent, "Run once", &result, &error);
        CHECK(f.retries == result.uModelRetries && f.restarts == f.retries + f.argumentRepairs,
              "correction admissions and stream replacements match the retry budget");
        CHECK(f.prepares == 1 && f.finishes == 1 && r == f.outcome && error.eCode != XWORK_ERROR_TOOL,
              "run lifecycle is paired and observation cannot replace the result");
        if (i >= 15) {
            CHECK(!result.uToolCalls && !result.uModelRetries && !result.uStreamRetries &&
                  f.argumentRepairs == (i == 17 ? 0u : 1u) && f.attempts == 1u + f.argumentRepairs &&
                  !xllmSessionPendingToolCallCount(config.pSession) &&
                  (i == 15 ? r == XWORK_RESULT_OK && result.sFinalText && !strcmp(result.sFinalText, "complete") :
                   r == XWORK_RESULT_ERROR && error.tModelError.eCode == XLLM_ERROR_TOOL_ARGUMENTS),
                  "agent corrects a rejected argument batch once with opt-in and no tool replay");
        } else if (i >= 11) {
            CHECK(!result.uToolCalls && result.uModelRetries == (i==14 ? 0u : 1u) &&
                  f.attempts == 1u+result.uModelRetries, "empty response correction is bounded");
            if (i==12 || i==14)
                CHECK(r == XWORK_RESULT_ERROR && !strcmp(error.tModelError.sProviderCode,"empty_response"),
                      "empty response cannot restart after budget or correction exhaustion");
            else
                CHECK(r == XWORK_RESULT_OK && result.sFinalText && !strcmp(result.sFinalText,"complete"),
                      "an empty or reasoning-only generation is corrected once");
        } else if (i >= 6) {
            CHECK(result.uToolCalls == 0 && f.attempts == (i < 8 ? 2u : 1u) &&
                  result.uModelRetries == (i < 8 ? 1u : 0u),
                  "repetition detector resets at channel, near-match and tool boundaries");
            if (i == 7)
                CHECK(r == XWORK_RESULT_ERROR && !strcmp(error.tModelError.sProviderCode,"repeated_output"),
                      "a second looping response cannot trigger another repair");
            else if (i != 10)
                CHECK(r == XWORK_RESULT_OK && result.sFinalText && strstr(result.sFinalText,"complete"),
                      "bounded draft recovery and valid split streams complete");
        } else if (i == 5)
            CHECK(!f.attempts && r == XWORK_RESULT_CANCELLED && !xllmSessionEntryCount(config.pSession),
                  "prepare veto runs no model and appends no message");
        else CHECK(r == (i == 2 ? XWORK_RESULT_OK : XWORK_RESULT_ERROR) &&
              f.attempts == (i == 2 || i == 3 ? 2u : 1u) &&
              result.uToolCalls == 0 && !xllmSessionPendingToolCallCount(config.pSession) &&
              (i == 2 || xllmSessionGetState(config.pSession) == XLLM_SESSION_STATE_USER_APPENDED),
              "filtered prose, partial prose and capped calls never execute or commit a draft");
        if (i < 2) {
            xllm_session_entry_view last = {.iSize = sizeof(last)};
            size_t entries = xllmSessionEntryCount(config.pSession);
            CHECK(entries == (i ? 2u : 1u) && xllmSessionEntryAt(config.pSession, entries-1u, &last) &&
                  last.pMessage->eRole == XLLM_ROLE_USER && last.pMessage->sContent &&
                  !strstr(last.pMessage->sContent, "private_draft") &&
                  (!i || ((last.uFlags & XLLM_SESSION_ENTRY_SYNTHETIC) &&
                          strstr(last.pMessage->sContent, "public fragment"))),
                  "only public interrupted prose is retained for explicit resume");
            CHECK(!strcmp(error.tModelError.sProviderCode, i ? "partial_length" : "content_filter") &&
                  error.tModelError.iHttpStatus == 200, "semantic failure retains transport facts");
        }
        xworkRunResultUnit(&result);
        xworkAgentDestroy(agent);
        xllmClientDestroy(config.pClient);
        xllmSessionDestroy(config.pSession);
    }
}

static bool progress_exchange(void *data, const xllm_exchange_request *request,
                              xllm_exchange_response *reply, xllm_error *error)
{
    unsigned n = ++*(unsigned *)data;
    char body[1024];
    (void)error;
    const char *hint = strstr(request->sBody, "Repeated tool results without progress");
    CHECK((hint != NULL) == (n >= 5u) && (!hint || !strstr(hint+1, "Repeated tool results without progress")),
          "one append-only progress hint at half the configured limit");
    if (n < 9)
        snprintf(body, sizeof(body),
            "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call%u\","
            "\"function\":{\"name\":\"read\",\"arguments\":\"{\\\"path\\\":\\\"%c.txt\\\","
            "\\\"max_bytes\\\":%u}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n",
            n, n<7 && n%2 ? 'a' : 'b', 512u+n);
    else
        strcpy(body, "data: {\"choices\":[{\"delta\":{\"content\":\"done\"},\"finish_reason\":\"stop\"}]}\n\n");
    reply->uHttpStatus = 200;
    reply->sBody = test_strdup(body);
    reply->iBodySize = strlen(body);
    return reply->sBody != NULL;
}

static void test_progress_guard(void)
{
    xllm_session_config session;
    xllm_client_config client;
    xwork_agent_config config;
    xwork_error error;
    xwork_run_result result = {0};
    xwork_resume_options resume;
    unsigned calls = 0;
    CHECK(xrtDirCreateAll("tests/tmp_xwork_progress") &&
          xrtFileWriteAtomic("tests/tmp_xwork_progress/a.txt", (xbytesview){(const uint8*)"one",3}) &&
          xrtFileWriteAtomic("tests/tmp_xwork_progress/b.txt", (xbytesview){(const uint8*)"two",3}),
          "isolated observation sources created");
    xllmSessionConfigInit(&session);
    xworkAgentConfigInit(&config);
    config.pSession = xllmSessionCreate(&session, NULL);
    config.sWorkspaceRoot = "tests/tmp_xwork_progress";
    config.uRepeatedToolBatchLimit = 4;
    config.uMaxAgentTurns = 10;
    xllmClientConfigInit(&client);
    client.sBaseUrl = "http://127.0.0.1:1/v1";
    client.sModel = "progress";
    client.sApiKey = "offline";
    client.eProvider = XLLM_PROVIDER_OPENAI_COMPAT;
    client.OnExchange = progress_exchange;
    client.pExchangeData = &calls;
    config.pClient = xllmClientCreate(&client, NULL);
    xwork_agent *agent = xworkAgentCreate(&config, &error);
    CHECK(agent && xworkAgentRun(agent, "Inspect both files", &result, &error) == XWORK_RESULT_LIMIT &&
        calls == 6u && result.uToolCalls == 6u && error.eCode == XWORK_ERROR_LOOP_GUARD &&
        strlen(result.sStoppedBatch) == 64u && !xllmSessionPendingToolCallCount(config.pSession),
        "rotating unchanged results stop after four repeats; byte allowances do not count");
    xworkResumeOptionsInit(&resume);
    memcpy(resume.sStoppedBatch, result.sStoppedBatch, sizeof(resume.sStoppedBatch));
    xworkRunResultUnit(&result);
    CHECK(agent && xworkAgentResumeWithOptions(agent, &resume, &result, &error) == XWORK_RESULT_LIMIT &&
        calls == 7u && result.uToolCalls == 1u && !strcmp(result.sStoppedBatch, resume.sStoppedBatch),
        "resuming an unchanged stalled batch cannot buy another full loop");
    xworkRunResultUnit(&result);
    CHECK(xrtFileWriteAtomic("tests/tmp_xwork_progress/b.txt", (xbytesview){(const uint8*)"new",3}) &&
        agent && xworkAgentResumeWithOptions(agent, &resume, &result, &error) == XWORK_RESULT_OK &&
        calls == 9u && !result.sStoppedBatch[0], "changed observation permits progress on resume");
    xworkRunResultUnit(&result);
    xworkAgentDestroy(agent);
    xllmClientDestroy(config.pClient);
    xllmSessionDestroy(config.pSession);
    (void)xrtDirRemoveAll("tests/tmp_xwork_progress");
}

static void test_stream_restart(void)
{
    xllm_session_config sc;
    xllm_error model_error;
    xwork_agent_config config;
    xwork_error error;
    xwork_run_result result = {0};
    test_events events = {0};
    xllmSessionConfigInit(&sc);
    xllm_session* session = xllmSessionCreate(&sc, &model_error);
    xworkAgentConfigInit(&config);
    config.pSession = session;
    config.sWorkspaceRoot = ".";
    restart_fixture fixture = {0};
    xllm_client_config client;
    xllmClientConfigInit(&client);
    client.sBaseUrl = "http://127.0.0.1:1/v1";
    client.sModel = "stream";
    client.sApiKey = "offline";
    client.eProvider = XLLM_PROVIDER_OPENAI_COMPAT;
    client.OnExchange = restart_exchange;
    client.pExchangeData = &fixture;
    config.pClient = xllmClientCreate(&client, &model_error);
    config.uModelRetries = 1;
    config.OnAcquireModel = restart_acquire;
    config.pModelUserData = &fixture;
    config.OnEvent = on_event;
    config.pEventUserData = &events;
    xwork_agent* agent = xworkAgentCreate(&config, &error);
    CHECK(session && agent, "stream recovery agent created");
    if (agent) {
        CHECK(xworkAgentRun(agent, "Reply once", &result, &error) == XWORK_RESULT_OK &&
            result.uModelCalls == 2 && result.uAgentTurns == 1 && result.uModelRetries == 1 &&
            fixture.estimated == xllmEstimateTextTokens("replacement") &&
            result.uToolCalls == 0 && fixture.attempts == 2 && result.sFinalText &&
            !strcmp(result.sFinalText, "replacement") && !xllmSessionPendingToolCallCount(session) &&
            events.uModelStarts == 2 && events.uModelDone == 1 &&
            events.uWaits == 1 && events.uResumes == 1 &&
            events.uTextDeltas == 2 && events.uErrors == 0,
            "restarted draft stays in one model turn without tool replay or error");
        xworkRunResultUnit(&result);
        fixture.always_interrupt = true;
        CHECK(xworkAgentRun(agent, "Reply once", &result, &error) == XWORK_RESULT_ERROR &&
              fixture.attempts == 4 && !xllmSessionPendingToolCallCount(session) &&
              xllmSessionGetState(session) == XLLM_SESSION_STATE_USER_APPENDED,
              "a second interrupted attempt stops without executing partial tools");
        xworkRunResultUnit(&result);
        fixture.reject = true;
        CHECK(xworkAgentResume(agent, &result, &error) == XWORK_RESULT_LIMIT &&
              error.eCode == XWORK_ERROR_LIMIT && error.tModelError.eCode == XLLM_ERROR_LIMIT &&
              fixture.attempts == 4 && fixture.ready == 5 && fixture.released == 5 &&
              fixture.retry == 2 && result.uModelCalls == 0,
              "rejected admission releases exactly once and never contacts the model");
        xworkRunResultUnit(&result);
        fixture.reject = false;
        fixture.veto = true;
        CHECK(xworkAgentResume(agent, &result, &error) == XWORK_RESULT_ERROR &&
              fixture.attempts == 5 && fixture.ready == 6 && fixture.released == 6 &&
              fixture.retry == 2 && result.uModelCalls == 1 && result.uModelRetries == 0,
              "host veto suppresses draft retries without another admission");
        xworkRunResultUnit(&result);
        fixture.veto = false;
        fixture.renew = true;
        CHECK(xworkAgentResume(agent, &result, &error) == XWORK_RESULT_ERROR &&
              result.uModelCalls == 1 && result.uModelRetries == 0,
              "credential refresh cannot replay a partially delivered draft");
        xworkRunResultUnit(&result);
        fixture.always_interrupt = false;
        fixture.unavailable = 2;
        CHECK(xworkAgentResume(agent, &result, &error) == XWORK_RESULT_ERROR &&
              fixture.failures == 2 && fixture.released == 9 &&
              !result.uModelCalls && result.uModelRetries == 1,
              "failed route acquisitions consume the shared budget but no paid calls");
        xworkRunResultUnit(&result);
        fixture.unavailable = 1;
        fixture.refused = 401;
        CHECK(xworkAgentResume(agent, &result, &error) == XWORK_RESULT_ERROR &&
              result.uModelCalls == 1 && result.uModelRetries == 1 && fixture.failures == 3,
              "credential acquisition and provider rejections share one budget");
        xworkRunResultUnit(&result);
        fixture.refused = 429;
        CHECK(xworkAgentResume(agent, &result, &error) == XWORK_RESULT_ERROR &&
              result.uModelCalls == 1 && result.uModelRetries == 0,
              "lease renewal cannot override quota refusals");
        xworkRunResultUnit(&result);
        fixture.refused = 401;
        CHECK(xworkAgentResume(agent, &result, &error) == XWORK_RESULT_OK &&
              result.uModelCalls == 2 && result.uModelRetries == 1 &&
              fixture.ready + fixture.failures == fixture.released,
              "explicit authentication refusal can reacquire a fresh lease once");
    }
    xworkRunResultUnit(&result);
    xworkAgentDestroy(agent);
    xllmSessionDestroy(session);
    config.uModelRetries = 0;
    for (unsigned step = 0; step < 2; ++step) {
        restart_fixture saved = fixture;
        memset(&fixture, 0, sizeof(fixture));
        fixture.separated = true;
        fixture.step_budget = step != 0;
        fixture.stream_limit = 1;
        config.pSession = xllmSessionCreate(&sc, &model_error);
        agent = xworkAgentCreate(&config, &error);
        CHECK(agent && xworkAgentRun(agent, "Reply once", &result, &error) ==
              (step ? XWORK_RESULT_OK : XWORK_RESULT_ERROR) &&
              !result.uModelRetries && result.uToolCalls == 1 &&
              result.uStreamRetries == 1u+step && fixture.stream_retries == 1u+step &&
              fixture.attempts == 3u+step && fixture.released == fixture.attempts,
              "only step-scoped recovery replenishes after a committed tool round");
        xworkRunResultUnit(&result);
        xworkAgentDestroy(agent);
        xllmSessionDestroy(config.pSession);
        fixture = saved;
    }
    for (unsigned mode = 0; mode < 3; ++mode) {
        restart_fixture saved = fixture;
        memset(&fixture, 0, sizeof(fixture));
        fixture.stream_limit = 1;
        fixture.always_interrupt = mode == 1;
        if (mode == 2) fixture.refused = 503;
        config.pSession = xllmSessionCreate(&sc, &model_error);
        agent = xworkAgentCreate(&config, &error);
        CHECK(agent && xworkAgentRun(agent, "Reply once", &result, &error) ==
              (!mode ? XWORK_RESULT_OK : XWORK_RESULT_ERROR) &&
              !result.uModelRetries && !result.uToolCalls &&
              result.uStreamRetries == (mode == 2 ? 0u : 1u) &&
              fixture.stream_retries == result.uStreamRetries &&
              fixture.attempts == 1 + result.uStreamRetries,
              "only interrupted drafts can spend the independent stream budget");
        xworkRunResultUnit(&result);
        xworkAgentDestroy(agent);
        xllmSessionDestroy(config.pSession);
        fixture = saved;
    }
    for (unsigned mode = 1; mode <= 8; ++mode) {
        restart_fixture saved = fixture;
        memset(&fixture, 0, sizeof(fixture));
        fixture.stream_limit = 1;
        fixture.header_eof = mode;
        fixture.always_interrupt = mode == 8;
        config.pSession = xllmSessionCreate(&sc, &model_error);
        agent = xworkAgentCreate(&config, &error);
        unsigned replacements = mode == 2 || mode == 8;
        CHECK(agent && xworkAgentRun(agent, "Reply once", &result, &error) ==
              (mode == 2 ? XWORK_RESULT_OK : XWORK_RESULT_ERROR) &&
              !result.uModelRetries && !result.uToolCalls &&
              result.uStreamRetries == replacements && fixture.stream_retries == replacements &&
              fixture.attempts == 1 + replacements && fixture.released == fixture.attempts,
              "only opt-in header EOF after a complete unkeyed upload permits bounded replacement");
        xworkRunResultUnit(&result);
        xworkAgentDestroy(agent);
        xllmSessionDestroy(config.pSession);
        fixture = saved;
    }
    for (unsigned mode = 1; mode <= 5; ++mode) {
        restart_fixture saved = fixture;
        memset(&fixture, 0, sizeof(fixture));
        fixture.reconnect = mode;
        if (mode != 5) fixture.refused = 503;
        config.pSession = xllmSessionCreate(&sc, &model_error);
        agent = xworkAgentCreate(&config, &error);
        CHECK(agent && xworkAgentRun(agent, "Reply once", &result, &error) ==
              (mode == 1 ? XWORK_RESULT_OK : XWORK_RESULT_ERROR) &&
              result.uModelCalls == (mode == 1 ? 2u : 1u) && result.uModelRetries == 0 &&
              fixture.probes == (mode <= 3 ? 1u : 0u) && fixture.ready == result.uModelCalls,
              "only the original keyed operation and principal can reconnect before delivery");
        xworkRunResultUnit(&result);
        xworkAgentDestroy(agent);
        xllmSessionDestroy(config.pSession);
        fixture = saved;
    }
    config.pSession = xllmSessionCreate(&sc, &model_error);
    config.uModelRetries = 8;
    fixture.refused = 403;
    fixture.repeat_refusal = true;
    agent = xworkAgentCreate(&config, &error);
    CHECK(agent && xworkAgentRun(agent, "Reply once", &result, &error) == XWORK_RESULT_ERROR &&
          result.uModelCalls == 2 && result.uModelRetries == 1,
          "a replacement credential that is also denied never burns the remaining retries");
    xworkRunResultUnit(&result);
    xworkAgentDestroy(agent);
    xllmSessionDestroy(config.pSession);
    config.pSession = xllmSessionCreate(&sc, &model_error);
    memset(&fixture, 0, sizeof(fixture));
    fixture.storage = 2;
    config.OnExtension = restart_storage;
    config.pExtensionUserData = &fixture;
    config.OnOwnerRetain = recovery_owner_retain;
    config.OnOwnerRelease = recovery_owner_release;
    config.uModelRetries = 1;
    agent = xworkAgentCreate(&config, &error);
    CHECK(agent && xworkAgentRun(agent, "Reply once", &result, &error) == XWORK_RESULT_OK &&
          fixture.waits == 2 && fixture.ready == 4 && fixture.released == 4 &&
          fixture.retry == 1 && result.uModelCalls == 2 && result.uModelRetries == 1,
          "storage re-admission does not borrow from the transport retry budget");
    xworkRunResultUnit(&result);
    fixture.cooling = 1;
    fixture.delay = 140;
    uint64_t begin = xllmClockUs();
    CHECK(xworkAgentRun(agent, "Reply once", &result, &error) == XWORK_RESULT_OK &&
          result.uModelCalls == 1 && result.uModelRetries == 1 && xllmClockUs()-begin >= 140000 &&
          fixture.retry == 2 && fixture.attempts == 3,
          "pre-dispatch cooldown honors the host minimum and counts only one exchange");
    xworkRunResultUnit(&result);
    fixture.cooling = 1;
    fixture.delay = 70000;
    CHECK(xworkAgentRun(agent, "Reply once", &result, &error) == XWORK_RESULT_ERROR &&
          !result.uModelCalls && !result.uModelRetries && fixture.attempts == 3,
          "oversized host cooldown prevents immediate replay");
    xworkRunResultUnit(&result);
    xworkAgentDestroy(agent);
    xllmSessionDestroy(config.pSession);
    config.pSession = xllmSessionCreate(&sc, &model_error);
    memset(&fixture, 0, sizeof(fixture));
    fixture.separated = true;
    agent = xworkAgentCreate(&config, &error);
    CHECK(agent && xworkAgentRun(agent, "Reply once", &result, &error) == XWORK_RESULT_OK &&
          result.uModelCalls == 4 && result.uModelRetries == 2 && result.uToolCalls == 1 &&
          fixture.attempts == 4 && fixture.released == 4,
          "separate 503 failures recover around one committed tool without repeating it");
    xworkRunResultUnit(&result);
    xworkAgentDestroy(agent);
    xllmClientDestroy(config.pClient);
    xllmSessionDestroy(config.pSession);
}

static void test_agent_context_deadline(void)
{
    static const char sWorkspace[] = "tests/tmp_xwork_deadline";
    xllm_session_config tSessionConfig;
    xllm_session* pSession = NULL;
    xllm_error tLlmError;
    xwork_agent_config tAgentConfig;
    xwork_agent* pAgent = NULL;
    xwork_error tError;
    xwork_run_result tResult;
    mock_model tMock;
    uint64_t uTurnBefore = 0u;
    memset(&tMock, 0, sizeof(tMock));
    memset(&tResult, 0, sizeof(tResult));
    (void)xrtDirRemoveAll(sWorkspace);
    CHECK(xrtDirCreateAll((str)sWorkspace), "deadline test workspace created");
    xllmSessionConfigInit(&tSessionConfig);
    pSession = xllmSessionCreate(&tSessionConfig, &tLlmError);
    xworkAgentConfigInit(&tAgentConfig);
    tAgentConfig.pSession = pSession;
    tAgentConfig.uDeadline = xllmClockUs();
    tAgentConfig.sWorkspaceRoot = sWorkspace;
    tAgentConfig.OnAcquireModel = acquire_mock_complete;
    tAgentConfig.pModelUserData = &tMock;
    pAgent = xworkAgentCreate(&tAgentConfig, &tError);
    CHECK(pSession && pAgent, "deadline-scoped agent creates");
    if ( pSession ) uTurnBefore = xllmSessionCurrentTurn(pSession);
    if ( pAgent ) {
        CHECK(xworkAgentRun(pAgent, "This prompt must not be appended.", &tResult, &tError) == XWORK_RESULT_TIMEOUT &&
            tError.eCode == XWORK_ERROR_TIMEOUT && tMock.uAgentCalls == 0u &&
            tMock.uCompactionCalls == 0u && xllmSessionCurrentTurn(pSession) == uTurnBefore,
            "expired operation deadline stops before session mutation or model call");
    }
    xworkRunResultUnit(&tResult);
    xworkAgentDestroy(pAgent);
    xllmSessionDestroy(pSession);
    (void)xrtDirRemoveAll(sWorkspace);
}

/* ------------------------------------------------------------------ */
/* Unified task system: argv exec, wait(any|all), notify delivery,     */
/* and the model-clock watchdog.                                        */
/* ------------------------------------------------------------------ */

static void test_task_system(void)
{
    static const char sWorkspace[] = "tests/tmp_xwork_tasks";
    xllm_session_config tSessionConfig;
    xllm_session* pSession = NULL;
    xwork_agent_config tAgentConfig;
    xwork_agent* pAgent = NULL;
    xwork_error tError;
    const xwork_tool_entry* pExecTool;
    const xwork_tool_entry* pSpawnTool;
    const xwork_tool_entry* pWaitTool;
    const xwork_tool_entry* pStopTool;
    xwork_tool_context tCtx;
    xwork_tool_output tOut;
    xwork_task_notice tNotices[4];
    xwork_watchdog_digest tDigest;
    uint64_t uFast = 0u;
    uint64_t uSlow = 0u;
    char sWaitArgs[256];

    (void)xrtDirRemoveAll(sWorkspace);
    CHECK(xrtDirCreateAll((str)sWorkspace), "task system workspace created");
    xllmSessionConfigInit(&tSessionConfig);
    pSession = xllmSessionCreate(&tSessionConfig, NULL);
    xworkAgentConfigInit(&tAgentConfig);
    tAgentConfig.pSession = pSession;
    tAgentConfig.sWorkspaceRoot = sWorkspace;
    pAgent = xworkAgentCreate(&tAgentConfig, &tError);
    CHECK(pSession && pAgent, "task fixture agent creates");
    pExecTool = pAgent ? xwork__find_tool(pAgent, "exec") : NULL;
    pSpawnTool = pAgent ? xwork__find_tool(pAgent, "spawn") : NULL;
    pWaitTool = pAgent ? xwork__find_tool(pAgent, "wait") : NULL;
    pStopTool = pAgent ? xwork__find_tool(pAgent, "stop") : NULL;
    memset(&tCtx, 0, sizeof(tCtx));
    tCtx.pAgent = pAgent;
    tCtx.sWorkspaceRoot = sWorkspace;

    /* argv exec round trip. */
    xworkToolOutputInit(&tOut);
#if defined(_WIN32)
    CHECK(pExecTool && test_entry_execute(pExecTool, pExecTool->pUserData, &tCtx,
        "{\"argv\":[\"cmd\",\"/c\",\"echo\",\"task-ok\"]}", &tOut, &tError) == XWORK_RESULT_OK &&
        tOut.bSuccess && tOut.sContent && strstr(tOut.sContent, "task-ok"),
        "exec runs argv directly and captures stdout");
#else
    CHECK(pExecTool && test_entry_execute(pExecTool, pExecTool->pUserData, &tCtx,
        "{\"argv\":[\"echo\",\"task-ok\"]}", &tOut, &tError) == XWORK_RESULT_OK &&
        tOut.bSuccess && tOut.sContent && strstr(tOut.sContent, "task-ok"),
        "exec runs argv directly and captures stdout");
#endif
    xworkToolOutputUnit(&tOut);

    /* Two background tasks: fast with notify, slow with a remind clock. */
    xworkToolOutputInit(&tOut);
#if defined(_WIN32)
    CHECK(pSpawnTool && test_entry_execute(pSpawnTool, pSpawnTool->pUserData, &tCtx,
        "{\"argv\":[\"ping\",\"-n\",\"1\",\"127.0.0.1\"],\"notify\":\"fast probe finished; collect its tail\"}",
        &tOut, &tError) == XWORK_RESULT_OK && tOut.bSuccess &&
        tOut.sContent && test_task_id(tOut.sContent, &uFast) == 1,
        "spawn starts the fast task with a notify message");
#else
    CHECK(pSpawnTool && test_entry_execute(pSpawnTool, pSpawnTool->pUserData, &tCtx,
        "{\"argv\":[\"true\"],\"notify\":\"fast probe finished; collect its tail\"}",
        &tOut, &tError) == XWORK_RESULT_OK && tOut.bSuccess &&
        tOut.sContent && test_task_id(tOut.sContent, &uFast) == 1,
        "spawn starts the fast task with a notify message");
#endif
    xworkToolOutputUnit(&tOut);
    xworkToolOutputInit(&tOut);
#if defined(_WIN32)
    CHECK(pSpawnTool && test_entry_execute(pSpawnTool, pSpawnTool->pUserData, &tCtx,
        "{\"argv\":[\"ping\",\"-n\",\"30\",\"127.0.0.1\"],\"remind_after_ms\":100}",
        &tOut, &tError) == XWORK_RESULT_OK && tOut.bSuccess &&
        tOut.sContent && test_task_id(tOut.sContent, &uSlow) == 1,
        "spawn starts the slow task with a model-set reminder");
#else
    CHECK(pSpawnTool && test_entry_execute(pSpawnTool, pSpawnTool->pUserData, &tCtx,
        "{\"argv\":[\"sleep\",\"30\"],\"remind_after_ms\":100}",
        &tOut, &tError) == XWORK_RESULT_OK && tOut.bSuccess &&
        tOut.sContent && test_task_id(tOut.sContent, &uSlow) == 1,
        "spawn starts the slow task with a model-set reminder");
#endif
    xworkToolOutputUnit(&tOut);

    /* wait(any) returns with the fast task exited and the slow one running. */
    if ( uFast && uSlow && pWaitTool ) {
        xworkToolOutputInit(&tOut);
        (void)snprintf(sWaitArgs, sizeof(sWaitArgs),
            "{\"task_ids\":[%" PRIu64 ",%" PRIu64 "],\"mode\":\"any\",\"timeout_ms\":15000}", uFast, uSlow);
        CHECK(test_entry_execute(pWaitTool, pWaitTool->pUserData, &tCtx, sWaitArgs, &tOut, &tError)
            == XWORK_RESULT_OK && tOut.bSuccess && tOut.sContent &&
            strstr(tOut.sContent, "\"state\":\"succeeded\"") && strstr(tOut.sContent, "\"state\":\"running\""),
            "wait(any) reports the finished task beside the running one");
        xworkToolOutputUnit(&tOut);
    }

    /* The completion notice carries the model's notify message exactly once. */
    if ( pAgent ) {
        size_t iTaken = xworkAgentTakeTaskNotices(pAgent, tNotices, 4u);
        CHECK(iTaken == 1u && tNotices[0].uTaskId == uFast &&
            tNotices[0].eKind == XWORK_TASK_PROCESS && tNotices[0].bExitedCleanly &&
            tNotices[0].sNotify && strcmp(tNotices[0].sNotify,
                "fast probe finished; collect its tail") == 0,
            "task notice delivers the model's notify message");
        CHECK(xworkAgentTakeTaskNotices(pAgent, tNotices, 4u) == 0u,
            "consumed notices are not redelivered");
    }

    /* The model-clock watchdog fires on the stalled reminder. */
    if ( pAgent ) {
        xrtSleep(200u);
        CHECK(xworkTaskWatchdog(pAgent, &tDigest) &&
            tDigest.bShouldWake && tDigest.iStalledTasks == 1u &&
            tDigest.iRunningTasks >= 1u,
            "watchdog wakes on the model-set remind deadline");
    }

    /* Stop and release both tasks. */
    if ( uFast && pStopTool ) {
        xworkToolOutputInit(&tOut);
        (void)snprintf(sWaitArgs, sizeof(sWaitArgs),
            "{\"task_id\":%" PRIu64 ",\"release\":true}", uFast);
        CHECK(test_entry_execute(pStopTool, pStopTool->pUserData, &tCtx, sWaitArgs, &tOut, &tError)
            == XWORK_RESULT_OK, "fast task released after its notice");
        xworkToolOutputUnit(&tOut);
    }
    if ( uSlow && pStopTool ) {
        xworkToolOutputInit(&tOut);
        (void)snprintf(sWaitArgs, sizeof(sWaitArgs),
            "{\"task_id\":%" PRIu64 ",\"mode\":\"kill_tree\",\"release\":true}", uSlow);
        CHECK(test_entry_execute(pStopTool, pStopTool->pUserData, &tCtx, sWaitArgs, &tOut, &tError)
            == XWORK_RESULT_OK && tOut.bSuccess,
            "stop releases the stalled task");
        xworkToolOutputUnit(&tOut);
    }
    CHECK(pAgent && pAgent->pRuntime->iTaskCount == 0u, "task table drains after release");

    /* wait(all) on two quick tasks. */
    if ( pSpawnTool && pWaitTool ) {
        uint64_t uA = 0u;
        uint64_t uB = 0u;
        xworkToolOutputInit(&tOut);
#if defined(_WIN32)
        CHECK(test_entry_execute(pSpawnTool, pSpawnTool->pUserData, &tCtx,
            "{\"argv\":[\"ping\",\"-n\",\"1\",\"127.0.0.1\"]}", &tOut, &tError) == XWORK_RESULT_OK &&
            tOut.bSuccess && tOut.sContent && test_task_id(tOut.sContent, &uA) == 1,
            "wait-all fixture task A starts");
#else
        CHECK(test_entry_execute(pSpawnTool, pSpawnTool->pUserData, &tCtx,
            "{\"argv\":[\"true\"]}", &tOut, &tError) == XWORK_RESULT_OK &&
            tOut.bSuccess && tOut.sContent && test_task_id(tOut.sContent, &uA) == 1,
            "wait-all fixture task A starts");
#endif
        xworkToolOutputUnit(&tOut);
        xworkToolOutputInit(&tOut);
#if defined(_WIN32)
        CHECK(test_entry_execute(pSpawnTool, pSpawnTool->pUserData, &tCtx,
            "{\"argv\":[\"ping\",\"-n\",\"2\",\"127.0.0.1\"]}", &tOut, &tError) == XWORK_RESULT_OK &&
            tOut.bSuccess && tOut.sContent && test_task_id(tOut.sContent, &uB) == 1,
            "wait-all fixture task B starts");
#else
        CHECK(test_entry_execute(pSpawnTool, pSpawnTool->pUserData, &tCtx,
            "{\"argv\":[\"sleep\",\"1\"]}", &tOut, &tError) == XWORK_RESULT_OK &&
            tOut.bSuccess && tOut.sContent && test_task_id(tOut.sContent, &uB) == 1,
            "wait-all fixture task B starts");
#endif
        xworkToolOutputUnit(&tOut);
        if ( uA && uB ) {
            xworkToolOutputInit(&tOut);
            (void)snprintf(sWaitArgs, sizeof(sWaitArgs),
                "{\"task_ids\":[%" PRIu64 ",%" PRIu64 "],\"mode\":\"all\",\"timeout_ms\":15000}", uA, uB);
            CHECK(test_entry_execute(pWaitTool, pWaitTool->pUserData, &tCtx, sWaitArgs, &tOut, &tError)
                == XWORK_RESULT_OK && tOut.bSuccess && tOut.sContent &&
                strstr(tOut.sContent, "\"state\":\"succeeded\""),
                "wait(all) returns with both tasks exited");
            xworkToolOutputUnit(&tOut);
            (void)snprintf(sWaitArgs, sizeof(sWaitArgs),
                "{\"task_id\":%" PRIu64 ",\"release\":true}", uA);
            if ( pStopTool ) (void)test_entry_execute(pStopTool, pStopTool->pUserData, &tCtx, sWaitArgs, &tOut, &tError);
            (void)snprintf(sWaitArgs, sizeof(sWaitArgs),
                "{\"task_id\":%" PRIu64 ",\"release\":true}", uB);
            if ( pStopTool ) (void)test_entry_execute(pStopTool, pStopTool->pUserData, &tCtx, sWaitArgs, &tOut, &tError);
            xworkToolOutputUnit(&tOut);
        }
    }

    xworkAgentDestroy(pAgent);
    xllmSessionDestroy(pSession);
    (void)xrtDirRemoveAll(sWorkspace);
}

/* ------------------------------------------------------------------ */
/* Edit/EOL/write batch: batch atomic edits, candidate lines, model-LF */
/* discipline, auto parent creation.                                   */
/* ------------------------------------------------------------------ */

static void test_output_preview_limits(void)
{
    xwork_process_output_options options;
    xwork_error error;
    xworkProcessOutputOptionsInit(&options);
    options.InlineBytes = 8;
    options.DisableAutoSave = true;
    xwork_process_output *output = xworkProcessOutputCreate(&options, &error);
    CHECK(output && xworkProcessOutputWrite(output, true, "warning!", 8) &&
          xworkProcessOutputWrite(output, false, "0123456789", 10),
          "separate capture exceeds the shared preview budget");
    if (!output) return;
    xworkProcessOutputFinish(output);
    xvalue *preview = xworkProcessOutputPreview(output, false);
    xvalue *out = preview ? xrtValueObjectGet(preview, XRT_STR_LITERAL("stdout")) : NULL;
    xvalue *err = preview ? xrtValueObjectGet(preview, XRT_STR_LITERAL("stderr")) : NULL;
    uint64 n = 0;
    CHECK(out && err && xrtValueGetUInt(xrtValueObjectGet(out, XRT_STR_LITERAL("bytes")), &n) &&
          n == 10 && xrtValueGetUInt(xrtValueObjectGet(err, XRT_STR_LITERAL("bytes")), &n) && n == 8,
          "limited preview retains both independent byte counts");
    CHECK(out && err && xwork__json_text(out, "text") && xwork__json_text(err, "text") &&
          !strcmp(xwork__json_text(out, "text"), "012345") &&
          !strcmp(xwork__json_text(err, "text"), "wa"), "stdout has priority on successful commands");
    xrtValueRelease(preview);
    xworkProcessOutputDestroy(output);
}

static void test_edit_eol_write(void)
{
    static const char sWorkspace[] = "tests/tmp_xwork_edit";
    xllm_session_config tSessionConfig;
    xllm_session* pSession = NULL;
    xwork_agent_config tAgentConfig;
    xwork_agent* pAgent = NULL;
    xwork_error tError;
    const xwork_tool_entry* pEditTool;
    const xwork_tool_entry* pWriteTool;
    const xwork_tool_entry* pReadTool;
    xwork_tool_context tCtx;
    xwork_tool_output tOut;
    size_t iSize = 0u;
    char* sFile = NULL;

    (void)xrtDirRemoveAll(sWorkspace);
    CHECK(xrtDirCreateAll((str)sWorkspace), "edit workspace created");
    xllmSessionConfigInit(&tSessionConfig);
    pSession = xllmSessionCreate(&tSessionConfig, NULL);
    xworkAgentConfigInit(&tAgentConfig);
    tAgentConfig.pSession = pSession;
    tAgentConfig.sWorkspaceRoot = sWorkspace;
    pAgent = xworkAgentCreate(&tAgentConfig, &tError);
    CHECK(pSession && pAgent, "edit fixture agent creates");
    pEditTool = pAgent ? xwork__find_tool(pAgent, "edit") : NULL;
    pWriteTool = pAgent ? xwork__find_tool(pAgent, "write") : NULL;
    pReadTool = pAgent ? xwork__find_tool(pAgent, "read") : NULL;
    memset(&tCtx, 0, sizeof(tCtx));
    tCtx.pAgent = pAgent;
    tCtx.sWorkspaceRoot = sWorkspace;

    /* Write with CRLF content into a fresh file; AUTO stores LF (new file). */
    xworkToolOutputInit(&tOut);
    CHECK(pWriteTool && test_entry_execute(pWriteTool, pWriteTool->pUserData, &tCtx,
        "{\"path\":\"a/b/c.txt\",\"content\":\"alpha\\r\\nbeta\\r\\n gamma delta\\r\\n\",\"mode\":\"create\"}",
        &tOut, &tError) == XWORK_RESULT_OK && tOut.bSuccess &&
        tOut.sContent && strstr(tOut.sContent, "created parent directories"),
        "write auto-creates parents and reports them");
    xworkToolOutputUnit(&tOut);
    sFile = (char*)xrtFileReadAll("tests/tmp_xwork_edit/a/b/c.txt", &iSize);
    CHECK(sFile && memchr(sFile, '\r', iSize) == NULL, "AUTO stores new files in pure LF");
    xrtFree(sFile); sFile = NULL;

    /* Batch edit: two disjoint edits in one atomic call. */
    xworkToolOutputInit(&tOut);
    CHECK(pEditTool && test_entry_execute(pEditTool, pEditTool->pUserData, &tCtx,
        "{\"path\":\"a/b/c.txt\",\"edits\":[{\"old_text\":\"alpha\",\"new_text\":\"ALPHA\"},{\"old_text\":\"gamma\",\"new_text\":\"GAMMA\"}]}",
        &tOut, &tError) == XWORK_RESULT_OK && tOut.bSuccess &&
        tOut.sContent && strstr(tOut.sContent, "applied 2 edits"),
        "edit applies a disjoint batch atomically");
    xworkToolOutputUnit(&tOut);

    /* replace_all replaces every occurrence in one edit. */
    xworkToolOutputInit(&tOut);
    CHECK(pEditTool && test_entry_execute(pEditTool, pEditTool->pUserData, &tCtx,
        "{\"path\":\"a/b/c.txt\",\"edits\":[{\"old_text\":\"a\",\"new_text\":\"-\",\"replace_all\":true}]}",
        &tOut, &tError) == XWORK_RESULT_OK && tOut.bSuccess,
        "replace_all edits every occurrence");
    xworkToolOutputUnit(&tOut);

    /* FORCE_CRLF: the same file round-trips with CRLF storage while the
     * model keeps editing in LF. */
    if ( pAgent ) pAgent->eEolPolicy = XWORK_EOL_FORCE_CRLF;
    xworkToolOutputInit(&tOut);
    CHECK(pEditTool && test_entry_execute(pEditTool, pEditTool->pUserData, &tCtx,
        "{\"path\":\"a/b/c.txt\",\"edits\":[{\"old_text\":\"ALPHA\",\"new_text\":\"FINAL\"}]}",
        &tOut, &tError) == XWORK_RESULT_OK && tOut.bSuccess,
        "FORCE_CRLF edit matches in LF space");
    xworkToolOutputUnit(&tOut);
    sFile = (char*)xrtFileReadAll("tests/tmp_xwork_edit/a/b/c.txt", &iSize);
    CHECK(sFile && strstr(sFile, "\r\n") != NULL, "FORCE_CRLF stores CRLF");
    xrtFree(sFile); sFile = NULL;
    /* Read still shows LF to the model. */
    xworkToolOutputInit(&tOut);
    CHECK(pReadTool && test_entry_execute(pReadTool, pReadTool->pUserData, &tCtx,
        "{\"path\":\"a/b/c.txt\"}", &tOut, &tError) == XWORK_RESULT_OK &&
        tOut.bSuccess && tOut.sContent && strstr(tOut.sContent, "FINAL") &&
        strstr(tOut.sContent, "\r\n") == NULL,
        "read normalizes display to LF under any policy");
    xworkToolOutputUnit(&tOut);
    if ( pAgent ) pAgent->eEolPolicy = XWORK_EOL_SYSTEM;
    xworkToolOutputInit(&tOut);
    CHECK(pWriteTool && test_entry_execute(pWriteTool, pWriteTool->pUserData, &tCtx,
        "{\"path\":\"mixed.txt\",\"content\":\"a\\rb\\nc\\r\\n\",\"mode\":\"create\"}",
        &tOut, &tError) == XWORK_RESULT_OK && tOut.bSuccess, "write mixed EOL file under system policy");
    xworkToolOutputUnit(&tOut);
    sFile = (char*)xrtFileReadAll("tests/tmp_xwork_edit/mixed.txt", &iSize);
#ifdef _WIN32
    CHECK(sFile && iSize == 9 && !memcmp(sFile, "a\r\nb\r\nc\r\n", 9), "system uses CRLF for all rows");
#else
    CHECK(sFile && iSize == 6 && !memcmp(sFile, "a\nb\nc\n", 6), "system uses LF for all rows");
#endif
    xrtFree(sFile);
    if ( pAgent ) pAgent->eEolPolicy = XWORK_EOL_FOLLOW_FILE;
    CHECK(xrtFileWriteAtomic("tests/tmp_xwork_edit/mixed.txt",
                        (xbytesview){(const uint8*)"a\rb\nc\n",6u}), "seed mixed file");
    xworkToolOutputInit(&tOut);
    CHECK(pEditTool && test_entry_execute(pEditTool, pEditTool->pUserData, &tCtx,
        "{\"path\":\"mixed.txt\",\"edits\":[{\"old_text\":\"b\\r\\nc\",\"new_text\":\"d\\re\"}]}",
        &tOut, &tError) == XWORK_RESULT_OK && tOut.bSuccess, "match CRLF and insert CR");
    xworkToolOutputUnit(&tOut);
    sFile = (char*)xrtFileReadAll("tests/tmp_xwork_edit/mixed.txt", &iSize);
    CHECK(sFile && iSize == 6 && !memcmp(sFile, "a\nd\ne\n", 6), "follow-file normalizes untouched rows");
    xrtFree(sFile);
    if ( pAgent ) pAgent->eEolPolicy = XWORK_EOL_AUTO;

    xworkAgentDestroy(pAgent);
    xllmSessionDestroy(pSession);
    (void)xrtDirRemoveAll(sWorkspace);
}

static void test_command_context_deadline(void)
{
    static const char sWorkspace[] = "tests/tmp_xwork_command_deadline";
    xllm_session_config tSessionConfig;
    xllm_session* pSession = NULL;
    xllm_error tLlmError;
    xwork_agent_config tAgentConfig;
    xwork_agent* pAgent = NULL;
    xwork_error tError;
    mock_model tMock;
    const xwork_tool_entry* pExecTool;
    xwork_tool_context tToolContext;
    xwork_tool_output tOutput;
    xwork_result eResult = XWORK_RESULT_ERROR;
    double uStartedMs;
    uint64_t uElapsedMs;
    memset(&tMock, 0, sizeof(tMock));
    memset(&tToolContext, 0, sizeof(tToolContext));
    (void)xrtDirRemoveAll(sWorkspace);
    CHECK(xrtDirCreateAll((str)sWorkspace), "command deadline test workspace created");
    xllmSessionConfigInit(&tSessionConfig);
    pSession = xllmSessionCreate(&tSessionConfig, &tLlmError);
    xworkAgentConfigInit(&tAgentConfig);
    tAgentConfig.pSession = pSession;
    tAgentConfig.uDeadline = xllmDeadlineAfterUs(300000u);
    tAgentConfig.sWorkspaceRoot = sWorkspace;
    tAgentConfig.OnAcquireModel = acquire_mock_complete;
    tAgentConfig.pModelUserData = &tMock;
    pAgent = xworkAgentCreate(&tAgentConfig, &tError);
    pExecTool = pAgent ? xwork__find_tool(pAgent, "exec") : NULL;
    tToolContext.pAgent = pAgent;
    tToolContext.sWorkspaceRoot = sWorkspace;
    xworkToolOutputInit(&tOutput);
    uStartedMs = xrtTimer();
#if defined(_WIN32)
    if ( pExecTool ) eResult = test_entry_execute(pExecTool, pExecTool->pUserData, &tToolContext,
        "{\"argv\":[\"ping\",\"-n\",\"6\",\"127.0.0.1\"],\"timeout_ms\":5000}", &tOutput, &tError);
#else
    if ( pExecTool ) eResult = test_entry_execute(pExecTool, pExecTool->pUserData, &tToolContext,
        "{\"argv\":[\"sleep\",\"5\"],\"timeout_ms\":5000}", &tOutput, &tError);
#endif
    uElapsedMs = (xrtTimer() - uStartedMs) * 1000.0;
    CHECK(pAgent && pExecTool && eResult == XWORK_RESULT_TIMEOUT &&
        tError.eCode == XWORK_ERROR_TIMEOUT && uElapsedMs < 3000u,
        "operation deadline interrupts a long command without waiting for tool timeout");
    xworkToolOutputUnit(&tOutput);
    xworkAgentDestroy(pAgent);
    xllmSessionDestroy(pSession);
    (void)xrtDirRemoveAll(sWorkspace);
}

/* ------------------------------------------------------------------ */
/* Executor adapter: the registry behind the xllm contract, and the    */
/* Agent chain through the in-process HTTP body exchange  */
/* with the built-in xwork loop completely out of the picture.          */
/* ------------------------------------------------------------------ */

static void test_executor_bind(void)
{
    static const char sWorkspace[] = "tests/tmp_xwork_exec";
    xllm_session_config tSessionConfig;
    xllm_session* pSession = NULL;
    xwork_agent_config tAgentConfig;
    xwork_agent* pAgent = NULL;
    xwork_error tError;
    xwork_executor tExecutor;
    xllm_request tRequest;
    xllm_tool_call tCall;
    xwork_executor_ctx tCtx;
    xwork_executor_result tOut;

    (void)xrtDirRemoveAll(sWorkspace);
    CHECK(xrtDirCreateAll((str)sWorkspace), "executor test workspace created");
    xllmSessionConfigInit(&tSessionConfig);
    pSession = xllmSessionCreate(&tSessionConfig, NULL);
    xworkAgentConfigInit(&tAgentConfig);
    tAgentConfig.pSession = pSession;
    tAgentConfig.sWorkspaceRoot = sWorkspace;
    /* No client and no model callback: an executor-only agent must create. */
    pAgent = xworkAgentCreate(&tAgentConfig, &tError);
    CHECK(pSession && pAgent && xworkAgentToolCount(pAgent) == 12u,
        "executor host agent carries the builtin registry");
    memset(&tExecutor, 0, sizeof(tExecutor));
    CHECK(pAgent && xworkExecutorBind(&tExecutor, pAgent, &tError),
        "executor binding attaches");

    xllmRequestInit(&tRequest);
    CHECK(tExecutor.pListTools && tExecutor.pListTools(tExecutor.pUserData, &tRequest) &&
        tRequest.iToolCount == 12u,
        "executor lists the builtin registry into a request");
    xllmRequestUnit(&tRequest);

    memset(&tCall, 0, sizeof(tCall));
    tCall.sId = (char*)"exec-1";
    tCall.sName = (char*)"write";
    tCall.sArgumentsJson = (char*)
        "{\"path\":\"note.txt\",\"content\":\"executor wrote this\",\"mode\":\"create\"}";
    memset(&tCtx, 0, sizeof(tCtx));
    tCtx.uRound = 1u;
    tCtx.uDeadline = UINT64_MAX;
    memset(&tOut, 0, sizeof(tOut));
    CHECK(tExecutor.pExecute && tExecutor.pExecute(tExecutor.pUserData, &tCall, &tCtx, &tOut) &&
        tOut.bSuccess && tOut.sContent && strstr(tOut.sContent, "status: success"),
        "executor runs write_file through the full policy path");

    tCall.sName = (char*)"definitely_not_a_tool";
    memset(&tOut, 0, sizeof(tOut));
    CHECK(tExecutor.pExecute(tExecutor.pUserData, &tCall, &tCtx, &tOut) &&
        !tOut.bSuccess && strstr(tOut.sContent, "unknown tool name"),
        "unknown tools become tool-level failures, not run failures");

    CHECK(xrtFileExists((str)"tests/tmp_xwork_exec/note.txt"),
        "executor side effect landed in the workspace");
    xworkExecutorUnbind(&tExecutor);
    xworkAgentDestroy(pAgent);
    xllmSessionDestroy(pSession);
    (void)xrtDirRemoveAll(sWorkspace);
}

typedef struct {
    unsigned iCalls;
    bool bSawTools;
    bool bFinalOnly;
} t1_script;

static xllm_response* t1_response_text(const char* sText)
{
    xllm_response* pResponse = (xllm_response*)calloc(1u, sizeof(*pResponse));
    if ( !pResponse ) { return NULL; }
    pResponse->sContent = test_strdup(sText);
    pResponse->sFinishReason = test_strdup("stop");
    if ( !pResponse->sContent ) { xllmResponseDestroy(pResponse); return NULL; }
    return pResponse;
}

static xllm_response* t1_response_write(void)
{
    xllm_response* pResponse = t1_response_text("");
    if ( !pResponse ) { return NULL; }
    pResponse->pToolCalls = (xllm_tool_call*)calloc(1u, sizeof(*pResponse->pToolCalls));
    if ( !pResponse->pToolCalls ) { xllmResponseDestroy(pResponse); return NULL; }
    pResponse->pToolCalls[0].sId = test_strdup("t1-call-1");
    pResponse->pToolCalls[0].sName = test_strdup("write");
    pResponse->pToolCalls[0].sArgumentsJson = test_strdup(
        "{\"path\":\"t1.txt\",\"content\":\"t1 chain worked\",\"mode\":\"create\"}");
    pResponse->iToolCallCount = 1u;
    free(pResponse->sFinishReason);
    pResponse->sFinishReason = test_strdup("tool_calls");
    if ( !pResponse->pToolCalls[0].sId || !pResponse->pToolCalls[0].sName ||
         !pResponse->pToolCalls[0].sArgumentsJson || !pResponse->sFinishReason ) {
        xllmResponseDestroy(pResponse);
        return NULL;
    }
    return pResponse;
}

/* ------------------------------------------------------------------ */
/* Subagent delegation: archetype registry, foreground and background   */
/* `agent` tool runs, depth lock, model override, notices.              */
/* ------------------------------------------------------------------ */

typedef struct {
    unsigned iCalls;
    char sLastModel[64];
    bool bSawDelegationPrompt;
} delegate_script;

static xllm_response* delegate_response_text(const char* sText)
{
    return t1_response_text(sText);
}

static xllm_result delegate_model_call(void* pUserData, const xllm_request* pRequest,
    const xllm_stream_callbacks* pCallbacks, xllm_response** ppResponse, xllm_error* pError)
{
    delegate_script* pScript = (delegate_script*)pUserData;
    (void)pCallbacks;
    if ( pError ) { xllmErrorInit(pError); }
    ++pScript->iCalls;
    if ( pRequest->sModel ) {
        (void)snprintf(pScript->sLastModel, sizeof(pScript->sLastModel), "%s", pRequest->sModel);
    } else {
        pScript->sLastModel[0] = '\0';
    }
    {
        size_t i;
        for ( i = 0u; i < pRequest->iMessageCount; ++i ) {
            const xllm_message* pMessage = &pRequest->pMessages[i];
            if ( pMessage->eRole == XLLM_ROLE_USER && pMessage->sContent &&
                 strstr(pMessage->sContent, "probe the workspace") ) {
                pScript->bSawDelegationPrompt = true;
            }
            if ( pMessage->eRole == XLLM_ROLE_SYSTEM && pMessage->sContent &&
                 strstr(pMessage->sContent, "You are a fast read-only inspector.") ) {
                /* identity reached the child */
            }
        }
    }
    *ppResponse = delegate_response_text("probe complete: 3 files, no blockers");
    return *ppResponse ? XLLM_RESULT_OK : XLLM_RESULT_ERROR;
}

/* ------------------------------------------------------------------ */
/* Image passthrough: read detects an image, the executor forwards the  */
/* payload, the session records it as an IMAGE part on the tool result. */
/* ------------------------------------------------------------------ */

static xwork_result preview_tool(void *Data, const xwork_tool_context *Context, const char *Args,
                                 xwork_tool_result_writer *Writer, xwork_error *Error)
{
    char Preview[] = "3 failing tests: verify module A";
    char Long[16384];
    (void)Data; (void)Context; (void)Args; (void)Error;
    memset(Long, 'x', sizeof(Long));
    Long[sizeof(Long)-1] = 0;
    CHECK(!xworkToolResultWriterSetPreview(Writer, Long) &&
          xworkToolResultWriterSetPreview(Writer, Preview) &&
          !xworkToolResultWriterSetPreview(Writer, "replacement"),
          "one bounded optional preview can be offered without invalidating capture");
    memset(Preview, 'y', sizeof(Preview));
    return xworkToolResultWriterSetSuccess(Writer, true) &&
           xworkToolResultWriterWriteText(Writer, Long) ? XWORK_RESULT_OK : XWORK_RESULT_ERROR;
}

static void test_image_passthrough(void)
{
    static const char sWorkspace[] = "tests/tmp_xwork_image";
    static const unsigned char sPng[] = {
        0x89u, 0x50u, 0x4eu, 0x47u, 0x0du, 0x0au, 0x1au, 0x0au, 0x00u, 0x00u, 0x00u, 0x0du,
        0x49u, 0x48u, 0x44u, 0x52u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x01u,
        0x08u, 0x04u, 0x00u, 0x00u, 0x00u, 0xb5u, 0x1cu, 0x0cu, 0x02u, 0x00u, 0x00u, 0x00u,
        0x0bu, 0x49u, 0x44u, 0x41u, 0x54u, 0x78u, 0xdau, 0x63u, 0xfcu, 0xffu, 0x1fu, 0x00u,
        0x03u, 0x03u, 0x02u, 0x00u, 0xefu, 0xbfu, 0x97u, 0xdbu, 0x00u, 0x00u, 0x00u, 0x00u,
        0x49u, 0x45u, 0x4eu, 0x44u, 0xaeu, 0x42u, 0x60u, 0x82u,
    };
    xllm_session_config tSessionConfig;
    xllm_session* pSession = NULL;
    xwork_agent_config tAgentConfig;
    xwork_agent* pAgent = NULL;
    xwork_error tError;
    const xwork_tool_entry* pReadTool;
    xwork_tool_context tCtx;
    xwork_tool_output tOut;
    xwork_executor tExecutor;
    size_t i;

    (void)xrtDirRemoveAll(sWorkspace);
    CHECK(xrtDirCreateAll((str)sWorkspace), "image workspace created");
    CHECK(xrtFileWriteAtomic("tests/tmp_xwork_image/pic.dat",
            (xbytesview){ sPng, sizeof(sPng) }), "png fixture written");

    xllmSessionConfigInit(&tSessionConfig);
    pSession = xllmSessionCreate(&tSessionConfig, NULL);
    xworkAgentConfigInit(&tAgentConfig);
    tAgentConfig.pSession = pSession;
    tAgentConfig.sWorkspaceRoot = sWorkspace;
    pAgent = xworkAgentCreate(&tAgentConfig, &tError);
    pReadTool = pAgent ? xwork__find_tool(pAgent, "read") : NULL;
    memset(&tCtx, 0, sizeof(tCtx));
    tCtx.pAgent = pAgent;
    tCtx.sWorkspaceRoot = sWorkspace;

    /* read detects the image by magic and returns the payload. */
    xworkToolOutputInit(&tOut);
    CHECK(pReadTool && test_entry_execute(pReadTool, pReadTool->pUserData, &tCtx,
        "{\"path\":\"pic.dat\"}", &tOut, &tError) == XWORK_RESULT_OK &&
        tOut.bSuccess && tOut.sContent && strstr(tOut.sContent, "image/png") &&
        tOut.pImageBytes && tOut.iImageSize == sizeof(sPng) &&
        memcmp(tOut.pImageBytes, sPng, sizeof(sPng)) == 0,
        "read detects the png magic and attaches the payload");
    xworkToolOutputUnit(&tOut);
    /* Extension lies: a text file named .png stays text. */
    CHECK(xrtFileWriteAtomic("tests/tmp_xwork_image/fake.png",
            (xbytesview){ (const uint8*)"plain text", 10u }), "fake png written");
    xworkToolOutputInit(&tOut);
    CHECK(pReadTool && test_entry_execute(pReadTool, pReadTool->pUserData, &tCtx,
        "{\"path\":\"fake.png\"}", &tOut, &tError) == XWORK_RESULT_OK &&
        tOut.bSuccess && !tOut.pImageBytes && strstr(tOut.sContent, "plain text"),
        "a lying extension does not trigger passthrough");
    xworkToolOutputUnit(&tOut);

    {
        xwork_tool_output Short = {0};
        bool Attached = true;
        CHECK(xworkToolOutputSet(&Short, true, "pic.dat") &&
              xworkToolOutputSetImage(&Short, sPng, 29u, "image/png") &&
              xwork__finalize_image(pAgent, &Short, &Attached) && !Attached && !Short.bSuccess &&
              strstr(Short.sContent, "invalid header") && Short.iImageSize == 29u,
              "short PNG header is retained privately but never enters a model request");
        xworkToolOutputUnit(&Short);
    }
    {
        xwork_tool_definition Tool = {0};
        Tool.sName = "preview";
        Tool.sDescription = "custom preview test";
        Tool.sParametersJson = "{\"type\":\"object\"}";
        Tool.uEffects = XWORK_TOOL_EFFECT_READ_ONLY;
        Tool.OnExecuteV2 = preview_tool;
        CHECK(xworkAgentRegisterTool(pAgent, &Tool, &tError), "preview callback registered");
    }
    /* Full chain: executor forwards the image; the session tool message
     * carries it as an IMAGE part. */
    if ( pAgent && xworkExecutorBind(&tExecutor, pAgent, &tError) ) {
        xllm_tool_call tCall;
        xwork_executor_ctx tECtx;
        xwork_executor_result tEResult;
        memset(&tCall, 0, sizeof(tCall));
        tCall.sName = (char*)"read";
        memset(&tECtx, 0, sizeof(tECtx));
        tECtx.uDeadline = UINT64_MAX;
        tCall.sId = (char*)"missing-1";
        tCall.sArgumentsJson = (char*)"{\"path\":\"missing-read-file.txt\"}";
        memset(&tEResult, 0, sizeof(tEResult));
        xrtClearError();
        CHECK(tExecutor.pExecute(tExecutor.pUserData, &tCall, &tECtx, &tEResult) &&
            !tEResult.bSuccess && tEResult.sContent &&
            strstr(tEResult.sContent, "file not found") &&
            strstr(tEResult.sContent, "filesystem_error:") && xrtGetError() == NULL,
            "handled read failure stays in the tool result without leaving a thread error");
        tCall.sId = (char*)"img-1";
        tCall.sArgumentsJson = (char*)"{\"path\":\"pic.dat\"}";
        memset(&tEResult, 0, sizeof(tEResult));
        CHECK(tExecutor.pExecute(tExecutor.pUserData, &tCall, &tECtx, &tEResult) &&
            tEResult.pImageBytes && tEResult.iImageSize == sizeof(sPng) &&
            tEResult.sImageMime && strcmp(tEResult.sImageMime, "image/png") == 0,
            "executor forwards the image payload with mime");
        {
            uint64_t uTurn = xllmSessionBeginTurn(pSession);
            xllm_tool_call tPair;
            xllm_response tPairResponse;
            memset(&tPair, 0, sizeof(tPair));
            tPair.sId = (char*)"img-1";
            tPair.sName = (char*)"read";
            tPair.sArgumentsJson = (char*)"{\"path\":\"pic.dat\"}";
            memset(&tPairResponse, 0, sizeof(tPairResponse));
            tPairResponse.sContent = (char*)"";
            tPairResponse.pToolCalls = &tPair;
            tPairResponse.iToolCallCount = 1u;
            CHECK(xllmSessionAddAssistantResponse(pSession, uTurn, &tPairResponse) &&
                xllmSessionPendingToolCallCount(pSession) == 1u,
                "image fixture call is pending before the result");
            CHECK(xllmSessionAddToolResultWithImage(pSession, uTurn, "img-1",
                tEResult.sContent, tEResult.pImageBytes, tEResult.iImageSize,
                tEResult.sImageMime, NULL), "image tool result enters the ledger");
            CHECK(xllmSessionPendingToolCallCount(pSession) == 0u,
                "the image result resolves its pending call");
        }
        tCall.sId = (char*)"preview-1";
        tCall.sName = (char*)"preview";
        tCall.sArgumentsJson = (char*)"{}";
        memset(&tEResult, 0, sizeof(tEResult));
        CHECK(tExecutor.pExecute(tExecutor.pUserData, &tCall, &tECtx, &tEResult) &&
            tEResult.sContent && strstr(tEResult.sContent, "3 failing tests: verify module A") &&
            !strstr(tEResult.sContent, "xxxxxxxxxx"),
            "executor adopts a copied domain preview for oversized text only");
        xworkExecutorUnbind(&tExecutor);
    }
    else {
        CHECK(false, "executor binding for image chain");
    }

    (void)i;
    xworkAgentDestroy(pAgent);
    xllmSessionDestroy(pSession);
    (void)xrtDirRemoveAll(sWorkspace);
}

static void test_subagent_delegation(void)
{
    static const char sWorkspace[] = "tests/tmp_xwork_delegation";
    xllm_session_config tSessionConfig;
    xllm_session* pSession = NULL;
    xwork_agent_config tAgentConfig;
    xwork_agent* pAgent = NULL;
    xwork_error tError;
    xllm_error tLlmError;
    const xwork_tool_entry* pAgentTool;
    xwork_tool_context tCtx;
    xwork_tool_output tOut;
    delegate_script tScript;
    xwork_subagent_type tType;
    const char* sTools[2];
    xwork_task_notice tNotices[2];

    (void)xrtDirRemoveAll(sWorkspace);
    CHECK(xrtDirCreateAll((str)sWorkspace), "delegation workspace created");
    memset(&tScript, 0, sizeof(tScript));
    xllmSessionConfigInit(&tSessionConfig);
    pSession = xllmSessionCreate(&tSessionConfig, &tLlmError);
    xworkAgentConfigInit(&tAgentConfig);
    tAgentConfig.OnAcquireModel = acquire_delegate_model_call;
    tAgentConfig.pModelUserData = &tScript;
    tAgentConfig.pSession = pSession;
    tAgentConfig.sWorkspaceRoot = sWorkspace;
    pAgent = xworkAgentCreate(&tAgentConfig, &tError);
    CHECK(pSession && pAgent, "delegation fixture agent creates");
    CHECK(pAgent && xworkAgentSubagentTypeCount(pAgent) == 0u &&
        xwork__find_tool(pAgent, "agent") == NULL,
        "agent tool is absent before any type is registered");

    memset(&tType, 0, sizeof(tType));
    tType.sName = "probe";
    tType.sDescription = "fast read-only inspection; returns a short report";
    tType.sSystemPrompt = "You are a fast read-only inspector. Report findings only.";
    sTools[0] = "read";
    tType.psTools = sTools;
    tType.iToolCount = 1u;
    tType.sModel = "ornith-35b";
    tType.uMaxTurns = 4u;
    tType.uTimeoutMs = 10000u;
    tType.iMaxFinalBytes = 4096u;
    tType.bReadOnly = true;
    CHECK(pAgent && xworkAgentRegisterSubagentType(pAgent, &tType, &tError),
        "subagent type registers");
    pAgentTool = pAgent ? xwork__find_tool(pAgent, "agent") : NULL;
    CHECK(pAgentTool && pAgentTool->sDescription &&
        strstr(pAgentTool->sDescription, "probe") != NULL &&
        strstr(pAgentTool->sDescription, "fast read-only inspection") != NULL,
        "agent tool appears with the roster woven into its description");
    CHECK(!xworkAgentRegisterSubagentType(pAgent, &tType, &tError),
        "duplicate type names are rejected");

    memset(&tCtx, 0, sizeof(tCtx));
    tCtx.pAgent = pAgent;
    tCtx.sWorkspaceRoot = sWorkspace;
    tCtx.uAgentTurn = 7u;

    /* Foreground delegation: blocking, returns the final report. */
    xworkToolOutputInit(&tOut);
    CHECK(pAgentTool && test_entry_execute(pAgentTool, pAgentTool->pUserData, &tCtx,
        "{\"name\":\"probe\",\"prompt\":\"probe the workspace and report\"}",
        &tOut, &tError) == XWORK_RESULT_OK && tOut.bSuccess &&
        tOut.sContent && strstr(tOut.sContent, "probe complete: 3 files") &&
        strstr(tOut.sContent, "final report"),
        "foreground delegation returns the child's final report");
    CHECK(tScript.iCalls >= 1u && tScript.bSawDelegationPrompt,
        "the child saw the delegation prompt in a fresh session");
    CHECK(strcmp(tScript.sLastModel, "ornith-35b") == 0,
        "the type's model override reaches every child request");
    xworkToolOutputUnit(&tOut);

    /* Unknown type: tool-level failure. */
    xworkToolOutputInit(&tOut);
    CHECK(pAgentTool && test_entry_execute(pAgentTool, pAgentTool->pUserData, &tCtx,
        "{\"name\":\"nonexistent\",\"prompt\":\"x\"}", &tOut, &tError) == XWORK_RESULT_OK &&
        !tOut.bSuccess && tOut.sContent && strstr(tOut.sContent, "unknown subagent type"),
        "unknown roster names fail at tool level");
    xworkToolOutputUnit(&tOut);

    /* Background delegation: task table entry + notice delivery. */
    xworkToolOutputInit(&tOut);
    CHECK(pAgentTool && test_entry_execute(pAgentTool, pAgentTool->pUserData, &tCtx,
        "{\"name\":\"probe\",\"prompt\":\"probe the workspace again\",\"background\":true,"
        "\"notify\":\"probe done; fold the report in\"}",
        &tOut, &tError) == XWORK_RESULT_OK && tOut.bSuccess &&
        tOut.sContent && strstr(tOut.sContent, "task_id:"),
        "background delegation returns a task id");
    xworkToolOutputUnit(&tOut);
    {
        xwork_process_entry* pEntry = pAgent ? xwork__process_find(pAgent, 1u, NULL) : NULL;
        size_t i;
        bool bDone = false;
        for ( i = 0u; i < 2000u && pEntry && !bDone; ++i ) {
            bDone = !xwork__task_running(pEntry);
            if ( !bDone ) xrtSleep(5u);
        }
        CHECK(pEntry && bDone, "background delegation finishes");
        CHECK(pAgent && xworkAgentTakeTaskNotices(pAgent, tNotices, 2u) == 1u &&
            tNotices[0].eKind == XWORK_TASK_AGENT && tNotices[0].bExitedCleanly &&
            tNotices[0].sNotify && strcmp(tNotices[0].sNotify, "probe done; fold the report in") == 0 &&
            tNotices[0].sPreview && strstr(tNotices[0].sPreview, "probe complete"),
            "agent-task notice delivers the notify message and report preview");
    }

    /* Depth lock: from inside a delegation the agent tool refuses. We
     * simulate depth by running the tool through a child agent context —
     * simplest proof: a registered child copy would carry uAgentDepth=1;
     * here we verify the parent-level guard text via a manual depth set. */
    if ( pAgent ) {
        const xwork_tool_entry* pTool = xwork__find_tool(pAgent, "agent");
        pAgent->uAgentDepth = 1u;
        xworkToolOutputInit(&tOut);
        CHECK(pTool && test_entry_execute(pTool, pTool->pUserData, &tCtx,
            "{\"name\":\"probe\",\"prompt\":\"nested\"}", &tOut, &tError) == XWORK_RESULT_OK &&
            !tOut.bSuccess && strstr(tOut.sContent, "depth lock"),
            "depth lock refuses nested delegation");
        xworkToolOutputUnit(&tOut);
        pAgent->uAgentDepth = 0u;
    }

    /* Unregister: tool disappears when the roster empties. */
    CHECK(pAgent && xworkAgentUnregisterSubagentType(pAgent, "probe", &tError) &&
        xwork__find_tool(pAgent, "agent") == NULL &&
        xworkAgentSubagentTypeCount(pAgent) == 0u,
        "unregister removes the agent tool with the roster");

    xworkAgentDestroy(pAgent);
    xllmSessionDestroy(pSession);
    (void)xrtDirRemoveAll(sWorkspace);
}

static xllm_result t1_script_call(void* pUserData, const xllm_request* pRequest,
    const xllm_stream_callbacks* pCallbacks, xllm_response** ppResponse, xllm_error* pError)
{
    t1_script* pScript = (t1_script*)pUserData;
    (void)pCallbacks;
    if ( pError ) { xllmErrorInit(pError); }
    ++pScript->iCalls;
    if ( pRequest->iToolCount == 12u ) { pScript->bSawTools = true; }
    *ppResponse = ( pScript->iCalls == 1u && !pScript->bFinalOnly )
        ? t1_response_write() : t1_response_text("t1 finished");
    return *ppResponse ? XLLM_RESULT_OK : XLLM_RESULT_ERROR;
}

static bool durable_stop_guard(void *data, const xwork_event *event)
{
    (void)data;
    /* Stop after the durable model response and before the first tool. */
    return event->eKind != XWORK_EVENT_MODEL_DONE || !event->iResponseToolCallCount;
}

static void test_agent_tool_chain(void)
{
    static const char sWorkspace[] = "tests/tmp_xwork_t1";
    xllm_session_config tSessionConfig;
    xllm_session* pSession = NULL;
    xwork_agent_config tAgentConfig;
    xwork_agent* pAgent = NULL;
    xwork_error tError;
    xllm_error tLlmError;
    xwork_executor tExecutor;
    xwork_run_result tSummary;
    t1_script tScript;

    (void)xrtDirRemoveAll(sWorkspace);
    CHECK(xrtDirCreateAll((str)sWorkspace), "t1 workspace created");
    memset(&tScript, 0, sizeof(tScript));
    xllmSessionConfigInit(&tSessionConfig);
    pSession = xllmSessionCreate(&tSessionConfig, &tLlmError);
    xworkAgentConfigInit(&tAgentConfig);
    tAgentConfig.OnAcquireModel = acquire_t1_script_call;
    tAgentConfig.pModelUserData = &tScript;
    tAgentConfig.bRequireVerificationAfterWrite = false;
    tAgentConfig.pSession = pSession;
    tAgentConfig.sWorkspaceRoot = sWorkspace;
    pAgent = xworkAgentCreate(&tAgentConfig, &tError);
    CHECK(pSession && pAgent && xworkExecutorBind(&tExecutor, pAgent, &tError),
        "t1 chain assembles: test session + agent + executor");
    memset(&tSummary, 0, sizeof(tSummary));
    CHECK(pSession && xworkAgentRun(pAgent, "create t1.txt", &tSummary, &tError) == XWORK_RESULT_OK,
        "agent drives the complete tool chain");
    CHECK(tScript.iCalls == 2u && tScript.bSawTools &&
        tSummary.uModelCalls == 2u && tSummary.uToolCalls == 1u &&
        tSummary.sFinalText && strcmp(tSummary.sFinalText, "t1 finished") == 0,
        "t1 summary: two rounds, one executed tool, final text");
    CHECK(xrtFileExists((str)"tests/tmp_xwork_t1/t1.txt"),
        "t1 write_file side effect landed");
    CHECK(xllmSessionPendingToolCallCount(pSession) == 0u,
        "t1 chain leaves no pending calls");
    xworkRunResultUnit(&tSummary);
    xworkExecutorUnbind(&tExecutor);
    xworkAgentDestroy(pAgent);
    xllmSessionDestroy(pSession);
    (void)xrtDirRemoveAll(sWorkspace);
}

static void test_run_window_and_durable_recovery(void)
{
    static const char sWorkspace[] = "tests/tmp_xwork_durable";
    static const char sSnapshot[] = "tests/tmp_xwork_durable/state.json";
    static const char sJournal[] = "tests/tmp_xwork_durable/journal.jsonl";
    xllm_session_config tSessionConfig;
    xllm_session* pSession = NULL;
    xwork_agent_config tAgentConfig;
    xwork_agent* pAgent = NULL;
    xwork_error tError;
    xllm_error tLlmError;
    xwork_executor tExecutor;
    xwork_run_result tSummary;
    t1_script tScript;
    xwork_tool_definition tDynamic;
    xwork_run_result tResult;

    (void)xrtDirRemoveAll(sWorkspace);
    CHECK(xrtDirCreateAll((str)sWorkspace), "durable workspace created");

    /* Run window: registry mutation and re-entry are rejected while open. */
    memset(&tScript, 0, sizeof(tScript));
    xllmSessionConfigInit(&tSessionConfig);
    pSession = xllmSessionCreate(&tSessionConfig, &tLlmError);
    xworkAgentConfigInit(&tAgentConfig);
    tAgentConfig.OnAcquireModel = acquire_t1_script_call;
    tAgentConfig.pModelUserData = &tScript;
    tAgentConfig.bRequireVerificationAfterWrite = false;
    tAgentConfig.pSession = pSession;
    tAgentConfig.sWorkspaceRoot = sWorkspace;
    pAgent = xworkAgentCreate(&tAgentConfig, &tError);
    memset(&tExecutor, 0, sizeof(tExecutor));
    CHECK(pSession && pAgent && xworkExecutorBind(&tExecutor, pAgent, &tError),
        "durable fixture assembles");
    memset(&tDynamic, 0, sizeof(tDynamic));
    tDynamic.sName = "window_probe";
    tDynamic.sDescription = "mutation probe";
    tDynamic.sParametersJson = "{\"type\":\"object\"}";
    tDynamic.uEffects = XWORK_TOOL_EFFECT_READ_ONLY;
    tDynamic.OnExecute = registry_probe_execute;
    CHECK(pAgent && xworkAgentRunBegin(pAgent, &tError) &&
        !xworkAgentRegisterTool(pAgent, &tDynamic, &tError) &&
        tError.eCode == XWORK_ERROR_CONTEXT &&
        !xworkAgentRunBegin(pAgent, &tError),
        "run window rejects registry mutation and re-entry");
    xworkAgentRunEnd(pAgent);
    CHECK(pAgent && xworkAgentRegisterTool(pAgent, &tDynamic, &tError),
        "registry mutation works after the window closes");
    memset(&tResult, 0, sizeof(tResult));
    xworkAgentUnregisterTool(pAgent, "window_probe", &tError);

    /* Durable chain: journal on -> run stopped mid-batch (pending tool call)
     * -> Save (snapshot keeps the journal) -> destroy (crash) -> Recover ->
     * resume with explicit retry authorization, no new prompt. */
    CHECK(pSession && xllmSessionEnableJournal(pSession, sJournal, &tLlmError),
        "journal attaches to the fixture session");
    pAgent->OnEvent = durable_stop_guard;
    memset(&tSummary, 0, sizeof(tSummary));
    CHECK(pSession && xworkAgentRun(pAgent, "durable task", &tSummary, &tError) == XWORK_RESULT_CANCELLED &&
          !xrtFileExists((str)"tests/tmp_xwork_durable/t1.txt"),
        "durable run stops with a pending tool call");
    CHECK(pSession && xllmSessionPendingToolCallCount(pSession) == 1u,
        "crash fixture leaves exactly one pending call");
    CHECK(pSession && xllmSessionSave(pSession, sSnapshot, &tLlmError),
        "snapshot saves before the simulated crash");
    xworkRunResultUnit(&tSummary);
    xworkExecutorUnbind(&tExecutor);
    xworkAgentDestroy(pAgent);
    pAgent = NULL;
    xllmSessionDestroy(pSession);
    pSession = NULL;   /* crash: everything above is gone */

    memset(&tScript, 0, sizeof(tScript));
    tScript.bFinalOnly = true;   /* the resumed model round answers directly */
    pSession = xllmSessionRecover(sSnapshot, sJournal, NULL, &tLlmError);
    CHECK(pSession != NULL, "session recovers from snapshot plus journal");
    xworkAgentConfigInit(&tAgentConfig);
    tAgentConfig.OnAcquireModel = acquire_t1_script_call;
    tAgentConfig.pModelUserData = &tScript;
    tAgentConfig.bRequireVerificationAfterWrite = false;
    tAgentConfig.pSession = pSession;
    tAgentConfig.sWorkspaceRoot = sWorkspace;
    pAgent = xworkAgentCreate(&tAgentConfig, &tError);
    memset(&tExecutor, 0, sizeof(tExecutor));
    CHECK(pSession && pAgent && xworkExecutorBind(&tExecutor, pAgent, &tError),
        "post-crash fixture reassembles");
    memset(&tSummary, 0, sizeof(tSummary));
    xwork_recovery_decision decision;
    xwork_resume_options options;
    xworkRecoveryDecisionInit(&decision);
    decision.sToolCallId = "t1-call-1";
    xwork_recovery_snapshot *pending = xworkAgentRecoverySnapshot(pAgent, &tError);
    xwork_recovery_call_info info;
    xworkRecoveryCallInfoInit(&info);
    CHECK(pending && xworkRecoverySnapshotAt(pending, 0u, &info) && !info.bResultSaved,
          "unstarted write has no completion receipt");
    memcpy(decision.sExecutionId, info.sExecutionId, sizeof(decision.sExecutionId));
    decision.eAction = XWORK_RECOVERY_RESTORE;
    xworkResumeOptionsInit(&options);
    options.pDecisions = &decision;
    options.iDecisionCount = 1u;
    CHECK(!xworkRecoverySnapshotValidate(pending, &options, &tError) &&
          tError.eCode == XWORK_ERROR_RECOVERY_REQUIRED &&
          !xrtFileExists((str)"tests/tmp_xwork_durable/t1.txt"),
          "missing receipt can never turn an explicit restore into a fresh write");
    decision.eAction = XWORK_RECOVERY_RETRY;
    decision.sExecutionId[0] = info.sExecutionId[0] == '0' ? '1' : '0';
    CHECK(!xworkRecoverySnapshotValidate(pending, &options, &tError), "reused call id does not authorize stale execution");
    decision.sExecutionId[0] = info.sExecutionId[0];
    CHECK(xworkRecoverySnapshotValidate(pending, &options, &tError), "matching decision admitted");
    xworkRecoverySnapshotRelease(pending);
    CHECK(pSession && xworkAgentResumeWithOptions(pAgent, &options, &tSummary, &tError) == XWORK_RESULT_OK &&
        tSummary.sFinalText && strcmp(tSummary.sFinalText, "t1 finished") == 0,
        "resumed run drains the pending call and finishes");
    CHECK(xrtFileExists((str)"tests/tmp_xwork_durable/t1.txt"),
        "the pending write landed after recovery");
    CHECK(pSession && xllmSessionPendingToolCallCount(pSession) == 0u,
        "recovery leaves no pending calls");
    xworkRunResultUnit(&tSummary);
    xworkExecutorUnbind(&tExecutor);
    xworkAgentDestroy(pAgent);
    xllmSessionDestroy(pSession);
    (void)xrtDirRemoveAll(sWorkspace);
}

static int run_mcp_test_server(void)
{
    char sLine[65536];
    while ( fgets(sLine, sizeof(sLine), stdin) ) {
        const char* sIdText = strstr(sLine, "\"id\":");
        unsigned long long uId = sIdText ? strtoull(sIdText + 5u, NULL, 10) : 0u;
        if ( strstr(sLine, "\"method\":\"initialize\"") ) {
            printf("{\"jsonrpc\":\"2.0\",\"id\":%llu,\"result\":{\"protocolVersion\":\"2025-11-25\",\"capabilities\":{\"tools\":{\"listChanged\":false}},\"serverInfo\":{\"name\":\"xwork-test-mcp\",\"version\":\"1.0\"}}}\n", uId);
            fflush(stdout);
        } else if ( strstr(sLine, "\"method\":\"tools/list\"") ) {
            printf("{\"jsonrpc\":\"2.0\",\"id\":%llu,\"result\":{\"tools\":[{\"name\":\"echo\",\"description\":\"Echo test text.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\"}},\"required\":[\"text\"],\"additionalProperties\":false},\"annotations\":{\"readOnlyHint\":true}}]}}\n", uId);
            fflush(stdout);
        } else if ( strstr(sLine, "\"method\":\"tools/call\"") ) {
            if ( strstr(sLine, "\"text\":\"delay\"") ) xrtSleep(3000u);
            printf("{\"jsonrpc\":\"2.0\",\"id\":%llu,\"result\":{\"content\":[{\"type\":\"text\",\"text\":\"echo: hello mcp\"}],\"structuredContent\":{\"echoed\":true},\"isError\":false}}\n", uId);
            fflush(stdout);
        }
    }
    return ferror(stdin) ? 1 : 0;
}

/* Follow the actual model instruction, so this catches a conflicting system
 * format even when the user-side compaction prompt names the correct style. */
static xllm_result style_summary_complete(void* Data, const xllm_request* Request,
    const xllm_stream_callbacks* Callbacks, xllm_response** Response, xllm_error* Error)
{
    const char* Coding =
        "Goal: preserve the original coding task and the exact pending next action.\n"
        "Constraints & Preferences: keep all completed work and stay within the original workspace boundaries.\n"
        "Progress: prior synthetic turns completed successfully and no tool calls are currently unresolved.\n"
        "Key Decisions: retain the original files, commands and verification evidence without inventing outcomes.\n"
        "Next Steps: continue the latest user request after committing this valid summary checkpoint.\n"
        "Critical Context: this is a synthetic local test with no production credentials or file mutations.\n";
    const char* General =
        "Goal: preserve the original conversation and the exact pending next action.\n"
        "Constraints: keep all established preferences and facts without inventing any completed work.\n"
        "Progress: prior synthetic turns completed successfully and no tool calls are currently unresolved.\n"
        "Key Decisions: retain the original facts, constraints and verification evidence for the next turn.\n"
        "Next Steps: continue the latest user request after committing this valid summary checkpoint.\n"
        "Critical Context: this is a synthetic local test with no production credentials or file mutations.\n";
    const char* Durable =
        "Objective: preserve the original task and the exact pending next action.\n"
        "Constraints: keep completed work and obey the original workspace boundaries.\n"
        "Architecture and decisions: retain the same session and safe completed prefix.\n"
        "Completed work: prior synthetic turns completed with no unresolved tool calls.\n"
        "Current repository state: no production files or credentials were changed.\n"
        "Verification evidence: the old turns contain only completed synthetic user and assistant messages.\n"
        "Open issues and risks: the latest request remains pending and is not claimed complete.\n"
        "Exact next actions: commit this valid summary checkpoint and continue the user's request.\n";
    const char* Text = request_has_text(Request, "## Constraints & Preferences") ? Coding :
        request_has_text(Request, "## Goal") ? General : Durable;
    (void)Data; (void)Callbacks; (void)Error;
    if (strstr(Request->pMessages[0].sContent, "Return exactly these populated headings: Objective")) Text=Durable;
    *Response=mock_response(Text,0u);
    return *Response ? XLLM_RESULT_OK : XLLM_RESULT_ERROR;
}
static void test_compaction_styles(void)
{
    const char* pStyles[] = { NULL, "general", "durable" };
    char sHistory[2001];
    size_t i;
    memset(sHistory, 'x', sizeof(sHistory) - 1u);
    sHistory[sizeof(sHistory) - 1u] = '\0';
    for ( i = 0u; i < sizeof(pStyles) / sizeof(pStyles[0]); ++i ) {
        xllm_session_config tConfig;
        xllm_error tModelError;
        xwork_error tError;
        xwork_agent_config tAgentConfig;
        xllm_session* pSession;
        xwork_agent* pAgent;
        xllm_session_summary tSummary;
        xwork_result eResult;
        unsigned int uTurn;
        xllmSessionConfigInit(&tConfig);
        tConfig.sSummaryStyle = pStyles[i];
        tConfig.uContextWindowTokens = 8000u;
        tConfig.uMaxOutputTokens = 600u;
        tConfig.uSafetyReserveTokens = 100u;
        tConfig.uSummaryMaxTokens = 400u;
        tConfig.uKeepRecentTokens = 1000u;
        pSession = xllmSessionCreate(&tConfig, &tModelError);
        CHECK(pSession != NULL, "summary style session created");
        if ( !pSession ) continue;
        for ( uTurn = 0u; uTurn < 3u; ++uTurn ) {
            uint64_t uId = xllmSessionBeginTurn(pSession);
            CHECK(uId && xllmSessionAddText(pSession, uId, XLLM_ROLE_USER, sHistory, 0u) &&
                xllmSessionAddText(pSession, uId, XLLM_ROLE_ASSISTANT, sHistory, 0u),
                "summary style completed turn seeded");
        }
        xworkAgentConfigInit(&tAgentConfig);
        tAgentConfig.pSession = pSession;
        tAgentConfig.sModel = "mock-model";
        tAgentConfig.sWorkspaceRoot = ".";
        tAgentConfig.OnAcquireModel = acquire_style_summary_complete;
        pAgent = xworkAgentCreate(&tAgentConfig, &tError);
        eResult = pAgent ? xworkAgentCompact(pAgent, &tError) : XWORK_RESULT_ERROR;
        if ( eResult != XWORK_RESULT_OK ) {
            fprintf(stderr, "summary style %s: %s\n",
                pStyles[i] ? pStyles[i] : "coding", tError.sMessage);
        }
        CHECK(eResult == XWORK_RESULT_OK, pStyles[i] ? pStyles[i] :
            "default coding summary honors its own style");
        CHECK(xllmSessionGetSummary(pSession, &tSummary) && tSummary.sText && tSummary.sText[0],
            "style summary checkpoint committed");
        xworkAgentDestroy(pAgent);
        xllmSessionDestroy(pSession);
    }
}

#include "path_boundary_cases.h"
#include "delivery_cases.h"
#include "result_budget_cases.h"
#include "read_reference_cases.h"
static unsigned recovery_policy_calls,recovery_notices;
static bool recovery_opt_in,recovery_needs_change,recovery_repair_storage;
static unsigned recovery_probes;
static bool recovery_owner_retain(void* Data){(void)Data;return true;}
static void recovery_owner_release(void* Data){(void)Data;}
static xwork_result recovery_policy(void* Data,xwork_agent_extension_context* Context,xwork_error* Error)
{
    (void)Data;(void)Error;
    if(Context->ePhase==XWORK_AGENT_EXTENSION_RECOVERY){
        if(Context->bRecoveryProbe){Context->bRecoveryReady=++recovery_probes>=2;return XWORK_RESULT_OK;}
        if(recovery_repair_storage&&!strcmp(Context->sRecoveryStage,"storage")){(void)remove(".build/xwork-retained-checkpoint");recovery_repair_storage=false;}
        recovery_policy_calls++;
        Context->bRecoveryHandled=recovery_opt_in;
        Context->uRecoveryDelayMs=1;Context->bRecoveryNeedsChange=recovery_needs_change;
    }
    return XWORK_RESULT_OK;
}
static bool recovery_notice(void* Data,const xwork_event* Event)
{
    (void)Data;if(Event->eKind==XWORK_EVENT_RECOVERY_WAIT)recovery_notices++;
    return true;
}
static unsigned recovery_model_calls,recovery_tool_effects;
static xwork_result recovery_oom_tool(void* Data,const xwork_tool_context* Context,const char* Args,xwork_tool_output* Output,xwork_error* Error)
{
    (void)Data;(void)Context;(void)Args;(void)Output;++recovery_tool_effects;
    xworkErrorInit(Error);Error->eCode=XWORK_ERROR_OUT_OF_MEMORY;return XWORK_RESULT_ERROR;
}
static xllm_result recovery_model(void* Data,const xllm_request* Request,const xllm_stream_callbacks* Callbacks,xllm_response** Response,xllm_error* Error)
{
    (void)Data;(void)Callbacks;(void)Error;++recovery_model_calls;
    if(recovery_model_calls==1){*Response=mock_response("",1u);return *Response&&mock_set_call(*Response,0,"once","effect_then_oom","{}")?XLLM_RESULT_OK:XLLM_RESULT_ERROR;}
    CHECK(request_has_text(Request,"Execution may have applied effects"),"OOM result tells the model to inspect effects instead of blind replay");
    *Response=mock_response("Completed effects retained; result allocation recovered.",0u);return *Response?XLLM_RESULT_OK:XLLM_RESULT_ERROR;
}
static void test_host_recovery(void)
{
    xwork_agent_config Config;xwork_error Error;xllm_session_config SessionConfig;
    xllmSessionConfigInit(&SessionConfig);xllm_session* Session=xllmSessionCreate(&SessionConfig,NULL);
    xcancel* Cancel=xrtCancelCreate();xworkAgentConfigInit(&Config);
    Config.pSession=Session;Config.pCancel=Cancel;Config.OnExtension=recovery_policy;
    Config.sWorkspaceRoot=".";
    Config.pOwnerUserData=&recovery_opt_in;Config.OnOwnerRetain=recovery_owner_retain;Config.OnOwnerRelease=recovery_owner_release;
    Config.OnEvent=recovery_notice;Config.bAutoSaveSession=false;
    xwork_agent* Agent=xworkAgentCreate(&Config,&Error);
    CHECK(Agent!=NULL,"recovery agent created");
    if(Agent){
        recovery_policy_calls=recovery_notices=0;recovery_opt_in=false;
        CHECK(!xwork__recover(Agent,"resource",&Error,1,true),"recovery must explicitly opt in");
        recovery_opt_in=true;
        CHECK(!xwork__recover(Agent,"resource",&Error,1,false),"uncertain effects cannot be replayed");
        CHECK(xwork__recover(Agent,"resource",&Error,1,true),"safe boundary recovers");
        CHECK(recovery_policy_calls==2&&recovery_notices==2,"one policy decision and paired progress notices");
        CHECK(xwork__recover(Agent,"storage",&Error,1,true)&&recovery_notices==2,"storage recovery cannot recursively invoke the failed sink");
        (void)xrtDirRemoveAll(".build/xwork-retained-checkpoint");
        CHECK(xrtDirCreateAll(".build"), "recovery fixture parent directory exists");
        FILE* Blocker=fopen(".build/xwork-retained-checkpoint","wb");if(Blocker){fputs("blocker",Blocker);fclose(Blocker);}
        free(Agent->sSessionPath);Agent->sSessionPath=test_strdup(".build/xwork-retained-checkpoint/session.json");
        Agent->bAutoSaveSession=true;recovery_repair_storage=true;
        CHECK(Blocker&&xwork__save(Agent,&Error)&&!recovery_repair_storage,
            "checkpoint retries only its failed save after storage becomes available");
        Agent->bAutoSaveSession=false;(void)xrtDirRemoveAll(".build/xwork-retained-checkpoint");
        unsigned NoticesBefore=recovery_notices;
        CHECK(xrtMutexLock(Agent->pCallbackLock)&&xworkAgentWaitRecovery(Agent,"callback_quiet",&Error,1)&&
            recovery_notices==NoticesBefore,"serialized callback recovery never reenters its own event lock");
        (void)xrtMutexUnlock(Agent->pCallbackLock);
        recovery_needs_change=true;recovery_probes=0;
        CHECK(xwork__recover(Agent,"context",&Error,1,true)&&recovery_probes==2,"condition wait probes without replaying the failed operation");
        recovery_needs_change=false;
        xwork_tool_definition Tool={0};Tool.sName="effect_then_oom";Tool.sDescription="Local OOM fixture";Tool.sParametersJson="{\"type\":\"object\"}";
        Tool.uEffects=XWORK_TOOL_EFFECT_READ_ONLY;Tool.OnExecute=recovery_oom_tool;
        CHECK(xworkAgentRegisterTool(Agent,&Tool,&Error),"OOM fixture registered");
        Agent->OnAcquireModel = acquire_recovery_model;recovery_tool_effects=recovery_model_calls=0;
        xwork_run_result Run={0};
        CHECK(xworkAgentRun(Agent,"Exercise a completed tool followed by OOM.",&Run,&Error)==XWORK_RESULT_OK&&
            recovery_tool_effects==1&&recovery_model_calls==2&&Run.uToolCalls==1,
            "resource recovery never repeats an already invoked effectful tool");
        xworkRunResultUnit(&Run);
        xrtCancelRequest(Cancel);
        CHECK(!xwork__recover(Agent,"resource",&Error,2,true),"cancelled recovery never retries");
        xworkAgentDestroy(Agent);
    }
    xrtCancelDestroy(Cancel);xllmSessionDestroy(Session);
}

typedef struct context_recovery_mock {
    unsigned normal, summaries, status;
    uint64_t largest_summary, smallest_summary, last_rejected;
    bool reject_normal, reject_summary, segments, fail_second;
} context_recovery_mock;

static xllm_result context_recovery_complete(void *data, const xllm_request *request,
    const xllm_stream_callbacks *callbacks, xllm_response **response, xllm_error *error)
{
    context_recovery_mock *mock=data;
    bool summary=request_has_text(request,"Create a precise continuation summary");
    uint64_t tokens=0u;
    for(size_t i=0;i<request->iMessageCount;++i) tokens+=xllmEstimateMessageTokens(&request->pMessages[i]);
    if(summary)
    {
        ++mock->summaries;
        if(tokens>mock->largest_summary)mock->largest_summary=tokens;
        if(!mock->smallest_summary||tokens<mock->smallest_summary)mock->smallest_summary=tokens;
        CHECK(tokens+xllmEstimateToolTokens(request)<=13876u,"complete summary respects input budget with tool definitions");
        if(mock->segments) {
            if(mock->fail_second && mock->summaries==2u) {
                xllmErrorInit(error);
                error->eCode=XLLM_ERROR_INCOMPLETE_RESPONSE;
                return XLLM_RESULT_ERROR;
            }
            return style_summary_complete(NULL,request,callbacks,response,error);
        }
        if(tokens<=2500u && !mock->reject_summary) return style_summary_complete(NULL,request,callbacks,response,error);
        CHECK(!mock->last_rejected || tokens<mock->last_rejected,"each rejected summary is rebuilt with a strictly smaller input");
        mock->last_rejected=tokens;
    }
    else if((++mock->normal>1u || mock->segments) && !mock->reject_normal)
    { *response=mock_response("Completed after safe context recovery.",0u);return *response?XLLM_RESULT_OK:XLLM_RESULT_ERROR; }
    xllmErrorInit(error);error->eCode=XLLM_ERROR_UPSTREAM;error->iHttpStatus=mock->status;
    snprintf(error->sProviderCode,sizeof(error->sProviderCode),"%s",mock->status==413?"request_too_large":"1261");
    return XLLM_RESULT_ERROR;
}

typedef struct overlap_fixture {
    xmutex *lock;
    bool model,tool,overlapped,reject,saw_result;
    unsigned calls,reads,summaries;
} overlap_fixture;

static void overlap_barrier(overlap_fixture *f, bool model)
{
    for (int i=0;i<500;i++) {
        xrtMutexLock(f->lock);
        if (model) f->model=true; else f->tool=true;
        bool both=f->model && f->tool;
        if (both && !i) f->overlapped=true;
        xrtMutexUnlock(f->lock);
        if (both) return;
        xrtSleep(2);
    }
    xrtMutexLock(f->lock);
    if (model) f->model=false; else f->tool=false;
    xrtMutexUnlock(f->lock);
}

static xwork_result overlap_read(void *data,const xwork_tool_context *ctx,const char *args,
                                 xwork_tool_output *out,xwork_error *error)
{
    overlap_fixture *f=data;
    (void)ctx;(void)args;(void)error;
    ++f->reads;
    overlap_barrier(f,false);
    return xworkToolOutputSet(out,true,"preserve-this-read") ? XWORK_RESULT_OK : XWORK_RESULT_ERROR;
}

static xllm_result overlap_model(void *data,const xllm_request *request,const xllm_stream_callbacks *callbacks,
                                  xllm_response **response,xllm_error *error)
{
    overlap_fixture *f=data;
    if (request_has_text(request,"Create a precise continuation summary")) {
        ++f->summaries;
        overlap_barrier(f,true);
        if (!f->reject) return style_summary_complete(NULL,request,callbacks,response,error);
        *response=mock_response("invalid",0);
    } else if (++f->calls==1) {
        *response=mock_response("",1);
        if (!*response || !mock_set_call(*response,0,"read-1","overlap_read","{}")) return XLLM_RESULT_ERROR;
        (*response)->tUsage.uInputTokens=13200;
    } else {
        f->saw_result=request_has_text(request,"preserve-this-read");
        *response=mock_response("Done. The read is complete.",0);
    }
    return *response ? XLLM_RESULT_OK : XLLM_RESULT_ERROR;
}

static void test_async_checkpoint(void)
{
    for (unsigned reject=0;reject<2;++reject) {
        xllm_session_config c;xllmSessionConfigInit(&c);
        c.uContextWindowTokens=c.uMaxInputTokens=15000;
        c.uMaxOutputTokens=c.uOutputReserveTokens=1024;
        c.uSafetyReserveTokens=100;c.uKeepRecentTokens=1000;c.uRecentTurnsToKeep=1;
        xllm_session *s=xllmSessionCreate(&c,NULL);
        char text[2501];memset(text,'x',2500);text[2500]=0;
        for (int i=0;i<5;++i) {
            uint64_t turn=xllmSessionBeginTurn(s);
            CHECK(xllmSessionAddText(s,turn,XLLM_ROLE_USER,text,0) &&
                xllmSessionAddText(s,turn,XLLM_ROLE_ASSISTANT,text,0),"seed overlap test");
        }
        overlap_fixture f={0};f.reject=reject!=0;f.lock=xrtMutexCreate();
        xwork_agent_config a;xworkAgentConfigInit(&a);
        a.pSession=s;a.sModel="mock-model";a.sWorkspaceRoot=".";a.bAutoSaveSession=false;
        a.OnAcquireModel=acquire_overlap_model;a.pModelUserData=&f;a.bAsyncCompaction=true;
        xwork_error e;xwork_agent *agent=xworkAgentCreate(&a,&e);xwork_run_result run={0};
        xwork_tool_definition tool={0};tool.sName="overlap_read";tool.sDescription="Read fixture";
        tool.sParametersJson="{\"type\":\"object\"}";tool.uEffects=XWORK_TOOL_EFFECT_READ;
        tool.OnExecute=overlap_read;tool.pUserData=&f;
        CHECK(agent && xworkAgentRegisterTool(agent,&tool,&e) &&
            xworkAgentRun(agent,"Read the fixture.",&run,&e)==XWORK_RESULT_OK,"async turn completes");
        CHECK(f.overlapped && f.calls==2 && f.reads==1 && f.summaries==1 && f.saw_result &&
            run.uCompactions==1-reject,"summary and read overlap, preserve one result on success and rejection");
        xworkRunResultUnit(&run);xworkAgentDestroy(agent);xllmSessionDestroy(s);
        xrtMutexDestroy(f.lock);
    }
}

static void test_segmented_prefix_target(void)
{
    for(unsigned mode=0;mode<3;++mode) {
        xllm_session_config c;xllmSessionConfigInit(&c);
        c.uContextWindowTokens=c.uMaxInputTokens=15000u;
        c.uOutputReserveTokens=c.uMaxOutputTokens=c.uSummaryMaxTokens=1024u;
        c.uSafetyReserveTokens=100u;c.uKeepRecentTokens=1000u;
        xllm_error me;
        xllm_session *s=xllmSessionCreate(&c,&me);
        char history[2501];memset(history,'x',2500);history[2500]=0;
        for(int i=0;i<(mode==2?13:17);++i) {
            uint64_t turn=xllmSessionBeginTurn(s);
            CHECK(xllmSessionAddText(s,turn,XLLM_ROLE_USER,history,0u) &&
                xllmSessionAddText(s,turn,XLLM_ROLE_ASSISTANT,history,0u),"seed segment");
        }
        context_recovery_mock mock={0};mock.segments=true;mock.fail_second=mode==1;
        xwork_agent_config a;xworkAgentConfigInit(&a);
        a.pSession=s;a.sModel="mock-model";a.sWorkspaceRoot=".";a.uModelRetries=0;
        a.OnAcquireModel=acquire_context_recovery_complete;a.pModelUserData=&mock;a.bAutoSaveSession=false;
        xwork_error e;xwork_agent *agent=xworkAgentCreate(&a,&e);xwork_run_result run={0};
        xwork_result result=agent?xworkAgentRun(agent,"Continue.",&run,&e):XWORK_RESULT_ERROR;
        CHECK(result==XWORK_RESULT_OK && mock.normal==1 && mock.summaries==(mode==2?1u:2u) && run.uCompactions==(mode?1u:2u),
            "continue above half budget, skip a small tail, survive a failed optional segment");
        xworkRunResultUnit(&run);xworkAgentDestroy(agent);xllmSessionDestroy(s);
    }
}

static void test_context_rejection_recovery(void)
{
    for(unsigned mode=0u;mode<2u;++mode)
    {
        xllm_session_config c;xllmSessionConfigInit(&c);
        c.uContextWindowTokens=c.uMaxInputTokens=15000u;c.uOutputReserveTokens=c.uMaxOutputTokens=c.uSummaryMaxTokens=1024u;
        c.uSafetyReserveTokens=100u;c.uKeepRecentTokens=1000u;
        xllm_error model_error;xllm_session *s=xllmSessionCreate(&c,&model_error);
        CHECK(s!=NULL,"context rejection fixture creates session");if(!s)continue;
        char history[2501];memset(history,'x',2500);history[2500]=0;
        for(int i=0;i<8;++i){uint64_t turn=xllmSessionBeginTurn(s);
            CHECK(xllmSessionAddText(s,turn,XLLM_ROLE_USER,history,0u)&&xllmSessionAddText(s,turn,XLLM_ROLE_ASSISTANT,history,0u),"context recovery seeds completed history");}
        context_recovery_mock mock={0};mock.status=mode?413u:400u;
        xwork_agent_config a;xworkAgentConfigInit(&a);a.pSession=s;a.sModel="mock-model";a.sWorkspaceRoot=".";
        a.OnAcquireModel = acquire_context_recovery_complete;a.pModelUserData=&mock;a.bAutoSaveSession=false;a.uCompactionQualityRetries=10u;
        xwork_error e;xwork_agent *agent=xworkAgentCreate(&a,&e);xwork_run_result run={0};
        CHECK(agent && xworkAgentRun(agent,"Continue without losing completed work.",&run,&e)==XWORK_RESULT_OK,
            "context/413 rejection compacts and resumes automatically");
        CHECK(mock.normal==2u && mock.summaries>1u && mock.smallest_summary<=2500u &&
            mock.smallest_summary<mock.largest_summary && run.uCompactions>0u,
            "summary rejection shrinks safe prefix instead of waiting or resending oversized body");
        xworkRunResultUnit(&run);xworkAgentDestroy(agent);xllmSessionDestroy(s);
    }
}

static xwork_result context_limit_policy(void *data,xwork_agent_extension_context *context,xwork_error *error)
{
    (void)error;
    if(context->ePhase==XWORK_AGENT_EXTENSION_RECOVERY)
    {
        *(unsigned*)data = context->uRecoveryAttempt;
        CHECK(!context->bRecoverySafe, "exhausted retry budget is terminal for the host");
        context->bRecoveryHandled = true;
        return XWORK_RESULT_OK;
    }
    return XWORK_RESULT_OK;
}

static void test_context_recovery_retry_budget(void)
{
    for(unsigned mode=0;mode<2;++mode)
    {
        xllm_session_config c;xllmSessionConfigInit(&c);xllm_error model_error;
        xllm_session *s=xllmSessionCreate(&c,&model_error);CHECK(s!=NULL,"retry-budget session creates");if(!s)continue;
        uint64_t turn=xllmSessionBeginTurn(s);
        char original[3001]; memset(original,'a',3000); original[3000]=0;
        CHECK(xllmSessionAddText(s,turn,XLLM_ROLE_USER,mode ? "completed old request" : original,0u)&&
            xllmSessionAddText(s,turn,XLLM_ROLE_ASSISTANT,"completed old answer",0u),"retry-budget safe history exists");
        if(mode)
        {
            char history[3001];memset(history,'x',3000);history[3000]=0;
            for(int i=0;i<2;++i){turn=xllmSessionBeginTurn(s);
                CHECK(xllmSessionAddText(s,turn,XLLM_ROLE_USER,history,0u)&&xllmSessionAddText(s,turn,XLLM_ROLE_ASSISTANT,history,0u),
                    "summary retry has more than one safe budgeted prefix");}
        }
        context_recovery_mock mock={0};mock.status=400u;mock.reject_normal=true;mock.reject_summary=mode!=0;
        unsigned attempt=0;xwork_agent_config a;xworkAgentConfigInit(&a);a.pSession=s;a.sModel="mock-model";a.sWorkspaceRoot=".";
        a.OnAcquireModel = acquire_context_recovery_complete;a.pModelUserData=&mock;a.bAutoSaveSession=false;a.uCompactionQualityRetries=1u;
        a.OnExtension=context_limit_policy;a.pExtensionUserData=&attempt;a.OnOwnerRetain=recovery_owner_retain;a.OnOwnerRelease=recovery_owner_release;
        xwork_error e;xwork_agent *agent=xworkAgentCreate(&a,&e);xwork_run_result run={0};
        CHECK(agent&&xworkAgentRun(agent,"new request",&run,&e)==XWORK_RESULT_ERROR && attempt==2u,
            "one configured retry reaches recovery policy after exactly two rejected attempts");
        CHECK(mode?(mock.normal==1u&&mock.summaries==2u):(mock.normal==2u&&mock.summaries==1u),
            "main and summary retries both obey the same configured recovery budget");
        xworkRunResultUnit(&run);xworkAgentDestroy(agent);xllmSessionDestroy(s);
    }
}

static xllm_result no_safe_history_complete(void *pData, const xllm_request *pRequest,
    const xllm_stream_callbacks *pCallbacks, xllm_response **ppResponse, xllm_error *pError)
{
    (void)pRequest; (void)pCallbacks; (void)pError;
    ++*(unsigned *)pData;
    *ppResponse = mock_response("Accepted the current request.", 0u);
    return *ppResponse ? XLLM_RESULT_OK : XLLM_RESULT_ERROR;
}

static void test_compaction_without_safe_history(void)
{
    char sInput[14001];
    memset(sInput, 'x', sizeof(sInput) - 1u);
    sInput[sizeof(sInput) - 1u] = '\0';
    for (unsigned i = 0; i < 4u; ++i)
    {
        xllm_session_config tSessionConfig;
        xllmSessionConfigInit(&tSessionConfig);
        tSessionConfig.uContextWindowTokens = tSessionConfig.uMaxInputTokens = i == 3u ? 1800u : i ? 4200u : 3800u;
        tSessionConfig.uOutputReserveTokens = tSessionConfig.uMaxOutputTokens = 512u;
        tSessionConfig.uSafetyReserveTokens = 64u;
        xllm_session *pSession = xllmSessionCreate(&tSessionConfig, NULL);
        CHECK(pSession != NULL, "no-safe-prefix fixture creates session");
        if (!pSession)
            continue;
        unsigned uRecoveries = 0u;
        unsigned uModelCalls = 0u;
        xwork_agent_config tAgentConfig;
        xworkAgentConfigInit(&tAgentConfig);
        tAgentConfig.pSession = pSession;
        tAgentConfig.sModel = "mock-model";
        tAgentConfig.sWorkspaceRoot = ".";
        /* Compare identical soft pressure with and without the tool catalog.
         * The last case cannot fit the definitions even with empty history. */
        tAgentConfig.bRegisterBuiltinTools = i >= 2u;
        tAgentConfig.OnAcquireModel = acquire_no_safe_history_complete;
        tAgentConfig.pModelUserData = &uModelCalls;
        tAgentConfig.bAutoSaveSession = false;
        tAgentConfig.OnExtension = context_limit_policy;
        tAgentConfig.pExtensionUserData = &uRecoveries;
        tAgentConfig.OnOwnerRetain = recovery_owner_retain;
        tAgentConfig.OnOwnerRelease = recovery_owner_release;
        xwork_error tError;
        xwork_agent *pAgent = xworkAgentCreate(&tAgentConfig, &tError);
        xwork_run_result tRun = {0};
        xwork_result eResult = pAgent ? xworkAgentRun(pAgent, i == 3u ? "hi" : sInput, &tRun, &tError) : XWORK_RESULT_ERROR;
        if (i == 3u)
            CHECK(pAgent && eResult == XWORK_RESULT_ERROR && tError.eCode == XWORK_ERROR_CONTEXT &&
                !strcmp(tError.tModelError.sProviderCode, "tool_catalog_too_large") &&
                !uModelCalls && !tRun.uModelCalls && !tRun.uCompactions,
                "oversized catalog is terminal without an attempted model or summary call");
        else if (i == 1u)
            CHECK(pAgent && eResult == XWORK_RESULT_OK && uModelCalls == 1u,
                "soft pressure without compactable history still sends safe request");
        else
            CHECK(pAgent && eResult == XWORK_RESULT_ERROR && tError.eCode == XWORK_ERROR_CONTEXT &&
                strstr(tError.sMessage, "no completed history") && uModelCalls == 0u,
                "hard overflow without compactable history reports actionable error");
        CHECK(uRecoveries == 0u,
            "no safe prefix never enters a retry wait");
        xworkRunResultUnit(&tRun);
        xworkAgentDestroy(pAgent);
        xllmSessionDestroy(pSession);
    }
}

static void test_portable_skill(void)
{
    char source[] =
        "\xef\xbb\xbf---\r\nname: Diagnose\r\ndescription: >\r\n  inspect\r\n  diagnostics\r\n"
        "disable-model-invocation: true\r\narguments: [file, description]\r\n"
        "allowed-tools: Read Grep\r\nmcp:\r\n  - logs\r\npermissions: [workspace.read]\r\n"
        "scripts: [scripts/run.txt]\r\n---\r\n"
        "$file|$description|$ARGUMENTS[1]|\\$file|" "\x24{SKILL_DIR}" "|$(touch never)|!echo";
    const char *invalid[] = {
        "name: second", "arguments: [a,a]", "arguments: [ARGUMENTS]", "arguments:\n  a: b",
        "tools: [bad(id)]", "metadata:\n  opencode/autoinvoke: 42", "hooks: [test]",
        "scripts: [scripts/../x]", "templates: [assets/x]", "assets: [assets/c:t]",
        "tools: [\"read\\u0000hidden\"]", "user-invocable: yes", "description: *alias",
        "disable-model-invocation: [false]", "tools: [read]\nallowed-tools: write"
    };
    xwork_error e;
    xwork_skill_info info;
    xwork_skill_document *doc = xworkSkillParse(source, sizeof(source)-1u, &e);
    if (!doc) fprintf(stderr, "Skill parse: %s\n", e.sMessage);
    size_t header = (size_t)(strstr(source, "$file|") - source);
    CHECK(xworkSkillHeaderBytes(source, header-2, false) == 0 &&
          xworkSkillHeaderBytes(source, header-2, true) == header-2 &&
          xworkSkillHeaderBytes(source, sizeof(source)-1, true) == header &&
          xworkSkillHeaderBytes(source, header, false) == header,
          "Skill header pages cannot mistake a partial closing delimiter for EOF");
    memset(source, '!', sizeof(source));
    CHECK(doc && xworkSkillInfo(doc, &info) && !strcmp(info.Name, "Diagnose") &&
          !strcmp(info.Description, "inspect diagnostics") && !info.AutoInvoke && info.UserInvocable &&
          !info.AutoResources && info.Scripts.Count == 1 && info.Tools.Count == 2 &&
          info.Mcp.Count == 1 && info.Permissions.Count == 1 && strlen(info.Digest) == 64,
          "immutable Skill metadata survives release of the source buffer");
    char *body = doc ? xwork__skill_invoke_document(doc, "/root dir", "\"a b\" $file", &e) : NULL;
    CHECK(body && !strcmp(body, "a b|$file|$file|$file|/root dir|$(touch never)|!echo"),
          "Skill parameters expand once, without command or recursive substitution");
    xrtFree(body);
    xworkSkillDestroy(doc);
    for (size_t i = 0; i < sizeof(invalid)/sizeof(*invalid); ++i) {
        char text[512];
        snprintf(text, sizeof(text), "---\nname: n\ndescription: d\n%s\n---\nworkflow", invalid[i]);
        doc = xworkSkillParse(text, strlen(text), &e);
        if (doc) fprintf(stderr, "unexpected Skill metadata: %s\n", invalid[i]);
        CHECK(!doc && e.eCode != XWORK_ERROR_NONE &&
              (strncmp(invalid[i], "arguments:", 10) || strstr(e.sMessage, "arguments")),
              "unsafe or ambiguous Skill header identifies invalid arguments");
        xworkSkillDestroy(doc);
    }
    CHECK(xworkSkillResourcePathValid("references/build.md") &&
          !xworkSkillResourcePathValid("CON.txt") && !xworkSkillResourcePathValid("../secrets") &&
          !xworkSkillResourcePathValid("//host/file") && !xworkSkillResourcePathValid("a\\b") &&
          !xworkSkillResourcePathValid("refs//note") && !xworkSkillResourcePathValid("refs/.. /test"),
          "Skill resource paths are confined before calling the storage provider");
}

typedef struct skill_policy {
    bool revoked, no_mcp, revoke_on_read;
    size_t reads;
} skill_policy;

static bool skill_allow(void *data, const xwork_skill_selection *selection,
                        xwork_skill_requirement requirement, const char *name)
{
    skill_policy *policy = data;
    if (policy->revoked || !strcmp(selection->Origin, "untrusted")) return false;
    if (requirement == XWORK_SKILL_REQUIRE_MCP) return !policy->no_mcp && !strcmp(name, "logs");
    if (requirement == XWORK_SKILL_REQUIRE_TOOL) return !strcmp(name, "read");
    if (requirement == XWORK_SKILL_REQUIRE_PERMISSION) return !strcmp(name, "workspace.read");
    return true;
}

static bool skill_read(void *data, const xwork_skill_selection *selection, const char *path,
                       size_t limit, void **buffer, size_t *bytes)
{
    skill_policy *policy = data;
    ++policy->reads;
    if (strcmp(selection->Id, "inspect") || strcmp(path, "assets/info") || limit < 4) return false;
    *bytes = 4;
    *buffer = xrtMalloc(*bytes);
    if (*buffer) memcpy(*buffer, "a\0bc", *bytes);
    if (policy->revoke_on_read) policy->revoked = true;
    return *buffer != NULL;
}

static void test_skill_catalog(void)
{
    const char old[] = "---\nname: check\ndescription: diagnostics\nuser-invocable: false\n---\nold";
    const char updated[] = "---\nname: inspect\ndescription: diagnostics\ndisable-model-invocation: true\n"
        "tools: [read]\nmcp: [logs]\npermissions: [workspace.read]\nassets: [assets/info]\n---\nversion 2 $0";
    xwork_skill_source sources[] = {
        {"inspect", "trusted", "old", old, sizeof(old)-1, 0},
        {"public", "trusted", "", old, sizeof(old)-1, 0},
        {"inspect", "project", "p", updated, sizeof(updated)-1, 1},
        {"inspect", "other", "o", old, sizeof(old)-1, 1},
        {"hidden", "trusted", "", old, sizeof(old)-1, 0},
        {"hidden", "untrusted", "", old, sizeof(old)-1, 2}
    };
    xwork_error error;
    skill_policy policy = {0};
    xwork_skill_access access = {&policy, skill_allow, skill_read, false};
    xwork_skill_selection item = {0};
    size_t cursor = 0;
    xwork_skill_catalog *catalog = xworkSkillCatalogCreate(sources, 6u, &error);
    CHECK(catalog && xworkSkillSearch(catalog, &access, "diagnostics", &cursor, &item, 1) == 1 &&
          !strcmp(item.Id, "public") && !xworkSkillSearch(catalog, &access, NULL, &cursor, &item, 1),
          "model discovery hides manual and denied sources without falling back to shadows");
    cursor = 0;
    access.UserSelected = true;
    CHECK(xworkSkillSearch(catalog, &access, NULL, &cursor, &item, 1) == 1 && !strcmp(item.Id, "inspect") &&
          !strcmp(item.Origin, "project") && !xworkSkillSearch(catalog, &access, NULL, &cursor, &item, 1),
          "user discovery respects user-invocable, host priority, and stable tie order");
    const char *version = item.Info.Digest;
    sources[2].Text = old;
    sources[2].Bytes = sizeof(old)-1;
    xwork_skill_catalog *next = xworkSkillCatalogCreate(sources, 6, &error);
    char *body = xworkSkillInvoke(catalog, &access, "inspect", version, "before", &error);
    CHECK(body && !strcmp(body, "version 2 before"), "active selection pins its original Skill version");
    xrtFree(body);
    access.UserSelected = false;
    CHECK(next && !xworkSkillInvoke(next, &access, "inspect", version, "after", &error) &&
          !xworkSkillInvoke(catalog, &access, "inspect", version, "", &error),
          "new source cannot fulfill a stale selection and model cannot invoke manual Skill");
    access.UserSelected = true;
    policy.no_mcp = true;
    CHECK(!xworkSkillInvoke(catalog, &access, "inspect", version, "", &error) && error.eCode == XWORK_ERROR_POLICY,
          "missing MCP dependency denies already discovered Skill");
    policy.no_mcp = false;
    void *buffer = NULL;
    size_t bytes = 0;
    CHECK(!xworkSkillRead(catalog, &access, "inspect", version, "../secret", 8, &buffer, &bytes, &error) &&
          !xworkSkillRead(catalog, &access, "inspect", version, "assets/other", 8, &buffer, &bytes, &error) &&
          policy.reads == 0, "unlisted and escaping resources never reach host storage");
    CHECK(xworkSkillRead(catalog, &access, "inspect", version, "assets/info", 8, &buffer, &bytes, &error) &&
          bytes == 4 && !memcmp(buffer, "a\0bc", bytes), "binary Skill resource is read without executing it");
    xrtFree(buffer);
    policy.revoke_on_read = true;
    CHECK(!xworkSkillRead(catalog, &access, "inspect", version, "assets/info", 8, &buffer, &bytes, &error) &&
          !buffer && !bytes && error.eCode == XWORK_ERROR_POLICY && policy.reads == 2 &&
          !xworkSkillInvoke(catalog, &access, "inspect", version, "", &error),
          "revocation during storage access suppresses resource delivery and later invocation");
    xworkSkillCatalogDestroy(next);
    xworkSkillCatalogDestroy(catalog);
}

#include "continuity_cases.h"

int main(int argc, char** argv)
{
    if (argc >= 2 && !strcmp(argv[1], "--continuity")) return continuity_main(argc,argv);
    if ( argc == 2 && strcmp(argv[1], "--mcp-test-server") == 0 ) {
        return run_mcp_test_server();
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    g_sSelfPath = argc > 0 ? argv[0] : NULL;
    printf("xwork agent tests\n");
    test_host_recovery();
    test_segmented_prefix_target();
    test_context_rejection_recovery();
    test_portable_skill();
    test_skill_catalog();
    test_context_recovery_retry_budget();
    test_async_checkpoint();
    test_compaction_without_safe_history();
    test_path_boundaries();
    test_process_text_normalization();
    test_finish_policy();
    test_progress_guard();
    test_stream_restart();
    test_agent_context_deadline();
    test_command_context_deadline();
    test_output_preview_limits();
    test_edit_eol_write();
    test_task_system();
    test_image_passthrough();
    test_subagent_delegation();
    test_executor_bind();
    test_readonly_subagent();
    test_agent_loop();
    test_compaction_styles();
    test_agent_tool_chain();
    test_run_window_and_durable_recovery();
    test_write_delivery();
    test_report_delivery();
    test_result_budget();
    test_read_references();
    test_skill_references();
    printf("xwork agent: %s (%d failures)\n", g_iFailures ? "FAIL" : "PASS", g_iFailures);
    return g_iFailures ? 1 : 0;
}
