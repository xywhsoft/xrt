static void test_result_budget(void)
{
    static const char Base[] = "tests/tmp_xwork_budget";
    static const char Workspace[] = "tests/tmp_xwork_budget/ws";
    static const char Storage[] = "tests/tmp_xwork_budget/store";
    const size_t RawSize = 128u * 1024u;
    uint8 *Log = (uint8 *)malloc(RawSize);
    xwork_agent_config Config;
    xwork_agent *Agent;
    xllm_session_config Setup;
    xwork_error Error;
    xwork_tool_batch_plan *Plan;
    xwork_executor_ctx Context = {0};
    xllm_tool_call Calls[2] = {0};
    xwork_tool_batch_output Results[2] = {0};
    xroot Root;
    xllm_response Response = {0};
    xvalue *Envelope = NULL;
    const char *Json, *Locator;
    xfile File;
    uint64_t Size;
    size_t Read = 0;
    char Last[8];
    if (!Log)
        return;
    (void)xrtDirRemoveAll(Base);
    memset(Log, '"', RawSize);
    memcpy(Log + RawSize - 8u, "log tail", 8u);
    CHECK(xrtDirCreateAll(Workspace) && xrtDirCreateAll(Storage) &&
          xrtFileWriteAtomic("tests/tmp_xwork_budget/ws/log.txt", (xbytesview){Log, RawSize}) &&
          xrtFileWriteAtomic("tests/tmp_xwork_budget/ws/input.txt",
                             (xbytesview){(const uint8 *)"read me", 7u}),
          "first-result budget fixture prepared");
    free(Log);
    xllmSessionConfigInit(&Setup);
    xworkAgentConfigInit(&Config);
    Root = xrtRootOpen(Storage);
    Config.pArtifactStore = xworkArtifactStoreCreate(Root, &Error);
    if (Root) (void)xrtRootClose(Root);
    Config.pSession = xllmSessionCreate(&Setup, NULL);
    Config.sWorkspaceRoot = Workspace;
    Config.ResultLimits.ProcessBytes = 6144u;
    Config.ResultLimits.BatchBytes = 12289u;
    Config.ProcessLimits.PreviewBytes = 64u * 1024u;
    Config.ProcessLimits.CaptureBytes = 512u * 1024u;
    Config.uMaxParallelTools = 2u;
    Agent = xworkAgentCreate(&Config, &Error);
    CHECK(Agent && Config.pArtifactStore, "typed budget agent has a persistent store");
    if (!Agent)
        goto done;
    Calls[0].sId = "budget-read";
    Calls[0].sName = "read";
    Calls[0].sArgumentsJson = "{\"path\":\"input.txt\"}";
    Calls[1].sId = "budget-exec";
    Calls[1].sName = "exec";
#if defined(_WIN32)
    Calls[1].sArgumentsJson =
        "{\"argv\":[\"cmd\",\"/d\",\"/c\",\"type log.txt & echo diagnostic 1>&2 & exit /b 7\"]}";
#else
    Calls[1].sArgumentsJson =
        "{\"argv\":[\"sh\",\"-c\",\"cat log.txt; echo diagnostic >&2; exit 7\"]}";
#endif
    Response.pToolCalls = Calls;
    Response.iToolCallCount = 2u;
    Context.uTurn = xllmSessionBeginTurn(Config.pSession);
    Context.uDeadline = XLLM_DEADLINE_NEVER;
    CHECK(xllmSessionAddText(Config.pSession, Context.uTurn, XLLM_ROLE_USER, "test budget", 0u) &&
          xllmSessionAddAssistantResponse(Config.pSession, Context.uTurn, &Response),
          "ledger accepts a read and process batch");
    Plan = xworkAgentPlanToolBatch(Agent, Calls, 2u, &Context, &Error);
    CHECK(Plan && Plan->pEntries[0].tContext.iInlineBytes + strlen("status: success\ntool: read\n") == 6145u &&
          Plan->pEntries[1].tContext.iInlineBytes + strlen("status: success\ntool: exec\n") == 6144u,
          "planning assigns the odd byte by model order and reserves both envelopes");
    xworkToolBatchPlanRelease(Plan);
    CHECK(xwork__execute_tool_batch(Agent, Calls, 2u, &Context, Results, &Error) &&
          Results[0].bSuccess && Results[0].sContent && strstr(Results[0].sContent, "read me") &&
          strstr(Results[0].sContent, "eof=true") && !Results[1].bSuccess && Results[1].sContent &&
          strlen(Results[1].sContent) <= 6144u &&
          strlen(Results[0].sContent) + strlen(Results[1].sContent) <= 12289u,
          "read remains complete and the failed process fits its share on the first delivery");
    Json = Results[1].sContent ? strchr(Results[1].sContent, '{') : NULL;
    if (Json)
        Envelope = xrtJsonParse(xrtStrView(Json));
    Locator = xwork__json_text(xwork__json_get(Envelope, "stdout"), "path");
    CHECK(Envelope && Json && strstr(Json, "\"exit_code\":7") && strstr(Json, "diagnostic") &&
          Locator && !strncmp(Locator, "@results/process/", 17u) && !strstr(Json, "native_path"),
          "escaped stdout preserves structured exit, diagnostic and a scoped read locator");
    File = Locator ? xwork__result_file_open(Agent, Locator) : NULL;
    CHECK(File && xrtFileSize(File, &Size) && Size == RawSize &&
          xrtReadAtFull(File, Size - sizeof(Last), Last, sizeof(Last), &Read) &&
          Read == sizeof(Last) && !memcmp(Last, "log tail", sizeof(Last)),
          "all 128 KiB of raw process output are available by range");
    if (File) (void)xrtClose(File);
    CHECK(Results[1].tSource.iAssetCount >= 1u && Locator &&
          !strcmp(Results[1].tSource.tAssets[0].sKey, Locator + 9u) &&
          Results[1].tSource.tAssets[0].uBytes == RawSize &&
          strlen(Results[1].tSource.tAssets[0].sSha256) == 64u,
          "the ledger receives the exact process original independently of preview text");
    Root = xrtRootOpen(Storage);
    CHECK(Root && !xworkProcessOutputCollect(Root, 1u, 0),
          "retained output counts against quota and cannot be evicted");
    if (Root) (void)xrtRootClose(Root);
    File = Locator ? xwork__result_file_open(Agent, Locator) : NULL;
    CHECK(File && xrtFileSize(File, &Size) && Size == RawSize,
          "quota pressure does not invalidate a finalized process locator");
    if (File) (void)xrtClose(File);
    Agent->ResultLimits.BatchBytes = 16u;
    Plan = xworkAgentPlanToolBatch(Agent, Calls, 2u, &Context, &Error);
    CHECK(!Plan && Error.eCode == XWORK_ERROR_LIMIT,
          "unrepresentable result envelopes reject the whole batch before dispatch");
    xworkToolBatchPlanRelease(Plan);
done:
    xrtValueRelease(Envelope);
    xwork__tool_batch_outputs_unit(Results, 2u);
    xworkAgentDestroy(Agent);
    xllmSessionDestroy(Config.pSession);
    xworkArtifactStoreRelease(Config.pArtifactStore);
    (void)xrtDirRemoveAll(Base);
}
