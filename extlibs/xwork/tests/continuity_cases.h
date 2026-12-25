/* A loopback-only, multi-process probe driven by continuity.py.
 * The read decorator is test instrumentation. It delays the real built-in
 * until the exec completion event, without sleeping under a callback lock. */
typedef struct continuity_probe {
    xllm_session *session;
    bool crash;
    unsigned starts;
    unsigned tools;
} continuity_probe;

static xwork_tool_execute_fn continuity_read;

static xwork_result delayed_read(void *data, const xwork_tool_context *context,
        const char *args, xwork_tool_output *out, xwork_error *error)
{
    if (strstr(args, "seed.txt")) {
        unsigned i=0;
        while (!xrtFileExists("exec.done") && ++i < 500u) xrtSleep(10);
        if (i == 500u) return XWORK_RESULT_ERROR;
    }
    return continuity_read(data, context, args, out, error);
}

static bool continuity_decorate(xwork_agent *agent, xwork_error *error)
{
    xwork_tool_catalog *snapshot = xworkAgentToolCatalogSnapshot(agent);
    const xwork_tool_entry *read = xwork__find_tool(agent, "read");
    if (!snapshot || !read || !read->OnExecute) {
        xworkToolCatalogRelease(snapshot);
        return false;
    }
    continuity_read = read->OnExecute;
    xwork_tool_definition definition = {0};
    definition.sName = read->sName;
    definition.sDescription = read->sDescription;
    definition.sParametersJson = read->sParametersJson;
    definition.bStrict = read->bStrict;
    definition.uEffects = read->uEffects;
    definition.sSource = read->sSource;
    definition.OnExecute = delayed_read;
    definition.pUserData = read->pUserData;
    definition.OnDescribePermissions = read->OnDescribePermissions;
    definition.bParallelSafe = true;
    definition.uImplementationVersion = read->uImplementationVersion;
    bool ok = xworkAgentUnregisterTool(agent, "read", error) &&
        xworkAgentRegisterTool(agent, &definition, error);
    xworkToolCatalogRelease(snapshot);
    return ok;
}

static xwork_hook_action continuity_policy(void *data, const xwork_hook_event *event)
{
    continuity_probe *probe = data;
    if (event->ePhase != XWORK_HOOK_BEFORE_TOOL) return XWORK_HOOK_CONTINUE;
    const char *args = event->sArgumentsJson;
    if (!strcmp(event->sToolName,"read") && !strstr(args,"..") &&
        (strstr(args,"seed.txt") || strstr(args,"@results/process/") || strstr(args,"history-")))
        return XWORK_HOOK_CONTINUE;
    if (!probe->crash || strcmp(event->sToolName,"exec")) return XWORK_HOOK_DENY;
    static const char allowed[] =
#if defined(_WIN32)
        "{\"argv\":[\"cmd\",\"/d\",\"/c\",\"echo x>>once.txt & type trace.txt & echo diagnostic 1>&2 & exit /b 7\"]}";
#else
        "{\"argv\":[\"sh\",\"-c\",\"echo x >> once.txt; cat trace.txt; echo diagnostic >&2; exit 7\"]}";
#endif
    xvalue *input = xrtJsonParse(xrtStrView(args));
    char *packed = input ? xrtJsonStringify(input, false, NULL) : NULL;
    bool ok = packed && !strcmp(packed, allowed);
    xrtFree(packed);
    xrtValueRelease(input);
    return ok ? XWORK_HOOK_CONTINUE : XWORK_HOOK_DENY;
}

static bool continuity_event(void *data, const xwork_event *event)
{
    continuity_probe *probe = data;
    if (event->sText && strstr(event->sText,"sealed-fixture-")) _Exit(32);
    if (event->eKind == XWORK_EVENT_TOOL_DONE) {
        ++probe->tools;
        if (probe->crash && probe->tools == 1) {
            if (strcmp(event->sToolName, "exec") || !event->sText || !strstr(event->sText,"diagnostic") ||
                !xrtFileWriteAtomic("exec.done", (xbytesview){(const uint8 *)"1",1})) _Exit(33);
        }
    }
    if (event->eKind == XWORK_EVENT_MODEL_START) ++probe->starts;
    return true;
}

static xwork_result continuity_boundary(void *data, xwork_agent_extension_context *context, xwork_error *error)
{
    continuity_probe *probe = data;
    (void)error;
    if (context->ePhase == XWORK_AGENT_EXTENSION_CONTEXT && probe->starts == 1u && probe->crash) {
        xllm_session *session = probe->session;
        size_t n = xllmSessionEntryCount(session);
        if (n<4 || probe->tools != 2 || xllmSessionPendingToolCallCount(session) ||
            !xllmSessionFlushJournal(session, NULL)) _Exit(34);
        for (size_t i=0; i<2; ++i) {
            xllm_session_entry_view view = {.iSize=sizeof(view)};
            if (!xllmSessionEntryAt(session,n-2+i,&view) || view.pMessage->eRole != XLLM_ROLE_TOOL ||
                !view.pMessage->sContent || !view.pMessage->sToolCallId ||
                strcmp(view.pMessage->sToolCallId, i ? "exec-first" : "read-first")) _Exit(35);
            const char *text = view.pMessage->sContent;
            if ((i && strlen(text)>6144u) || !xrtFileWriteAtomic(i ? "exec.before" : "read.before",
                    (xbytesview){(const uint8 *)text,strlen(text)})) _Exit(36);
        }
        _Exit(77); /* No destructors and no final checkpoint. */
    }
    return XWORK_RESULT_OK;
}

static int continuity_compact(xllm_session *session, bool fault)
{
    xllm_error error = {0};
    xllm_session_stats before = {0}, after = {0};
    if (!xllmSessionGetStats(session, &before) || before.uCompactedThroughSequence) return 41;
    xllm_compaction *plan = xllmSessionPrepareCompaction(session, true, &error);
    if (!plan) { fprintf(stderr, "plan: %s\n", error.sMessage); return 42; }
    uint64_t through = xllmCompactionThroughSequence(plan);
    if (!through) return 43;
    bool saved = false;
    if (fault) {
        saved = xrtFileExists("journal.jsonl");
        if ((saved && rename("journal.jsonl","journal.saved")) || !xrtDirCreateAll("journal.jsonl"))
            return 44;
    }
    const char *summary =
        "## Goal\nContinue the checked build, retaining the diagnostic log for range reads.\n"
        "## Constraints & Preferences\nNever repeat the command. Preserve the file snapshot.\n"
        "## Progress\nThe seed and the diagnostic stream were collected once. History pages checked.\n"
        "## Key Decisions\nUse the immutable captured stream instead of the mutable source.\n"
        "## Next Steps\nRead the requested diagnostic page and report the marker.\n"
        "## Critical Context\nThe command exited with status 7. The workspace file was subsequently changed.\n";
    bool ok = xllmSessionCommitCompaction(session, plan, summary, &error);
    xllmCompactionDestroy(plan);
    if (fault && (!xrtDirRemove("journal.jsonl") ||
        (saved && rename("journal.saved","journal.jsonl")))) return 45;
    if (ok == fault || !xllmSessionGetStats(session,&after) ||
        after.uCompactedThroughSequence != (fault ? 0u : through) ||
        after.uWindowGeneration != before.uWindowGeneration + (fault ? 0u : 1u)) {
        fprintf(stderr,"commit: %s\n",error.sMessage);
        return 46;
    }
    if (fault && !xllmSessionGetLastPersistenceError(session,&error)) return 47;
    return 0;
}

static int continuity_main(int argc, char **argv)
{
    if (argc!=5 || !xrtFileExists("continuity.fixture") || !xrtFileExists("ws/seed.txt")) return 2;
    unsigned port = (unsigned)strtoul(argv[2],NULL,10);
    if (!port || port>65535u) return 3;
    const char *op = argv[4];
    char endpoint[64];
    snprintf(endpoint, sizeof(endpoint), "http://127.0.0.1:%u/v1",port);
    xllm_session_config sc;
    xllmSessionConfigInit(&sc);
    sc.uContextWindowTokens = 65536u;
    sc.uOutputReserveTokens = 2048u;
    sc.uSafetyReserveTokens = 1024u;
    sc.uMaxOutputTokens = 2048u;
    sc.uRecentTurnsToKeep = 1u;
    sc.uKeepRecentTokens = 2048u;
    sc.fCompactTrigger = .98;
    sc.eJournalDurability = XLLM_SESSION_DURABILITY_FLUSH;
    xllm_error detail = {0};
    continuity_probe probe = {0};
    probe.crash = !strcmp(op,"start");
    probe.session = xllmSessionRecover("snapshot.json","journal.jsonl",&sc,&detail);
    if (!probe.session) { fprintf(stderr,"recover: %s\n", detail.sMessage); return 4; }
    if (!strcmp(op,"fault") || !strcmp(op,"compact")) {
        int code = continuity_compact(probe.session,!strcmp(op,"fault"));
        xllmSessionDestroy(probe.session);
        return code;
    }
    xllm_client_config cc;
    xllmClientConfigInit(&cc);
    cc.sBaseUrl = endpoint;
    cc.eProvider = !strcmp(argv[3],"responses") ? XLLM_PROVIDER_OPENAI_RESPONSES :
        !strcmp(argv[3],"messages") ? XLLM_PROVIDER_ANTHROPIC : XLLM_PROVIDER_OPENAI_COMPAT;
    cc.sApiKey = "offline";
    cc.sModel = "fixture-local";
    xwork_error error = {0};
    xwork_agent_config config;
    xworkAgentConfigInit(&config);
    config.sSessionPath = "snapshot.json";
    config.sExecutionScope = "isolated-test";
    config.sWorkspaceRoot = "ws";
    config.pSession = probe.session;
    config.pClient = xllmClientCreate(&cc,&detail);
    config.sModel = cc.sModel;
    config.uMaxAgentTurns = 24u;
    config.uMaxParallelTools = 2u;
    config.uModelRetries = 0;
    config.ResultLimits.ProcessBytes = 6144u;
    config.ResultLimits.BatchBytes = 32768u;
    config.ProcessLimits.PreviewBytes = 6144u;
    config.ProcessLimits.CaptureBytes = 262144u;
    config.OnHook = continuity_policy;
    config.pHookUserData = &probe;
    config.OnExtension = continuity_boundary;
    config.pExtensionUserData = &probe;
    config.OnEvent = continuity_event;
    config.pEventUserData = &probe;
    xroot root = xrtRootOpen("store");
    config.pArtifactStore = xworkArtifactStoreCreate(root,&error);
    if (root) xrtRootClose(root);
    xwork_agent *agent = config.pClient && config.pArtifactStore ? xworkAgentCreate(&config,&error) : NULL;
    if (!agent || !continuity_decorate(agent,&error)) {
        fprintf(stderr,"setup: %s / %s\n",error.sMessage,detail.sMessage);
        return 5;
    }
    if (!strcmp(op,"revoke") && !xworkAgentUnregisterTool(agent,"exec",&error)) return 6;
    xwork_run_result result = {0};
    xwork_result status = !strcmp(op,"resume") ? xworkAgentResume(agent,&result,&error) :
        xworkAgentRun(agent,probe.crash ? "Inspect the seed and run the isolated test." : op,&result,&error);
    if (!strcmp(op,"extend")) {
        const xllm_session_stats *stats=&result.tFinalSessionStats;
        if (!stats->uInputBudgetTokens || stats->uDemandTokens*4u <= stats->uInputBudgetTokens*3u ||
            stats->uDemandTokens >= stats->uCompactThresholdTokens || stats->uCompactionCount) {
            fprintf(stderr,"pressure: demand=%llu budget=%llu trigger=%llu\n",
                (unsigned long long)stats->uDemandTokens, (unsigned long long)stats->uInputBudgetTokens,
                (unsigned long long)stats->uCompactThresholdTokens);
            return 8;
        }
    }
    if (status != XWORK_RESULT_OK || result.uCompactions) {
        fprintf(stderr,"run: %d %s / %s\n",(int)status,error.sMessage,error.tModelError.sMessage);
        return 7;
    }
    xworkRunResultUnit(&result);
    xworkAgentDestroy(agent);
    xworkArtifactStoreRelease(config.pArtifactStore);
    xllmClientDestroy(config.pClient);
    xllmSessionDestroy(probe.session);
    return 0;
}
