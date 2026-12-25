/* The same tests run against modular sources and the generated single header. */
typedef struct delivery_probe
{
    bool bFailAfterSave;
    bool bDeleteAtStart;
    bool bRestored;
    bool bResolved;
    char sExecutionId[65];
    char sText[2048];
    char sFile[96];
    xroot Root;
} delivery_probe;

static bool delivery_event(void *Data, const xwork_event *Event)
{
    delivery_probe *Probe = (delivery_probe *)Data;
    if (Probe->bDeleteAtStart && Event->eKind == XWORK_EVENT_TOOL_START)
    {
        Probe->bDeleteAtStart = false;
        CHECK(xrtRootRemove(Probe->Root, Probe->sFile),
              "saved result removed after recovery preflight");
    }
    if (Event->eKind == XWORK_EVENT_TOOL_DONE)
    {
        if (Probe->bFailAfterSave)
        {
            Probe->bFailAfterSave = false;
            CHECK(Event->bSuccess && Event->bResultSaved && !Event->bRestored &&
                  Event->bEffectApplied && strlen(Event->sExecutionId) == 64u,
                  "write receipt is visible before event persistence");
            memcpy(Probe->sExecutionId, Event->sExecutionId, sizeof(Probe->sExecutionId));
            snprintf(Probe->sText, sizeof(Probe->sText), "%s", Event->sText);
            xrtSetErrorKind(XERR_IO);
            return false;
        }
        Probe->bRestored = Event->bResultSaved && Event->bRestored && Event->bSuccess &&
            Event->bEffectApplied && !strcmp(Probe->sExecutionId, Event->sExecutionId) &&
            !strcmp(Probe->sText, Event->sText);
    }
    if (Event->eKind == XWORK_EVENT_RECOVERY_RESOLVED)
        Probe->bResolved = Event->eRecoveryAction == XWORK_RECOVERY_RESTORE &&
            Event->bRestored && Event->bRecoveryAutomatic && Event->bSuccess &&
            Event->bEffectApplied && !strcmp(Probe->sExecutionId, Event->sExecutionId);
    return true;
}

static void test_write_delivery(void)
{
    static const char Base[] = "tests/tmp_xwork_delivery";
    static const char Workspace[] = "tests/tmp_xwork_delivery/ws";
    static const char Target[] = "tests/tmp_xwork_delivery/ws/t1.txt";
    static const char Storage[] = "tests/tmp_xwork_delivery/store";
    static const char Snapshot[] = "tests/tmp_xwork_delivery/state.json";
    static const char Log[] = "tests/tmp_xwork_delivery/state.log";
    xllm_session_config Setup;
    xllm_error Detail;
    xwork_error Error;
    xwork_agent_config Config;
    xwork_agent *Agent;
    xwork_run_result Run = {0};
    xwork_recovery_snapshot *SnapshotCalls;
    xwork_recovery_call_info Info;
    xwork_recovery_decision Decision;
    xwork_resume_options Options;
    xwork_delivery Delivery = {0}, Other = {0};
    xllm_response *Response = t1_response_write();
    t1_script Script = {0};
    delivery_probe Probe = {0};
    xllm_session *Session, *Fork;
    uint64_t Turn;
    char Path[256];
    size_t Count = 0;
    unsigned char *Bytes;

    (void)xrtDirRemoveAll(Base);
    CHECK(xrtDirCreateAll(Workspace) && xrtDirCreateAll(Storage), "delivery directories created");
    Probe.Root = xrtRootOpen(Storage);
    Probe.bFailAfterSave = true;
    xllmSessionConfigInit(&Setup);
    Session = xllmSessionCreate(&Setup, &Detail);
    CHECK(Session && xllmSessionEnableJournal(Session, Log, &Detail), "delivery journal started");
    xworkAgentConfigInit(&Config);
    Config.pArtifactStore = xworkArtifactStoreCreate(Probe.Root, &Error);
    Config.sWorkspaceRoot = Workspace;
    Config.sExecutionScope = "project-a/member-a";
    Config.pSession = Session;
    Config.OnAcquireModel = acquire_t1_script_call;
    Config.pModelUserData = &Script;
    Config.bRequireVerificationAfterWrite = false;
    Config.OnEvent = delivery_event;
    Config.pEventUserData = &Probe;
    Agent = xworkAgentCreate(&Config, &Error);
    CHECK(Agent && xworkAgentRun(Agent, "write once", &Run, &Error) == XWORK_RESULT_ERROR &&
          Error.eCode == XWORK_ERROR_IO && xrtFileExists(Target) && Probe.sText[0] &&
          xllmSessionPendingToolCallCount(Session) == 1u,
          "failed sink leaves one pending write and its immutable result");
    xworkRunResultUnit(&Run);
    CHECK(xllmSessionSave(Session, Snapshot, &Detail), "delivery snapshot saved");
    Turn = xllmSessionCurrentTurn(Session);
    xworkAgentDestroy(Agent);
    xllmSessionDestroy(Session);
    xworkArtifactStoreRelease(Config.pArtifactStore);
    Config.pArtifactStore = xworkArtifactStoreCreate(Probe.Root, &Error);
    Session = xllmSessionRecover(Snapshot, Log, NULL, &Detail);
    Config.pSession = Session;
    Agent = xworkAgentCreate(&Config, &Error);
    if (!Agent || !Response)
    {
        CHECK(false, "delivery agent reopened");
        goto done;
    }
    xworkRecoveryCallInfoInit(&Info);
    SnapshotCalls = xworkAgentRecoverySnapshot(Agent, &Error);
    CHECK(SnapshotCalls && xworkRecoverySnapshotAt(SnapshotCalls, 0u, &Info) &&
          Info.bResultSaved && !Info.bAutomaticRetrySafe && Info.uAssistantSequence &&
          !strcmp(Info.sExecutionId, Probe.sExecutionId),
          "recovered write identifies the original ledger batch and saved result");
    xworkRecoverySnapshotRelease(SnapshotCalls);
    CHECK(xwork__delivery_init(Agent, xwork__find_tool(Agent, "write"), Response->pToolCalls,
                               Turn, NULL, &Delivery) && Delivery.Durable &&
          !strcmp(Delivery.Key, Probe.sExecutionId),
          "durable operation identity survives a new runtime and reopened store");
    snprintf(Probe.sFile, sizeof(Probe.sFile), "completed/%s.receipt", Delivery.Slot);
    snprintf(Path, sizeof(Path), "%s/%s", Storage, Probe.sFile);
    Bytes = (unsigned char *)xrtFileReadAll(Path, &Count);
    if (!Bytes || Count < 64u)
    {
        CHECK(false, "saved receipt file available");
        xrtFree(Bytes);
        goto done;
    }
    {
        /* Exercise the exact serialization boundary above the old 64 KiB
         * ceiling, including JSON escaping and binary image ownership. */
        static const unsigned char Image[] = {0x89, 0, 0x50, 0x4e, 0x47, 0xff};
        char *Body = (char *)malloc(65537u);
        xwork_tool_output In = {0}, Out = {0};
        char *Artifact = NULL;
        bool Effect = false;
        uint64_t ArtifactId = 0u;
        xwork_delivery Media = Delivery;
        Media.Slot[0] = Media.Slot[0] == '0' ? '1' : '0';
        if (Body)
        {
            memset(Body, '"', 65536u);
            Body[65536] = 0;
        }
        CHECK(Body && xworkToolOutputSetImage(&In, Image, sizeof(Image), "image/png") &&
              xwork__receipt_save(Agent, &Media, Body, &In, true, true, NULL, 0u, &Error) &&
              xwork__receipt_load(Agent, &Media, &Out, &Effect, &Artifact, &ArtifactId, &Error) == 1 &&
              Effect && !Out.bSuccess && !strcmp(Body, Out.sContent) &&
              Out.iImageSize == sizeof(Image) && !memcmp(Out.pImageBytes, Image, sizeof(Image)) &&
              !strcmp(Out.sImageMime, "image/png"),
              "escaped text, failed status, applied effect and inline image round trip");
        CHECK(!xwork__receipt_save(Agent, &Media, "overwrite", &In, true, false, NULL, 0u, &Error) &&
              Error.eCode == XWORK_ERROR_IO,
              "a second publisher cannot replace a completed receipt");
        Media.Slot[1] = Media.Slot[1] == '0' ? '1' : '0';
        CHECK(xwork__receipt_save(Agent, &Media, "text only", &In, false, true, NULL, 0u, &Error) &&
              xwork__receipt_load(Agent, &Media, &Out, &Effect, &Artifact, &ArtifactId, &Error) == 1 &&
              !Out.iImageSize && !Out.pImageBytes && Effect && !strcmp(Out.sContent, "text only"),
              "raw captured media remains excluded from a text delivery after recovery");
        free(Body);
        free(Artifact);
        xworkToolOutputUnit(&In);
        xworkToolOutputUnit(&Out);
    }
    Other = Delivery;
    CHECK(xwork__delivery_claim(Agent, &Delivery, true, &Error) &&
          !xwork__delivery_claim(Agent, &Other, true, &Error) &&
          Error.eCode == XWORK_ERROR_RECOVERY_REQUIRED,
          "independent recovery owners cannot concurrently claim the operation");
    if (Delivery.Lease) (void)xrtClose(Delivery.Lease);
    if (Other.Lease) (void)xrtClose(Other.Lease);
    xworkAgentDestroy(Agent);
    Fork = xllmSessionFork(Session, &Detail);
    Config.pSession = Fork;
    Agent = xworkAgentCreate(&Config, &Error);
    SnapshotCalls = xworkAgentRecoverySnapshot(Agent, &Error);
    CHECK(Fork && SnapshotCalls && xworkRecoverySnapshotAt(SnapshotCalls, 0u, &Info) &&
          !Info.bResultSaved && strcmp(Info.sExecutionId, Probe.sExecutionId),
          "forked ledger cannot consume the original write receipt");
    xworkRecoverySnapshotRelease(SnapshotCalls);
    xworkAgentDestroy(Agent);
    xllmSessionDestroy(Fork);
    Config.pSession = Session;
    Config.sExecutionScope = "project-a/member-b";
    Agent = xworkAgentCreate(&Config, &Error);
    xworkRecoveryDecisionInit(&Decision);
    xworkResumeOptionsInit(&Options);
    Options.pDecisions = &Decision;
    Options.iDecisionCount = 1u;
    Decision.sToolCallId = "t1-call-1";
    Decision.eAction = XWORK_RECOVERY_RETRY;
    memcpy(Decision.sExecutionId, Probe.sExecutionId, sizeof(Decision.sExecutionId));
    CHECK(Agent && xworkAgentResumeWithOptions(Agent, &Options, &Run, &Error) == XWORK_RESULT_ERROR &&
          Error.eCode == XWORK_ERROR_INVALID_ARGUMENT && xllmSessionPendingToolCallCount(Session) == 1u,
          "same provider ID cannot reuse another authority's retry decision");
    xworkRunResultUnit(&Run);
    CHECK(Agent && xworkAgentResume(Agent, &Run, &Error) == XWORK_RESULT_ERROR &&
          !Probe.bRestored && xllmSessionPendingToolCallCount(Session) == 1u,
          "a changed authority cannot use the result or repeat the write");
    xworkRunResultUnit(&Run);
    xworkAgentDestroy(Agent);
    Config.sExecutionScope = "project-a/member-a";
    Config.eApprovalMode = XWORK_APPROVAL_READ_ONLY;
    Agent = xworkAgentCreate(&Config, &Error);
    CHECK(Agent && xworkAgentResume(Agent, &Run, &Error) == XWORK_RESULT_ERROR &&
          Error.eCode == XWORK_ERROR_POLICY && !Probe.bRestored &&
          xllmSessionPendingToolCallCount(Session) == 1u,
          "permission revocation blocks delivery before reading the saved result");
    xworkRunResultUnit(&Run);
    xworkAgentDestroy(Agent);
    Config.eApprovalMode = XWORK_APPROVAL_AUTO;
    Config.ResultLimits.MaxBytes = 32u;
    Agent = xworkAgentCreate(&Config, &Error);
    Bytes[0] ^= 1u;
    CHECK(xrtFileWriteAtomic(Path, (xbytesview){Bytes, Count}) &&
          xworkAgentResume(Agent, &Run, &Error) == XWORK_RESULT_ERROR &&
          Error.eCode == XWORK_ERROR_IO && xllmSessionPendingToolCallCount(Session) == 1u,
          "a bad receipt checksum fails closed without repeating the write");
    xworkRunResultUnit(&Run);
    Bytes[0] ^= 1u;
    Probe.bDeleteAtStart = true;
    CHECK(xrtRootRemove(Probe.Root, "../ws/t1.txt") == false,
          "store root cannot remove the workspace target");
    {
        xroot TargetRoot = xrtRootOpen(Workspace);
        CHECK(TargetRoot && xrtRootRemove(TargetRoot, "t1.txt"), "remove target after first write");
        if (TargetRoot) (void)xrtRootClose(TargetRoot);
    }
    CHECK(xworkAgentResume(Agent, &Run, &Error) == XWORK_RESULT_ERROR &&
          Error.eCode == XWORK_ERROR_RECOVERY_REQUIRED && !xrtFileExists(Target) &&
          xllmSessionPendingToolCallCount(Session) == 1u,
          "receipt disappearance after preflight never falls back to executing the write");
    xworkRunResultUnit(&Run);
    CHECK(xrtFileWriteAtomic(Path, (xbytesview){Bytes, Count}) &&
          xworkAgentResumeWithOptions(Agent, &Options, &Run, &Error) == XWORK_RESULT_OK &&
          Run.uToolCalls == 0u && Run.uModelCalls == 1u && Probe.bRestored &&
          Probe.bResolved && !xrtFileExists(Target) && !xllmSessionPendingToolCallCount(Session),
          "saved output wins even over retry and keeps bytes, success and effect with a smaller budget");
    xrtFree(Bytes);
    xworkRunResultUnit(&Run);
    CHECK(!xllmSessionAddToolResult(Session, Turn, "t1-call-1", "duplicate", NULL) && !xrtFileExists(Target),
          "a duplicate completion cannot append another result");
done:
    xllmResponseDestroy(Response);
    xworkAgentDestroy(Agent);
    xllmSessionDestroy(Session);
    xworkArtifactStoreRelease(Config.pArtifactStore);
    if (Probe.Root) (void)xrtRootClose(Probe.Root);
    (void)xrtDirRemoveAll(Base);
}
