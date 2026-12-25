static xwork_result test_skill_body(void *Data, const xwork_tool_context *Context,
                                     const char *Args, xwork_tool_result_writer *Writer, xwork_error *Error)
{
    (void)Context;
    (void)Error;
    ++*(int *)Data;
    return xworkToolResultWriterSetSuccess(Writer, true) &&
        xworkToolResultWriterWriteText(Writer, "FULL_SKILL_BODY: Read the source before editing. "
            "Test the fix on both platforms. Document any untested assumptions and avoid "
            "publishing externally without the user's permission.") &&
        xworkToolResultWriterMarkSkill(Writer, "inspection", Args)
        ? XWORK_RESULT_OK : XWORK_RESULT_ERROR;
}

static void test_skill_references(void)
{
    xllm_session_config Setup;
    xwork_agent_config Config;
    xwork_error Error;
    xllmSessionConfigInit(&Setup);
    xworkAgentConfigInit(&Config);
    Config.pSession = xllmSessionCreate(&Setup, NULL);
    Config.sWorkspaceRoot = ".";
    Config.uMaxParallelTools = 4;
    xwork_agent *Agent = xworkAgentCreate(&Config, &Error);
    int Count = 0;
    xwork_tool_definition Tool = {0};
    Tool.sName = "load_guidance";
    Tool.sSource = "host.skills";
    Tool.sDescription = "Read authorized instructions";
    Tool.sParametersJson = "{\"type\":\"object\"}";
    Tool.OnExecuteV2 = test_skill_body;
    Tool.pUserData = &Count;
    Tool.uEffects = XWORK_TOOL_EFFECT_READ;
    Tool.bParallelSafe = true;
    Tool.sSerialGroup = "skills";
    bool Ok = Agent && xworkAgentRegisterTool(Agent, &Tool, &Error);
    uint64_t First = 0;
    for (unsigned Step = 0; Ok && Step < 2u; ++Step) {
        xllm_tool_call Calls[3] = {{0}};
        xwork_tool_batch_output Results[3] = {0};
        xllm_response Response = {0};
        xwork_executor_ctx Batch = {0};
        Batch.uTurn = xllmSessionBeginTurn(Config.pSession);
        Batch.uDeadline = XLLM_DEADLINE_NEVER;
        for (unsigned i = 0; i < 3; ++i) {
            Calls[i].sId = i == 0 ? "one" : i == 1 ? "two" : "three";
            Calls[i].sName = "load_guidance";
            Calls[i].sArgumentsJson = i == 2 ? "{\"arg\":1}" : "{}";
        }
        Response.pToolCalls = Calls;
        Response.iToolCallCount = 3;
        Ok = xllmSessionAddText(Config.pSession, Batch.uTurn, XLLM_ROLE_USER, "inspect", 0u) &&
            xllmSessionAddAssistantResponse(Config.pSession, Batch.uTurn, &Response) &&
            xwork__execute_tool_batch(Agent, Calls, 3, &Batch, Results, &Error);
        if (!Step) First = xllmSessionLastSequence(Config.pSession) + 1u;
        for (unsigned i = 0; Ok && i < 3; ++i) {
            uint64_t Expected = Step || i == 1 ? (i == 2 ? First + 2u : First) : 0;
            Ok = Results[i].bSuccess && Results[i].tSource.sSourceId[0] &&
                Results[i].tSource.uBaseSequence == Expected &&
                strstr(Results[i].sContent, Expected ? "already_loaded" : "FULL_SKILL_BODY") &&
                xllmSessionAddToolResult(Config.pSession, Batch.uTurn, Calls[i].sId,
                                          Results[i].sContent, &Results[i].tSource);
        }
        xwork__tool_batch_outputs_unit(Results, 3);
    }
    if (!Ok) fprintf(stderr, "Skill delivery failed after %d callbacks: %s\n", Count, Error.sMessage);
    CHECK(Ok && Count == 6, "authorized Skill bodies reuse complete ordered bases only for matching arguments");
    xworkAgentDestroy(Agent);
    xllmSessionDestroy(Config.pSession);
}

static char *test_read_once(xwork_agent *Agent, const char *Id, const char *Args,
                            uint64_t *Base)
{
    xllm_tool_call Call = {0};
    xllm_response Response = {0};
    xwork_executor_ctx Context = {0};
    xwork_tool_batch_output Output = {0};
    xwork_error Error;
    char *Result = NULL;
    Context.uTurn = xllmSessionBeginTurn(Agent->pSession);
    Context.uDeadline = XLLM_DEADLINE_NEVER;
    Call.sId = (char *)Id;
    Call.sName = "read";
    Call.sArgumentsJson = (char *)Args;
    Response.pToolCalls = &Call;
    Response.iToolCallCount = 1u;
    if (xllmSessionAddText(Agent->pSession, Context.uTurn, XLLM_ROLE_USER, "inspect", 0u) &&
        xllmSessionAddAssistantResponse(Agent->pSession, Context.uTurn, &Response) &&
        xwork__execute_tool_batch(Agent, &Call, 1u, &Context, &Output, &Error) &&
        Output.bSuccess && Output.tSource.sSourceId[0] &&
        xllmSessionAddToolResult(Agent->pSession, Context.uTurn, Id, Output.sContent, &Output.tSource))
    {
        Result = Output.sContent;
        Output.sContent = NULL;
        *Base = Output.tSource.uBaseSequence;
    }
    xwork__tool_batch_outputs_unit(&Output, 1u);
    return Result;
}

static void test_read_references(void)
{
    static const char Root[] = "tests/tmp_xwork_reference";
    static const char File[] = "tests/tmp_xwork_reference/source.txt";
    static const char Snapshot[] = "tests/tmp_xwork_reference/session.json";
    static const char Args[] = "{\"path\":\"source.txt\"}";
    static const char Summary[] =
        "## Goal\nCompare edits to source.txt.\n"
        "## Constraints & Preferences\nVerify line numbers.\n"
        "## Progress\nRead source.txt and observed the line 30 update.\n"
        "## Key Decisions\nPreserve the current workspace version.\n"
        "## Next Steps\nRead the file again before editing.\n"
        "## Critical Context\nThe file has 80 lines.\n";
    xllm_session_config Setup;
    xwork_agent_config Config;
    xllm_error Detail;
    xwork_error Error;
    xwork_agent *Agent;
    xllm_compaction *Plan;
    xllm_session_entry_view View = {0};
    xwork_buf Text = {0};
    char *First, *Second, *Third, *Range, *Refresh, *After;
    uint64_t Base = 0, Original;
    (void)xrtDirRemoveAll(Root);
    for (unsigned i = 1u; i <= 80u; ++i)
        (void)xwork__buf_appendf(&Text, "original content %03u\n", i);
    CHECK(xrtDirCreateAll(Root) && Text.pData &&
          xrtFileWriteAtomic(File, (xbytesview){(const uint8 *)Text.pData, Text.iLen}),
          "repeat read fixture contains a numbered text file");
    xllmSessionConfigInit(&Setup);
    xworkAgentConfigInit(&Config);
    Config.pSession = xllmSessionCreate(&Setup, NULL);
    Config.sWorkspaceRoot = Root;
    Agent = xworkAgentCreate(&Config, &Error);
    First = Agent ? test_read_once(Agent, "call_1_0", Args, &Base) : NULL;
    Original = xllmSessionLastSequence(Config.pSession);
    CHECK(First && !Base && strstr(First, "30: original content 030") &&
          strstr(First, "80: original content 080") && strstr(First, "page_version=") &&
          xllmSessionSave(Config.pSession, Snapshot, &Detail),
          "complete read retains version, lines and exact body span through checkpoint");
    xworkAgentDestroy(Agent);
    xllmSessionDestroy(Config.pSession);
    Config.pSession = xllmSessionLoad(Snapshot, &Detail);
    Agent = xworkAgentCreate(&Config, &Error);
    Second = Agent ? test_read_once(Agent, "call_2_0", Args, &Base) : NULL;
    CHECK(First && Second && Base == Original &&
          strstr(Second, "Unchanged since full read call call_1_0") &&
          strlen(Second) < strlen(First) / 2u,
          "reopened read refers to visible full content independently of encoding headers");
    char *Changed = strstr(Text.pData, "original content 030");
    if (Changed) memcpy(Changed, "modified", 8u);
    CHECK(Changed && xrtFileWriteAtomic(File, (xbytesview){(const uint8 *)Text.pData, Text.iLen}),
          "external edit changes a single line between calls");
    Third = Agent ? test_read_once(Agent, "call_3_0", Args, &Base) : NULL;
    View.iSize = sizeof(View);
    CHECK(First && Third && Base == Original &&
          strstr(Third, "30: modified content 030") && !strstr(Third, "80: original content 080") &&
          strlen(Third) < strlen(First) / 2u &&
          xllmSessionEntryAt(Config.pSession, 2u, &View) &&
          !strcmp(First, View.pMessage->sContent),
          "external change produces only replacement lines and preserves first bytes");
    Range = Agent ? test_read_once(Agent, "range",
            "{\"path\":\"source.txt\",\"start_line\":10,\"max_lines\":16}", &Base) : NULL;
    CHECK(Range && !Base && strstr(Range, "10: original content 010") &&
          !strstr(Range, "Unchanged"), "line ranges cannot use a different source span");
    Refresh = Agent ? test_read_once(Agent, "fresh",
              "{\"path\":\"source.txt\",\"refresh\":true}", &Base) : NULL;
    CHECK(Refresh && !Base && strstr(Refresh, "80: original content 080"),
          "explicit refresh establishes a new complete source");
    xllmSessionAddText(Config.pSession, xllmSessionBeginTurn(Config.pSession), XLLM_ROLE_USER,
                       "continue after summary", 0);
    Plan = xllmSessionPrepareCompaction(Config.pSession, true, &Detail);
    CHECK(Plan && xllmCompactionThroughSequence(Plan) >= Original &&
          xllmSessionCommitCompaction(Config.pSession, Plan, Summary, &Detail) &&
          xllmSessionEntryAt(Config.pSession, 2u, &View) && !View.bActive,
          "summary removes dependent copies and the old source from the active window");
    xllmCompactionDestroy(Plan);
    After = Agent ? test_read_once(Agent, "after", Args, &Base) : NULL;
    CHECK(After && !Base && strstr(After, "30: modified content 030") &&
          strstr(After, "80: original content 080"),
          "after compaction the first read establishes a complete version again");
    free(First);
    free(Second);
    free(Third);
    free(Range);
    free(Refresh);
    free(After);
    xwork__buf_unit(&Text);
    xworkAgentDestroy(Agent);
    xllmSessionDestroy(Config.pSession);
    (void)xrtDirRemoveAll(Root);
}
