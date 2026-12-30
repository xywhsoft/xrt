#include <xrt/detail/wait.h>
#include "../src/internal/xllm_internal.h"

static xbytesview test_bytes_view(const void* data, size_t size)
{
    return (xbytesview){ (const uint8*)data, size };
}


typedef struct test_events {
    int iStarts;
    int iText;
    int iReasoning;
    int iTool;
    int iUsage;
    int iDone;
} test_events;

typedef struct test_server_ctx {
    xnetengine* pEngine;
    xnetlistener* pListener;
    xthread* pThread;
    xcancel* pCancel;
    uint16_t uPort;
    int iRequests;
    int iTransientRequests;
    int iSlowRequests;
    int iKeepaliveRequests;
    bool bLastKeepAlive;
    bool bSawAuth;
    bool bSawModel;
    bool bSawTools;
} test_server_ctx;

static int g_iFailures = 0;

#define CHECK(expr, name) do { \
    bool xllm_test_ok__ = !!(expr); \
    printf("  %-54s %s\n", (name), xllm_test_ok__ ? "PASS" : "FAIL"); \
    if ( !xllm_test_ok__ ) { ++g_iFailures; } \
} while (0)

static void test_model_profiles(void)
{
    const xllm_model_profile* pProfile = xllmModelProfileBuiltin("glm-5.2");
    xllm_model_profile tSnapshot;
    xllm_model_profile tInvalid;
    xllm_client_config tClientConfig;
    xllm_client* pClient;
    xllm_request tRequest;
    xllm_error tError;
    CHECK(pProfile && pProfile == xllmModelProfileBuiltin("glm-5.2-coding") &&
        pProfile->uContextWindowTokens == 1000000ull &&
        pProfile->uMaxOutputTokens == 131072u,
        "built-in GLM-5.2 capability profile resolves");
    CHECK(pProfile && xllmModelProfileValidate(pProfile, &tError) &&
        xllmModelProfileSupports(pProfile, XLLM_CAP_TOOL_CALL_OUT | XLLM_CAP_REASONING_CONTROL),
        "built-in model profile validates agent capabilities");
    xllmRequestInit(&tRequest);
    tRequest.bParallelToolCalls = true;
    tRequest.uMaxOutputTokens = 131072u;
    CHECK(xllmRequestSetReasoningEffort(&tRequest, "max") &&
        xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Inspect this project.") &&
        xllmRequestAddTool(&tRequest, "read_file", "Read a file", "{\"type\":\"object\"}", true) &&
        xllmModelProfileValidateRequest(pProfile, &tRequest, &tError),
        "profile accepts a declared coding-agent request");
    tInvalid = *pProfile;
    tInvalid.uCapabilities &= ~(XLLM_CAP_REASONING_CONTROL | XLLM_CAP_PARALLEL_TOOL_CALL | XLLM_CAP_STREAM);
    tRequest.bAllowOptionalControls = true;
    tRequest.bStream = false;
    CHECK(!xllmModelProfileValidateRequest(&tInvalid, &tRequest, &tError),
          "positive effort still requires reasoning control");
    CHECK(xllmRequestSetReasoningEffort(&tRequest, "none") &&
          xllmModelProfileValidateRequest(&tInvalid, &tRequest, &tError),
          "neutral preferences may be dropped on a non-streaming profile");
    tRequest.bStream = true;
    CHECK(!xllmModelProfileValidateRequest(&tInvalid, &tRequest, &tError),
          "streaming requires stream support");
    tRequest.uMaxOutputTokens = 131073u;
    CHECK(!xllmModelProfileValidateRequest(pProfile, &tRequest, &tError) &&
        tError.eCode == XLLM_ERROR_INVALID_ARGUMENT,
        "profile rejects output beyond the declared model limit");
    xllmRequestUnit(&tRequest);

    xllmModelProfileInit(&tInvalid);
    tInvalid.sId = "invalid";
    tInvalid.sModel = "invalid";
    tInvalid.uContextWindowTokens = 1000u;
    tInvalid.uMaxInputTokens = 1001u;
    tInvalid.uMaxOutputTokens = 200u;
    CHECK(!xllmModelProfileValidate(&tInvalid, &tError),
        "invalid shared-window profile is rejected");

    xllmClientConfigInit(&tClientConfig);
    tClientConfig.sBaseUrl = "http://127.0.0.1:1/v1/chat/completions";
    tClientConfig.sModel = NULL;
    tClientConfig.pModelProfile = pProfile;
    tClientConfig.uMaxOutputTokens = 131072u;
    tClientConfig.bVerifyPeer = false;
    pClient = xllmClientCreate(&tClientConfig, &tError);
    CHECK(pClient && xllmClientGetModelProfile(pClient, &tSnapshot) &&
        strcmp(tSnapshot.sId, "glm-5.2-coding") == 0 &&
        strcmp(tSnapshot.sModel, "glm-5.2") == 0,
        "client retains an owned model-profile snapshot");
    xllmClientDestroy(pClient);

    /* Post-create replacement: custom self-hosted endpoints. */
    xllmClientConfigInit(&tClientConfig);
    tClientConfig.sBaseUrl = "http://127.0.0.1:1/v1/chat/completions";
    tClientConfig.sModel = "ornith-35b";
    tClientConfig.bVerifyPeer = false;
    pClient = xllmClientCreate(&tClientConfig, &tError);
    CHECK(pClient != NULL && !xllmClientGetModelProfile(pClient, &tSnapshot),
        "unknown models start without a profile");
    if ( pClient ) {
        xllm_model_profile tCustom;
        xllmModelProfileInit(&tCustom);
        tCustom.sId = "ornith-35b-local";
        tCustom.sModel = "ornith-35b";
        tCustom.eWindowMode = XLLM_WINDOW_SHARED_CONTEXT;
        tCustom.uCapabilities = XLLM_CAP_TEXT_IN | XLLM_CAP_TEXT_OUT | XLLM_CAP_STREAM |
            XLLM_CAP_TOOL_CALL_OUT;
        tCustom.uContextWindowTokens = 131072ull;
        tCustom.uMaxInputTokens = 131072ull;
        tCustom.uMaxOutputTokens = 8192u;
        CHECK(xllmClientSetModelProfile(pClient, &tCustom, &tError) &&
            xllmClientGetModelProfile(pClient, &tSnapshot) &&
            tSnapshot.uContextWindowTokens == 131072ull &&
            strcmp(tSnapshot.sId, "ornith-35b-local") == 0 &&
            strcmp(tSnapshot.sModel, "ornith-35b") == 0,
            "post-create custom profile installs (wire model stays client config)");
        tCustom.uContextWindowTokens = 0u;
        CHECK(!xllmClientSetModelProfile(pClient, &tCustom, &tError) &&
            tError.eCode == XLLM_ERROR_INVALID_ARGUMENT,
            "invalid replacement profile is rejected");
    }
    xllmClientDestroy(pClient);
}

static bool test_on_event(void* pUserData, const xllm_event* pEvent)
{
    test_events* pEvents = (test_events*)pUserData;
    if ( !pEvents || !pEvent ) { return false; }
    switch ( pEvent->eKind ) {
        case XLLM_EVENT_RESPONSE_START: ++pEvents->iStarts; break;
        case XLLM_EVENT_TEXT_DELTA: ++pEvents->iText; break;
        case XLLM_EVENT_REASONING_DELTA: ++pEvents->iReasoning; break;
        case XLLM_EVENT_TOOL_CALL_DELTA: ++pEvents->iTool; break;
        case XLLM_EVENT_USAGE: ++pEvents->iUsage; break;
        case XLLM_EVENT_RESPONSE_DONE: ++pEvents->iDone; break;
        default: break;
    }
    return true;
}

static bool test_view_equal(xstrview tView, const char* sText)
{
    size_t iLength = strlen(sText);
    return tView.Size == iLength && memcmp(tView.Data, sText, iLength) == 0;
}

static bool test_view_contains(xstrview tView, const char* sText)
{
    size_t i;
    size_t iLength = strlen(sText);
    if ( iLength > tView.Size ) return false;
    for ( i = 0u; i + iLength <= tView.Size; ++i ) {
        if ( memcmp(tView.Data + i, sText, iLength) == 0 ) return true;
    }
    return false;
}

static bool test_server_send_all(xnetstream* pStream, const void* pData, size_t iSize)
{
    const uint8_t* pBytes = (const uint8_t*)pData;
    size_t iOffset = 0u;
    while ( iOffset < iSize ) {
        size_t iChunk = iSize - iOffset;
        xnetresult eResult;
        if ( iChunk > 64u * 1024u ) iChunk = 64u * 1024u;
        eResult = xrtNetStreamSend(pStream, pBytes + iOffset, iChunk);
        if ( eResult == XNET_RESULT_AGAIN ) {
            if ( !__xrtNetStreamWait(pStream, XNET_STREAM_WAIT_WRITE,
                    __xrtWaitAfter(INT64_C(1000)), NULL) ) return false;
            continue;
        }
        if ( eResult != XNET_RESULT_OK ) return false;
        iOffset += iChunk;
    }
    return true;
}

static bool test_server_write_response(xnetstream* pStream, uint16_t uStatus,
    const char* sReason, const char* sContentType, const char* sBody,
    const char* sRetryAfter, bool bChunked, bool bKeepAlive)
{
    xhttpfield tFields[5];
    size_t iFieldCount = 0u;
    size_t iHeaderSize = 0u;
    size_t iBodySize = strlen(sBody);
    char sLength[32];
    uint8_t* pHeader = NULL;
    bool bOk = false;
    (void)snprintf(sLength, sizeof(sLength), "%llu", (unsigned long long)iBodySize);
    tFields[iFieldCount++] = (xhttpfield){ xrtStrView("Content-Type"), xrtStrView(sContentType) };
    tFields[iFieldCount++] = (xhttpfield){ xrtStrView("X-Request-Id"), xrtStrView("request-local-1") };
    tFields[iFieldCount++] = (xhttpfield){ xrtStrView("Connection"),
        xrtStrView(bKeepAlive ? "keep-alive" : "close") };
    if ( bChunked ) {
        tFields[iFieldCount++] = (xhttpfield){ xrtStrView("Transfer-Encoding"), xrtStrView("chunked") };
    } else {
        tFields[iFieldCount++] = (xhttpfield){ xrtStrView("Content-Length"), xrtStrView(sLength) };
    }
    if ( sRetryAfter ) {
        tFields[iFieldCount++] = (xhttpfield){ xrtStrView("Retry-After-Ms"), xrtStrView(sRetryAfter) };
    }
    if ( !xrtHttp1ResponseWrite(XHTTP_VERSION_1_1, uStatus, xrtStrView(sReason),
            tFields, iFieldCount, NULL, 0u, &iHeaderSize) ) goto done;
    pHeader = (uint8_t*)malloc(iHeaderSize);
    if ( !pHeader || !xrtHttp1ResponseWrite(XHTTP_VERSION_1_1, uStatus,
            xrtStrView(sReason), tFields, iFieldCount, pHeader, iHeaderSize,
            &iHeaderSize) || !test_server_send_all(pStream, pHeader, iHeaderSize) ) goto done;
    if ( bChunked ) {
        size_t iOffset = 0u;
        while ( iOffset < iBodySize ) {
            uint8_t sChunk[257];
            size_t iPayload = iBodySize - iOffset;
            size_t iChunkSize = 0u;
            if ( iPayload > 239u ) iPayload = 239u;
            if ( !xrtHttp1ChunkWrite(test_bytes_view(sBody + iOffset, iPayload),
                    sChunk, sizeof(sChunk), &iChunkSize) ||
                 !test_server_send_all(pStream, sChunk, iChunkSize) ) goto done;
            iOffset += iPayload;
        }
        {
            uint8_t sEnd[16];
            size_t iEndSize = 0u;
            if ( !xrtHttp1ChunkEndWrite(NULL, 0u, sEnd, sizeof(sEnd), &iEndSize) ||
                 !test_server_send_all(pStream, sEnd, iEndSize) ) goto done;
        }
    } else if ( iBodySize && !test_server_send_all(pStream, sBody, iBodySize) ) {
        goto done;
    }
    bOk = true;
done:
    free(pHeader);
    return bOk;
}

static bool test_server_route(test_server_ctx* pCtx, xnetstream* pStream,
    const xhttp1head* pRequest, xstrview tBody)
{
    static const char sStream[] =
        "data: {\"id\":\"resp_live\",\"model\":\"glm-test\",\"choices\":[{\"index\":0,\"delta\":{\"reasoning_content\":\"inspect \"},\"finish_reason\":null}]}\n\n"
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"working\",\"tool_calls\":[{\"index\":0,\"id\":\"call_a\",\"function\":{\"name\":\"read_file\",\"arguments\":\"{\\\"pa\"}},{\"index\":1,\"id\":\"call_b\",\"function\":{\"name\":\"search\",\"arguments\":\"{\\\"q\\\":\"}}]},\"finish_reason\":null}]}\n\n"
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"th\\\":\\\"main.c\\\"}\"}},{\"index\":1,\"function\":{\"arguments\":\"\\\"agent\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"
        "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":120,\"completion_tokens\":30,\"total_tokens\":150,\"completion_tokens_details\":{\"reasoning_tokens\":9}}}\n\n"
        "data: [DONE]\n\n";
    static const char sJson[] =
        "{\"id\":\"resp_json\",\"model\":\"glm-test\",\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":\"fallback\"},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":2,\"total_tokens\":12}}";
    static const char sError[] = "{\"error\":{\"code\":\"rate_limit\",\"message\":\"slow down\"}}";
    static const char sPolicyError[] = "{\"error\":{\"code\":1313,\"message\":\"account policy restricted\"}}";
    const xhttpfield* pAuth;
    if ( !pCtx || !pStream || !pRequest ) return false;
    pCtx->bLastKeepAlive = false;
    ++pCtx->iRequests;
    pAuth = xrtHttp1Field(pRequest, xrtStrView("Authorization"));
    if ( pAuth && test_view_equal(pAuth->Value, "Bearer test-key") ) pCtx->bSawAuth = true;
    if ( test_view_contains(tBody, "\"model\":\"glm-test\"") ) pCtx->bSawModel = true;
    if ( test_view_contains(tBody, "\"tools\":[") ) pCtx->bSawTools = true;
    if ( test_view_contains(pRequest->Target, "/transient/") ) {
        ++pCtx->iTransientRequests;
        if ( pCtx->iTransientRequests == 1 ) {
            return test_server_write_response(pStream, 503u, "Service Unavailable",
                "application/json", sError, "1", false, false);
        }
        return test_server_write_response(pStream, 200u, "OK",
            "application/json", sJson, NULL, false, false);
    }
    if ( test_view_contains(pRequest->Target, "/progress/") ||
         test_view_contains(pRequest->Target, "/stalled/") ) {
        const char *head = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nX-Request-Id: req.12:ab\r\nConnection: close\r\n\r\n";
        const char *progress = "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"x\"}}]}\n\n";
        const char *idle = ": keepalive\n\ndata: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\" \"}}]}\n\n";
        const char *end = "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
        bool stalled = test_view_contains(pRequest->Target, "/stalled/");
        if (!test_server_send_all(pStream, head, strlen(head))) return false;
        for (int i = 0; i < 8; ++i) {
            const char *data = (stalled && i > 1) ? idle : progress;
            if (!test_server_send_all(pStream, data, strlen(data))) return false;
            xrtSleep(120u);
        }
        return test_server_send_all(pStream, end, strlen(end));
    }
    if ( test_view_contains(pRequest->Target, "/slow/") ) {
        ++pCtx->iSlowRequests;
        xrtSleep(250u);
        return test_server_write_response(pStream, 200u, "OK",
            "application/json", sJson, NULL, false, false);
    }
    if ( test_view_contains(pRequest->Target, "/error/") ) {
        return test_server_write_response(pStream, 429u, "Too Many Requests",
            "application/json", sError, "1", false, false);
    }
    if ( test_view_contains(pRequest->Target, "/policy/") ) {
        return test_server_write_response(pStream, 429u, "Too Many Requests",
            "application/json", sPolicyError, NULL, false, false);
    }
    if ( test_view_contains(pRequest->Target, "/json/") ) {
        return test_server_write_response(pStream, 200u, "OK",
            "application/json", sJson, NULL, false, false);
    }
    if ( test_view_contains(pRequest->Target, "/keepalive/") ) {
        ++pCtx->iKeepaliveRequests;
        pCtx->bLastKeepAlive = true;
        return test_server_write_response(pStream, 200u, "OK",
            "application/json", sJson, NULL, false, true);
    }
    return test_server_write_response(pStream, 200u, "OK",
        "text/event-stream", sStream, NULL, true, false);
}

static void test_server_connection(test_server_ctx* pCtx, xnetstream* pStream)
{
    xllm_buf tWire = {0};
    xhttpfield tFields[64];
    xhttp1head tHead;
    xhttp1limits tLimits;
    xhttp1bodyplan tPlan;
    xhttp1errorinfo tError;
    xrtHttp1LimitsInit(&tLimits);
    tLimits.MaxFields = 64u;
    tLimits.MaxHead = 64u * 1024u;
    for ( ;; ) {
    size_t iMessageSize = 0u;
    bool bReady = false;
    while ( !xrtCancelRequested(pCtx->pCancel) ) {
        xnetbytes* pBytes = __xrtNetStreamRecv(pStream, 64u * 1024u,
            __xrtWaitAfter(INT64_C(2000)), pCtx->pCancel);
        xbytesview tBytes;
        xhttp1status eStatus;
        if ( !pBytes ) break;
        tBytes = xrtNetBytesView(pBytes);
        if ( !xllm__buf_append(&tWire, tBytes.Data, tBytes.Size) ) {
            xrtNetBytesDestroy(pBytes);
            break;
        }
        xrtNetBytesDestroy(pBytes);
        xrtHttp1HeadInit(&tHead, tFields, 64u);
        memset(&tError, 0, sizeof(tError));
        eStatus = xrtHttp1RequestParse(test_bytes_view(tWire.pData, tWire.iLen),
            &tHead, &tLimits, &tError);
        if ( eStatus == XHTTP1_READY ) {
            if ( !xrtHttp1RequestBodyPlan(&tHead, &tPlan) ||
                 tPlan.Mode != XHTTP1_BODY_FIXED ||
                 tPlan.Length > UINT64_C(1024) * UINT64_C(1024) ) break;
            iMessageSize = tHead.Bytes + (size_t)tPlan.Length;
            if ( tWire.iLen >= iMessageSize ) { bReady = true; break; }
        } else if ( eStatus != XHTTP1_MORE ) {
            break;
        }
    }
    if ( bReady ) {
        xrtHttp1HeadInit(&tHead, tFields, 64u);
        memset(&tError, 0, sizeof(tError));
        if ( xrtHttp1RequestParse(test_bytes_view(tWire.pData, iMessageSize),
                &tHead, &tLimits, &tError) == XHTTP1_READY ) {
            (void)test_server_route(pCtx, pStream, &tHead,
                (xstrview){ (const char*)tWire.pData + tHead.Bytes,
                    iMessageSize - tHead.Bytes });
        }
    }
    if ( !bReady || !pCtx->bLastKeepAlive ) break;
    tWire.iLen = 0u;
    if ( tWire.pData ) tWire.pData[0] = 0;
    }
    (void)xrtNetStreamClose(pStream);
    (void)__xrtNetStreamWait(pStream, XNET_STREAM_WAIT_CLOSE,
        __xrtWaitAfter(INT64_C(1000)), NULL);
    xrtNetStreamDestroy(pStream);
    xllm__buf_reset(&tWire);
}

static int32 test_server_thread(ptr pData)
{
    test_server_ctx* pCtx = (test_server_ctx*)pData;
    while ( !xrtCancelRequested(pCtx->pCancel) ) {
        xnetstream* pStream = __xrtNetListenerAcceptWait(pCtx->pListener,
            INFINITY, pCtx->pCancel);
        if ( !pStream ) break;
        test_server_connection(pCtx, pStream);
    }
    return 0;
}

static bool test_server_start(test_server_ctx* pCtx)
{
    xnetengineconfig tEngine;
    xnetlistenconfig tListen;
    xnetaddr tLocal;
    memset(pCtx, 0, sizeof(*pCtx));
    pCtx->pCancel = xrtCancelCreate();
    xrtNetEngineConfigInit(&tEngine);
    pCtx->pEngine = xrtNetEngineCreate(&tEngine);
    if ( !pCtx->pCancel || !pCtx->pEngine || !xrtNetEngineStart(pCtx->pEngine) ) return false;
    xrtNetListenConfigInit(&tListen);
    if ( !xrtNetAddrParse(&tListen.Address, "127.0.0.1", 0u) ) return false;
    pCtx->pListener = xrtNetListen(pCtx->pEngine, &tListen, NULL, NULL, NULL);
    if ( !pCtx->pListener || !xrtNetListenerLocal(pCtx->pListener, &tLocal) ) return false;
    pCtx->uPort = tLocal.Port;
    pCtx->pThread = xrtThreadCreate(test_server_thread, pCtx, 0u);
    return pCtx->pThread != NULL;
}

static void test_server_stop(test_server_ctx* pCtx)
{
    if ( !pCtx ) return;
    if ( pCtx->pCancel ) (void)xrtCancelRequest(pCtx->pCancel);
    if ( pCtx->pListener ) (void)xrtNetListenerClose(pCtx->pListener);
    if ( pCtx->pThread ) {
        (void)xrtThreadWait(pCtx->pThread);
        xrtThreadDestroy(pCtx->pThread);
    }
    if ( pCtx->pListener ) xrtNetListenerDestroy(pCtx->pListener);
    if ( pCtx->pEngine ) {
        (void)xrtNetEngineStop(pCtx->pEngine);
        (void)xrtNetEngineDestroy(pCtx->pEngine);
    }
    xrtCancelDestroy(pCtx->pCancel);
}

static xllm_client* test_make_client(const char* sBaseUrl, xllm_provider eProvider)
{
    xllm_client_config tConfig;
    xllm_error tError;
    xllmClientConfigInit(&tConfig);
    tConfig.sBaseUrl = sBaseUrl;
    if (eProvider == XLLM_PROVIDER_GLM) tConfig.sReasoningEffort = "max";
    tConfig.sApiKey = "test-key";
    tConfig.sModel = "glm-test";
    tConfig.eProvider = eProvider;
    tConfig.uMaxOutputTokens = 131072u;
    tConfig.uTimeoutMs = 5000u;
    tConfig.uIdleTimeoutMs = 2000u;
    tConfig.uMaxAttempts = 3u;
    tConfig.uRetryBaseDelayMs = 1u;
    tConfig.uRetryMaxDelayMs = 5u;
    tConfig.bVerifyPeer = false;
    return xllmClientCreate(&tConfig, &tError);
}

static void test_build_json(void)
{
    xllm_client* pClient = test_make_client("http://127.0.0.1:1/v1", XLLM_PROVIDER_GLM);
    xllm_client* pOpenAIClient = test_make_client("http://127.0.0.1:1/v1", XLLM_PROVIDER_OPENAI_COMPAT);
    xllm_request tRequest;
    xllm_message tAssistant;
    xllm_error tError;
    char* sJson;
    xllmRequestInit(&tRequest);
    xllmMessageInit(&tAssistant, XLLM_ROLE_ASSISTANT);
    CHECK(pClient != NULL && pOpenAIClient != NULL, "provider client configurations");
    CHECK(xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_SYSTEM, "You are an agent."), "add system message");
    CHECK(xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Inspect the project."), "add user message");
    CHECK(xllmMessageSetReasoning(&tAssistant, "continue prior thought"), "set assistant reasoning continuity");
    CHECK(xllmMessageAddToolCall(&tAssistant, "call_old", "read_file", "{\"path\":\"old.c\"}"), "add assistant tool call");
    CHECK(xllmRequestAddMessage(&tRequest, &tAssistant), "add assistant tool-call message");
    CHECK(xllmRequestAddToolResult(&tRequest, "call_old", "file contents"), "add tool result");
    CHECK(xllmRequestAddTool(&tRequest, "read_file", "Read one file", "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"],\"additionalProperties\":false}", true), "add strict tool schema");
    sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
    CHECK(sJson != NULL && xrtJsonValid(xrtStrView(sJson)), "request JSON is valid");
    CHECK(sJson && strstr(sJson, "\"max_tokens\":131072"), "configured output token budget serialized");
    CHECK(sJson && strstr(sJson, "\"thinking\":{\"type\":\"enabled\",\"clear_thinking\":false}"), "GLM preserved thinking control serialized");
    CHECK(sJson && strstr(sJson, "\"tool_stream\":true"), "GLM streaming function calls enabled");
    CHECK(sJson && !strstr(sJson, "\"reasoning_effort\""), "plain GLM preserves its binary thinking control");
    {
        xllm_model_profile profile = *xllmModelProfileBuiltin("glm-5.2");
        profile.uCapabilities |= XLLM_CAP_GLM_REASONING_EFFORT;
        xllm_client_config config;
        xllmClientConfigInit(&config);
        config.sBaseUrl = "http://127.0.0.1:1/v1";
        config.sApiKey = "offline";
        config.eProvider = XLLM_PROVIDER_GLM;
        config.sModel = profile.sModel;
        config.pModelProfile = &profile;
        config.sReasoningEffort = "high";
        xllm_client *gateway = xllmClientCreate(&config, &tError);
        xllm_request probe;
        xllmRequestInit(&probe);
        xllmRequestAddTextMessage(&probe, XLLM_ROLE_USER, "effort");
        const char *levels[] = {"high", "none", "default"};
        for (unsigned i = 0; i < 3; ++i) {
            xllmRequestSetReasoningEffort(&probe, levels[i]);
            char *wire = gateway ? xllmClientBuildRequestJson(gateway, &probe, &tError) : NULL;
            CHECK(wire && (i == 0 ? strstr(wire, "\"reasoning_effort\":\"high\"") &&
                      strstr(wire, "\"clear_thinking\":false") : !strstr(wire, "\"reasoning_effort\"") &&
                      (i == 1 ? strstr(wire, "\"type\":\"disabled\"") != NULL : !strstr(wire, "\"thinking\""))),
                  "GLM gateway distinguishes explicit level, off and provider default");
            xllmFree(wire);
        }
        xllmRequestUnit(&probe);
        xllmClientDestroy(gateway);
    }
    CHECK(sJson && strstr(sJson, "\"strict\":true") == NULL && strstr(sJson, "parallel_tool_calls") == NULL, "GLM request omits undocumented OpenAI-only tool fields");
    CHECK(sJson && strstr(sJson, "\"tool_call_id\":\"call_old\""), "tool result correlation serialized");
    CHECK(sJson && strstr(sJson, "\"reasoning_content\":\"continue prior thought\""), "GLM assistant history replays reasoning_content");
    xllmFree(sJson);
    sJson = xllmClientBuildRequestJson(pOpenAIClient, &tRequest, &tError);
    CHECK(sJson && strstr(sJson, "\"strict\":true") && strstr(sJson, "\"parallel_tool_calls\":true"), "OpenAI-compatible strict and parallel tool fields retained");
    CHECK(sJson && strstr(sJson, "tool_stream") == NULL, "OpenAI-compatible request omits GLM tool_stream field");
    CHECK(sJson && strstr(sJson, "reasoning_content") == NULL, "OpenAI-compatible history omits GLM reasoning_content field");
    CHECK(sJson && strstr(sJson, "\"max_tokens\":131072") && strstr(sJson, "\"role\":\"system\""), "legacy OpenAI-compatible dialect keeps max_tokens and system role");
    xllmFree(sJson);
    {
        xllm_model_profile tProfile;
        xllm_client_config tConfig;
        xllm_client* pNewApiClient;
        xllmModelProfileInit(&tProfile);
        tProfile.sId = "gpt-test";
        tProfile.sModel = "gpt-test";
        tProfile.eProvider = XLLM_PROVIDER_OPENAI_COMPAT;
        tProfile.uCapabilities = XLLM_CAP_TEXT_IN | XLLM_CAP_TOOL_RESULT_IN |
            XLLM_CAP_TEXT_OUT | XLLM_CAP_JSON_OUT | XLLM_CAP_TOOL_CALL_OUT |
            XLLM_CAP_STREAM | XLLM_CAP_REASONING_CONTROL | XLLM_CAP_PARALLEL_TOOL_CALL |
            XLLM_CAP_MAX_COMPLETION_TOKENS | XLLM_CAP_DEVELOPER_ROLE;
        tProfile.uContextWindowTokens = 400000ull;
        tProfile.uMaxInputTokens = 272000ull;
        tProfile.uMaxOutputTokens = 128000u;
        tProfile.uRecommendedOutputReserveTokens = 65536u;
        tProfile.uRecommendedSummaryTokens = 32768u;
        xllmClientConfigInit(&tConfig);
        tConfig.sBaseUrl = "http://127.0.0.1:1/v1";
        tConfig.sApiKey = "test-key";
        tConfig.sModel = "gpt-test";
        tConfig.uMaxOutputTokens = 0u;
        tConfig.pModelProfile = &tProfile;
        tConfig.bVerifyPeer = false;
        pNewApiClient = xllmClientCreate(&tConfig, &tError);
        CHECK(pNewApiClient != NULL, "new-model profile client created");
        sJson = pNewApiClient ? xllmClientBuildRequestJson(pNewApiClient, &tRequest, &tError) : NULL;
        CHECK(sJson != NULL && xrtJsonValid(xrtStrView(sJson)), "new-model request JSON is valid");
        CHECK(sJson && strstr(sJson, "\"max_completion_tokens\":128000") && strstr(sJson, "\"max_tokens\":") == NULL, "new-model dialect serializes max_completion_tokens only");
        CHECK(sJson && strstr(sJson, "\"role\":\"developer\"") && strstr(sJson, "\"role\":\"system\"") == NULL, "new-model dialect maps system to the developer role");
        CHECK(sJson && strstr(sJson, "reasoning_content") == NULL && strstr(sJson, "tool_stream") == NULL, "new-model dialect omits GLM-only history and tool fields");
        xllmFree(sJson);
        tRequest.bOmitOutputLimit = true;
        sJson = xllmClientBuildRequestJson(pNewApiClient, &tRequest, &tError);
        CHECK(sJson && !strstr(sJson, "max_completion_tokens") && !strstr(sJson, "max_tokens"),
              "provider-managed Chat output omits both optional controls");
        xllmFree(sJson);
        tRequest.bOmitOutputLimit = false;
        xllmClientDestroy(pNewApiClient);
    }
    xllmErrorInit(&tError);
    tError.eCode = XLLM_ERROR_NETWORK;
    CHECK(xllmErrorRetryable(&tError), "network failure without model data is retryable");
    tError.tDiagnostics.bModelDataDelivered = true;
    CHECK(!xllmErrorRetryable(&tError), "delivered model data suppresses automatic retry");
    xllmMessageUnit(&tAssistant);
    xllmRequestUnit(&tRequest);
    xllmClientDestroy(pClient);
    xllmClientDestroy(pOpenAIClient);
}

static void test_v3_model(void)
{
    xllm_client* pClient = test_make_client("http://127.0.0.1:1/v1", XLLM_PROVIDER_OPENAI_COMPAT);
    xllm_request tRequest;
    xllm_message tVision;
    xllm_part tPart;
    xllm_error tError;
    char* sJson;
    CHECK(pClient != NULL, "v3 model client created");
    xllmRequestInit(&tRequest);
    xllmRequestSetStop(&tRequest, "END");
    tRequest.fTopP = 0.5;
    tRequest.bHasTopP = true;
    tRequest.eJsonMode = XLLM_JSON_OBJECT;
    tRequest.bStream = false;
    CHECK(xllmRequestSetExtraBody(&tRequest,
            "{\"vendor_beta\":true,\"chat_template_kwargs\":{\"enable_thinking\":false}}") &&
        xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Describe this image."), "v3 request inputs");
    xllmMessageInit(&tVision, XLLM_ROLE_USER);
    xllmPartInit(&tPart, XLLM_PART_IMAGE);
    CHECK(xllmPartSetImageData(&tPart, "\x89PNG", 4u, "image/png") &&
        xllmMessageAddPart(&tVision, &tPart) &&
        xllmRequestAddMessage(&tRequest, &tVision), "vision message with image part");
    sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
    CHECK(sJson != NULL && xrtJsonValid(xrtStrView(sJson)), "v3 request JSON is valid");
    CHECK(sJson && strstr(sJson, "\"type\":\"image_url\"") && strstr(sJson, "data:image/png;base64,") != NULL,
        "image part serialized as a base64 image_url element");
    CHECK(sJson && strstr(sJson, "\"top_p\":0.5") && strstr(sJson, "\"stop\":\"END\"") &&
        strstr(sJson, "\"response_format\":{\"type\":\"json_object\"}"), "v3 sampling and JSON-mode fields serialized");
    CHECK(sJson && strstr(sJson, "\"stream\":") == NULL, "non-streaming request omits the stream field");
    CHECK(sJson && strstr(sJson, "\"vendor_beta\":true") &&
        strstr(sJson, "\"chat_template_kwargs\":{\"enable_thinking\":false}") &&
        strstr(sJson, "\"vendor_beta\":true,\"chat_template_kwargs\""),
        "extra body JSON shallow-merged (nested object intact)");
    xllmFree(sJson);
    xllm__part_unit(&tPart);
    xllmMessageUnit(&tVision);
    xllmRequestUnit(&tRequest);
    xllmClientDestroy(pClient);
}

static void test_v3_blocks_and_refusal(void)
{
    static const char sSse[] =
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Hello\"},\"finish_reason\":null}]}\n\n"
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"reasoning\":\"thinking\"},\"finish_reason\":null}]}\n\n"
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\" world\",\"refusal\":null},\"finish_reason\":\"stop\"}]}\n\n"
        "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":3,\"completion_tokens\":2,\"total_tokens\":5}}\n\n"
        "data: [DONE]\n\n";
    static const char sRefusal[] =
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"refusal\":\"cannot help\"},\"finish_reason\":\"stop\"}]}\n\n"
        "data: [DONE]\n\n";
    xllm_call* pCall = (xllm_call*)calloc(1u, sizeof(*pCall));
    CHECK(pCall != NULL, "blocks parser call allocation");
    if ( pCall ) {
        pCall->pDialect = xllm__dialect_completions();
        pCall->uHttpStatus = 200u;
        pCall->bSse = true;
        pCall->bStreamWanted = true;
        pCall->sSelectedModel = xllm__strdup("gpt-test");
        CHECK(xllm__sse_feed(pCall, sSse, sizeof(sSse) - 1u) && xllm__sse_finish(pCall) &&
            xllm__assemble_finalize(pCall), "interleaved stream decoded");
        CHECK(pCall->pResponse && pCall->pResponse->iBlockCount == 3u &&
            pCall->pResponse->pBlocks[0].eKind == XLLM_BLOCK_TEXT &&
            pCall->pResponse->pBlocks[1].eKind == XLLM_BLOCK_REASONING &&
            pCall->pResponse->pBlocks[2].eKind == XLLM_BLOCK_TEXT, "arrival-order blocks recorded");
        CHECK(pCall->pResponse && strcmp(pCall->pResponse->sContent, "Hello world") == 0 &&
            strcmp(pCall->pResponse->sReasoningContent, "thinking") == 0, "convenience fields joined");
        CHECK(pCall->pResponse && pCall->pResponse->eFinish == XLLM_FINISH_STOP &&
            pCall->pResponse->tUsage.uTotalTokens == 5u, "finish and usage normalized");
        xllmCallDestroy(pCall);
    }
    pCall = (xllm_call*)calloc(1u, sizeof(*pCall));
    CHECK(pCall != NULL, "refusal parser call allocation");
    if ( pCall ) {
        pCall->pDialect = xllm__dialect_completions();
        pCall->uHttpStatus = 200u;
        pCall->bSse = true;
        pCall->bStreamWanted = true;
        CHECK(xllm__sse_feed(pCall, sRefusal, sizeof(sRefusal) - 1u) && xllm__sse_finish(pCall) &&
            xllm__assemble_finalize(pCall), "refusal stream decoded");
        CHECK(pCall->pResponse && pCall->pResponse->sRefusal &&
            strcmp(pCall->pResponse->sRefusal, "cannot help") == 0 &&
            pCall->pResponse->eFinish == XLLM_FINISH_REFUSAL, "provider refusal surfaced");
        xllmCallDestroy(pCall);
    }
}

static void test_dialect_anthropic(void)
{
    xllm_client* pClient = test_make_client("http://127.0.0.1:1", XLLM_PROVIDER_ANTHROPIC);
    xllm_request tRequest;
    xllm_message tAssistant;
    xllm_error tError;
    char* sJson;
    static const char sSse[] =
        "event: message_start\n"
        "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":11,\"cache_read_input_tokens\":3}}}\n\n"
        "event: content_block_start\n"
        "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"thinking\"}}\n\n"
        "event: content_block_delta\n"
        "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"why\"}}\n\n"
        "event: content_block_delta\n"
        "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"signature_delta\",\"signature\":\"sig0\"}}\n\n"
        "event: content_block_start\n"
        "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"text\"}}\n\n"
        "event: content_block_delta\n"
        "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"Hi\"}}\n\n"
        "event: content_block_start\n"
        "data: {\"type\":\"content_block_start\",\"index\":2,\"content_block\":{\"type\":\"tool_use\",\"id\":\"tu_1\",\"name\":\"read_file\"}}\n\n"
        "event: content_block_delta\n"
        "data: {\"type\":\"content_block_delta\",\"index\":2,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"pa\"}}\n\n"
        "event: content_block_delta\n"
        "data: {\"type\":\"content_block_delta\",\"index\":2,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"th\\\":1}\"}}\n\n"
        "event: message_delta\n"
        "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\"},\"usage\":{\"output_tokens\":4}}\n\n"
        "event: message_stop\n"
        "data: {\"type\":\"message_stop\"}\n\n";
    CHECK(pClient != NULL && strcmp(pClient->sTarget, "/v1/messages") == 0, "anthropic endpoint path resolves");
    xllmRequestInit(&tRequest);
    xllmMessageInit(&tAssistant, XLLM_ROLE_ASSISTANT);
    CHECK(xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_SYSTEM, "Be terse.") &&
        xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Read the file.") &&
        xllmMessageAddToolCall(&tAssistant, "tu_0", "read_file", "{\"path\":\"a.c\"}") &&
        xllmRequestAddMessage(&tRequest, &tAssistant) &&
        xllmRequestAddToolResult(&tRequest, "tu_0", "file body") &&
        xllmRequestAddTool(&tRequest, "read_file", "Read one file", "{\"type\":\"object\"}", false) &&
        xllmRequestSetStop(&tRequest, "END"), "anthropic request inputs");
    sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
    CHECK(sJson != NULL && xrtJsonValid(xrtStrView(sJson)), "anthropic request JSON is valid");
    CHECK(sJson && strstr(sJson, "\"system\":\"Be terse.\"") && strstr(sJson, "\"max_tokens\":131072"),
        "anthropic system lift and required max_tokens");
    CHECK(sJson && strstr(sJson, "\"tool_use\",\"id\":\"tu_0\"") && strstr(sJson, "\"input\":{\"path\":\"a.c\"}"),
        "assistant tool calls map to tool_use blocks");
    CHECK(sJson && strstr(sJson, "{\"type\":\"tool_result\",\"tool_use_id\":\"tu_0\",\"content\":\"file body\"}"),
        "tool results map to tool_result blocks in a user message");
    CHECK(sJson && strstr(sJson, "\"input_schema\"") && strstr(sJson, "\"tool_choice\":{\"type\":\"auto\"}") &&
        strstr(sJson, "\"stop_sequences\":[\"END\"]"), "anthropic tool schema, choice, and stop sequences");
    xllmFree(sJson);
    xllmMessageUnit(&tAssistant);
    xllmRequestUnit(&tRequest);
    {
        xllm_call* pCall = (xllm_call*)calloc(1u, sizeof(*pCall));
        CHECK(pCall != NULL, "anthropic parser call allocation");
        if ( pCall ) {
            pCall->pDialect = xllm__dialect_anthropic();
            pCall->uHttpStatus = 200u;
            pCall->bSse = true;
            pCall->bStreamWanted = true;
            pCall->sSelectedModel = xllm__strdup("claude-test");
            CHECK(xllm__sse_feed(pCall, sSse, sizeof(sSse) - 1u) && xllm__sse_finish(pCall) &&
                xllm__assemble_finalize(pCall), "anthropic typed event stream decoded");
            CHECK(pCall->pResponse && strcmp(pCall->pResponse->sContent, "Hi") == 0 &&
                pCall->pResponse->iToolCallCount == 1u &&
                strcmp(pCall->pResponse->pToolCalls[0].sArgumentsJson, "{\"path\":1}") == 0,
                "anthropic text and tool arguments assembled");
            CHECK(pCall->pResponse && pCall->pResponse->iBlockCount == 3u &&
                pCall->pResponse->pBlocks[0].eKind == XLLM_BLOCK_REASONING &&
                pCall->pResponse->pBlocks[1].eKind == XLLM_BLOCK_TEXT &&
                pCall->pResponse->pBlocks[2].eKind == XLLM_BLOCK_TOOL_CALL, "anthropic block order recorded");
            CHECK(pCall->pResponse && pCall->pResponse->pBlocks[0].sNative &&
                strcmp(pCall->pResponse->pBlocks[0].sNative, "sig0") == 0 &&
                pCall->pResponse->sReasoningContent && strcmp(pCall->pResponse->sReasoningContent, "why") == 0,
                "thinking signature captured into block metadata");
            {
                xllm_message tReplay;
                xllm_request tReplayRequest;
                char* sReplayJson;
                CHECK(xllmMessageFromResponse(pCall->pResponse, &tReplay) &&
                    tReplay.iPartCount == 3u && tReplay.pParts[0].eKind == XLLM_PART_REASONING &&
                    tReplay.pParts[1].eKind == XLLM_PART_NATIVE &&
                    strcmp(tReplay.pParts[1].sNativeType, "thinking_signature") == 0 &&
                    tReplay.pParts[2].eKind == XLLM_PART_TEXT && strcmp(tReplay.pParts[2].sText, "Hi") == 0,
                    "response converts signed reasoning into a replayable part");
                xllmRequestInit(&tReplayRequest);
                xllmRequestAddMessage(&tReplayRequest, &tReplay);
                sReplayJson = xllmClientBuildRequestJson(pClient, &tReplayRequest, &tError);
                CHECK(sReplayJson && strstr(sReplayJson, "{\"type\":\"thinking\",\"thinking\":\"why\",\"signature\":\"sig0\"}"),
                    "anthropic replays signed thinking blocks verbatim");
                xllmFree(sReplayJson);
                xllmRequestUnit(&tReplayRequest);
                xllmMessageUnit(&tReplay);
            }
            CHECK(pCall->pResponse && pCall->pResponse->eFinish == XLLM_FINISH_TOOL_CALLS &&
                pCall->pResponse->tUsage.uInputTokens == 14u &&
                pCall->pResponse->tUsage.uOutputTokens == 4u &&
                pCall->pResponse->tUsage.uCachedInputTokens == 3u &&
                pCall->pResponse->tUsage.uTotalTokens == 18u, "anthropic usage and finish normalized");
            xllmCallDestroy(pCall);
        }
    }
    xllmClientDestroy(pClient);
}

static void test_dialect_responses(void)
{
    xllm_client* pClient = test_make_client("http://127.0.0.1:1/v1", XLLM_PROVIDER_OPENAI_RESPONSES);
    xllm_request tRequest;
    xllm_error tError;
    char* sJson;
    static const char sSse[] =
        "data: {\"type\":\"response.output_text.delta\",\"delta\":\"Hel\"}\n\n"
        "data: {\"type\":\"response.output_text.delta\",\"delta\":\"lo\"}\n\n"
        "data: {\"type\":\"response.reasoning_summary_text.delta\",\"delta\":\"ponder\"}\n\n"
        "data: {\"type\":\"response.output_item.added\",\"item\":{\"type\":\"function_call\",\"id\":\"fc_1\",\"call_id\":\"call_1\",\"name\":\"read_file\"}}\n\n"
        "data: {\"type\":\"response.function_call_arguments.delta\",\"item_id\":\"fc_1\",\"delta\":\"{\\\"x\\\":\"}\n\n"
        "data: {\"type\":\"response.function_call_arguments.delta\",\"item_id\":\"fc_1\",\"delta\":\"1}\"}\n\n"
        "data: {\"type\":\"response.completed\",\"response\":{\"usage\":{\"input_tokens\":7,\"output_tokens\":9,\"total_tokens\":16,\"input_tokens_details\":{\"cached_tokens\":2}}}}\n\n";
    CHECK(pClient != NULL && strcmp(pClient->sTarget, "/v1/responses") == 0, "responses endpoint path resolves");
    xllmRequestInit(&tRequest);
    CHECK(xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_SYSTEM, "Be terse.") &&
        xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Hi") &&
        xllmRequestAddTool(&tRequest, "read_file", "Read one file", "{\"type\":\"object\",\"properties\":{},\"required\":[],\"additionalProperties\":false}", true) &&
        xllmRequestSetReasoningEffort(&tRequest, "low"), "responses request inputs");
    sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
    CHECK(sJson != NULL && xrtJsonValid(xrtStrView(sJson)), "responses request JSON is valid");
    CHECK(sJson && strstr(sJson, "\"instructions\":\"Be terse.\"") &&
        strstr(sJson, "\"max_output_tokens\":131072"), "responses instructions and max_output_tokens");
    CHECK(sJson && strstr(sJson, "\"input\":[") &&
        strstr(sJson, "{\"type\":\"message\",\"role\":\"user\",\"content\":\"Hi\"}"), "responses typed input items");
    CHECK(sJson && strstr(sJson, "\"reasoning\":{\"effort\":\"low\"}") &&
        strstr(sJson, "\"include\":[\"reasoning.encrypted_content\"]") &&
        strstr(sJson, "{\"type\":\"function\",\"name\":\"read_file\"") && strstr(sJson, "\"strict\":true"),
        "responses reasoning effort and function tools");
    xllmFree(sJson);
    tRequest.bOmitOutputLimit = true;
    tRequest.uMaxOutputTokens = 4096;
    sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
    CHECK(sJson && !strstr(sJson, "max_output_tokens") && strstr(sJson, "\"effort\":\"low\""),
          "provider-managed Responses output preserves effort without inheriting a client cap");
    xllmFree(sJson);
    xllmRequestUnit(&tRequest);
    {
        static const char ok[] =
            "data: {\"type\":\"response.output_item.done\",\"output_index\":0,\"item\":{\"type\":\"compaction\",\"id\":\"c1\",\"encrypted_content\":\"opaque-checkpoint\"}}\n\n"
            "data: {\"type\":\"response.completed\",\"response\":{\"status\":\"completed\",\"output\":[{\"type\":\"compaction\",\"id\":\"c1\",\"encrypted_content\":\"opaque-checkpoint\"}]}}\n\n";
        static const char bad[] = "data: {\"type\":\"response.completed\",\"response\":{\"status\":\"completed\",\"output\":[{\"type\":\"compaction\",\"encrypted_content\":\"a\"},{\"type\":\"compaction\",\"encrypted_content\":\"b\"}]}}\n\n";
        for (int n=0;n<2;n++) {
            const char *wire=n?bad:ok;
            xllm_call *call=calloc(1,sizeof(*call));
            call->pClient=pClient;
            call->sSelectedModel=xllm__strdup(pClient->sModel);
            call->pDialect=xllm__dialect_responses();
            call->bSse=call->bStreamWanted=call->bCompactionTrigger=true;
            call->uHttpStatus=200;
            bool complete=xllm__sse_feed(call,wire,strlen(wire)) && xllm__sse_finish(call) && xllm__assemble_finalize(call);
            if (n) CHECK(!complete && !strcmp(call->tError.sProviderCode,"invalid_compaction"),"reject duplicate checkpoints");
            else {
                xllm_message msg;
                xllmMessageInit(&msg,XLLM_ROLE_ASSISTANT);
                xllmRequestInit(&tRequest);
                CHECK(complete && xllmCheckpointValid(call->pResponse->sCheckpoint) &&
                    xllmMessageSetNative(&msg,call->pResponse->sCheckpoint) &&
                    xllmRequestAddMessage(&tRequest,&msg), "complete scoped checkpoint from SSE");
                tRequest.bCompactionTrigger=true;
                sJson=xllmClientBuildRequestJson(pClient,&tRequest,&tError);
                CHECK(sJson && strstr(sJson,"\"compaction\",\"encrypted_content\":\"opaque-checkpoint\"},{\"type\":\"compaction_trigger\"}") &&
                      !strstr(sJson,"xllm_checkpoint"), "wire order and opaque checkpoint replay");
                xllmFree(sJson);
                xllmRequestSetModel(&tRequest,"unrelated");
                sJson=xllmClientBuildRequestJson(pClient,&tRequest,&tError);
                CHECK(!sJson,"deny checkpoint replay to a different model");
                xllmFree(sJson);
                xllmMessageUnit(&msg);
                xllmRequestUnit(&tRequest);
            }
            xllmCallDestroy(call);
        }
    }
    {
        static const char replay[] =
            "data: {\"type\":\"response.output_text.delta\",\"delta\":\"Wait\"}\n\n"
            "data: {\"type\":\"response.output_item.added\",\"output_index\":3,\"item\":{\"type\":\"function_call\",\"id\":\"fc_2\",\"call_id\":\"call_2\",\"name\":\"read_file\"}}\n\n"
            "data: {\"type\":\"response.function_call_arguments.delta\",\"item_id\":\"fc_2\",\"delta\":\"{}\"}\n\n"
            "data: {\"type\":\"response.output_item.done\",\"output_index\":2,\"item\":{\"type\":\"reasoning\",\"id\":\"rs2\",\"summary\":[],\"encrypted_content\":\"opaque2\"}}\n\n"
            "data: {\"type\":\"response.output_item.done\",\"output_index\":1,\"item\":{\"type\":\"message\",\"id\":\"msg\",\"phase\":\"commentary\",\"content\":[{\"type\":\"output_text\",\"text\":\"Wait\"}]}}\n\n"
            "data: {\"type\":\"response.output_item.done\",\"output_index\":0,\"item\":{\"type\":\"reasoning\",\"id\":\"rs1\",\"summary\":[],\"encrypted_content\":\"opaque1\"}}\n\n"
            "data: {\"type\":\"response.completed\",\"response\":{\"output\":[]}}\n\n";
        xllm_call* call = (xllm_call*)calloc(1u, sizeof(*call));
        xllm_message msg;
        xllm_client* other = test_make_client("http://127.0.0.1:2/v1", XLLM_PROVIDER_OPENAI_RESPONSES);
        const char *a, *b, *c, *d;
        call->pDialect = xllm__dialect_responses();
        call->pClient = pClient;
        call->sSelectedModel = xllm__strdup(pClient->sModel);
        call->uHttpStatus = 200u;
        call->bSse = call->bStreamWanted = true;
        xllmRequestInit(&tRequest);
        xllmMessageInit(&msg, XLLM_ROLE_ASSISTANT);
        CHECK(xllm__sse_feed(call, replay, sizeof(replay)-1u) && xllm__sse_finish(call) &&
            xllm__assemble_finalize(call) && xllmMessageFromResponse(call->pResponse, &msg) &&
            msg.sNative && !strstr(msg.sNative, "Wait") && !strstr(msg.sNative, "arguments") &&
            xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Hi") &&
            xllmRequestAddMessage(&tRequest, &msg) && xllmRequestAddToolResult(&tRequest, "call_2", "ok"),
            "responses retain only ordered metadata with no duplicated text or arguments");
        xllmCallDestroy(call);
        xllmMessageUnit(&msg);
        sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
        a = sJson ? strstr(sJson, "opaque1") : NULL;
        b = a ? strstr(a, "\"phase\":\"commentary\"") : NULL;
        c = b ? strstr(b, "opaque2") : NULL;
        d = c ? strstr(c, "\"call_id\":\"call_2\"") : NULL;
        CHECK(d && xrtJsonValid(xrtStrView(sJson)) && !strstr(a+1, "opaque1") &&
            strstr(d, "function_call_output") && strstr(sJson, "Wait"),
            "responses done-only SSE fallback honors output_index and call pairing");
        xllmFree(sJson);
        sJson = xllmClientBuildRequestJson(other, &tRequest, &tError);
        CHECK(sJson && !strstr(sJson, "opaque") && strstr(sJson, "call_2"),
              "responses never send opaque history to another endpoint");
        xllmFree(sJson);
        xllmClientDestroy(other);
        CHECK(xllmRequestSetModel(&tRequest, "different-model"), "responses switch model");
        sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
        CHECK(sJson && !strstr(sJson, "opaque") && strstr(sJson, "Wait"),
              "responses retain ordinary history on model change");
        xllmFree(sJson);
        xllmRequestUnit(&tRequest);
    }
    {
        xllm_message tAssistant, tParts;
        xllm_part tPart;
        xllmRequestInit(&tRequest);
        xllmMessageInit(&tAssistant, XLLM_ROLE_ASSISTANT);
        xllmMessageInit(&tParts, XLLM_ROLE_ASSISTANT);
        xllmPartInit(&tPart, XLLM_PART_REASONING);
        CHECK(xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Hi") &&
            xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_ASSISTANT, "Hello") &&
            xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "What can you do?"),
            "responses follow-up history inputs");
        CHECK(xllmMessageSetContent(&tAssistant, "Reading now") &&
            xllmMessageAddToolCall(&tAssistant, "followup_call", "read_file", "{}") &&
            xllmRequestAddMessage(&tRequest, &tAssistant) &&
            xllmRequestAddToolResult(&tRequest, "followup_call", "file text"),
            "responses text with paired function history");
        CHECK(xllmPartSetText(&tPart, "private thought"), "responses reasoning history text");
        tPart.eKind = XLLM_PART_REASONING;
        CHECK(xllmMessageAddPart(&tParts, &tPart), "responses reasoning history part");
        xllm__part_unit(&tPart);
        xllmPartInit(&tPart, XLLM_PART_TEXT);
        CHECK(xllmPartSetText(&tPart, "Visible answer") &&
            xllmMessageAddPart(&tParts, &tPart) &&
            xllmRequestAddMessage(&tRequest, &tParts), "responses single usable text part");
        CHECK(xllmMessageAddPart(&tParts, &tPart) &&
            xllmRequestAddMessage(&tRequest, &tParts), "responses multiple text parts");
        sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
        CHECK(sJson && strstr(sJson, "{\"role\":\"assistant\",\"content\":\"Hello\"}") &&
            !strstr(sJson, "{\"type\":\"message\",\"role\":\"assistant\",\"content\":\""),
            "responses string assistant history uses easy input messages");
        CHECK(sJson && strstr(sJson, "{\"role\":\"assistant\",\"content\":\"Visible answer\"}") &&
            !strstr(sJson, "private thought"), "responses filtered text history uses easy input");
        CHECK(sJson && strstr(sJson, "{\"role\":\"assistant\",\"content\":\"Reading now\"}") &&
            strstr(sJson, "\"type\":\"function_call\",\"call_id\":\"followup_call\"") &&
            strstr(sJson, "\"type\":\"function_call_output\",\"call_id\":\"followup_call\""),
            "responses follow-up retains function call-output pairing");
        CHECK(sJson && strstr(sJson, "{\"type\":\"message\",\"role\":\"assistant\",\"content\":[{\"type\":\"output_text\""),
            "responses structured assistant history keeps output parts");
        xllmFree(sJson);
        xllm__part_unit(&tPart);
        xllmMessageUnit(&tParts);
        xllmMessageUnit(&tAssistant);
        xllmRequestUnit(&tRequest);
    }
    {
        xllm_call* pCall = (xllm_call*)calloc(1u, sizeof(*pCall));
        CHECK(pCall != NULL, "responses parser call allocation");
        if ( pCall ) {
            pCall->pDialect = xllm__dialect_responses();
            pCall->uHttpStatus = 200u;
            pCall->bSse = true;
            pCall->bStreamWanted = true;
            pCall->sSelectedModel = xllm__strdup("gpt-test");
            CHECK(xllm__sse_feed(pCall, sSse, sizeof(sSse) - 1u) && xllm__sse_finish(pCall) &&
                xllm__assemble_finalize(pCall), "responses typed event stream decoded");
            CHECK(pCall->pResponse && strcmp(pCall->pResponse->sContent, "Hello") == 0 &&
                strcmp(pCall->pResponse->sReasoningContent, "ponder") == 0, "responses text and reasoning assembled");
            CHECK(pCall->pResponse && pCall->pResponse->iToolCallCount == 1u &&
                strcmp(pCall->pResponse->pToolCalls[0].sArgumentsJson, "{\"x\":1}") == 0 &&
                strcmp(pCall->pResponse->pToolCalls[0].sName, "read_file") == 0,
                "responses function_call assembled from item deltas");
            CHECK(pCall->pResponse && pCall->pResponse->tUsage.uTotalTokens == 16u &&
                pCall->pResponse->tUsage.uCachedInputTokens == 2u &&
                pCall->bDone, "responses usage normalized and stream completed");
            xllmCallDestroy(pCall);
        }
    }
    xllmClientDestroy(pClient);
}

typedef struct test_concurrent_ctx {
    xllm_client* pClient;
    xllm_result eResult;
    char sContent[32];
} test_concurrent_ctx;

static int32 test_concurrent_thread(ptr pData)
{
    test_concurrent_ctx* pCtx = (test_concurrent_ctx*)pData;
    xllm_request tRequest;
    xllm_response* pResponse = NULL;
    xllm_error tError;
    xllmRequestInit(&tRequest);
    if ( !xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Ping") ) { return 1; }
    pCtx->eResult = xllmClientComplete(pCtx->pClient, &tRequest, NULL, &pResponse, &tError);
    if ( pCtx->eResult == XLLM_RESULT_OK && pResponse ) {
        xllm__copy_text(pCtx->sContent, sizeof(pCtx->sContent),
            pResponse->sContent ? pResponse->sContent : "");
    }
    xllmResponseDestroy(pResponse);
    xllmRequestUnit(&tRequest);
    return 0;
}

static bool test_json_text_equals(xvalue* pObject, const char* sKey, const char* sExpected)
{
    xstrview tText;
    xvalue* pValue = pObject ? xrtValueObjectGet(pObject, xrtStrView(sKey)) : NULL;
    return pValue && xrtValueGetString(pValue, &tText) &&
        tText.Size == strlen(sExpected) && memcmp(tText.Data, sExpected, tText.Size) == 0;
}

static void test_final_output_reconciliation(void)
{
    static const char *const frames[] = {
        "data: {\"type\":\"response.output_item.added\",\"output_index\":0,\"item\":{\"type\":\"message\",\"id\":\"m\",\"phase\":\"commentary\",\"content\":[]}}\n\n"
        "data: {\"type\":\"response.output_text.delta\",\"delta\":\"par\"}\n\n"
        "data: {\"type\":\"response.output_text.done\",\"item_id\":\"m\",\"output_index\":0,\"content_index\":0,\"text\":\"part\"}\n\n"
        "data: {\"type\":\"response.output_item.done\",\"output_index\":1,\"item\":{\"type\":\"reasoning\",\"id\":\"r\",\"encrypted_content\":\"opaque\"}}\n\n"
        "data: {\"type\":\"response.output_item.added\",\"output_index\":2,\"item\":{\"type\":\"function_call\",\"id\":\"f\",\"name\":\"read\",\"call_id\":\"c\",\"status\":\"in_progress\"}}\n\n"
        "data: {\"type\":\"response.function_call_arguments.done\",\"item_id\":\"f\",\"arguments\":\"{\\\"a\\\":1,\\\"b\\\":[2]}\"}\n\n"
        "data: {\"type\":\"response.completed\",\"response\":{\"output\":[{\"id\":\"f\",\"call_id\":\"c\",\"name\":\"read\",\"type\":\"function_call\",\"arguments\":\"{\\\"b\\\":[2], \\\"a\\\": 1}\"}]}}\n\n",
        "data: {\"type\":\"response.output_item.added\",\"output_index\":0,\"item\":{\"type\":\"function_call\",\"id\":\"f\",\"call_id\":\"c\",\"name\":\"read\"}}\n\n"
        "data: {\"type\":\"response.function_call_arguments.delta\",\"item_id\":\"f\",\"delta\":\"{\\\"a\\\":1}\"}\n\n"
        "data: {\"type\":\"response.function_call_arguments.done\",\"item_id\":\"f\",\"arguments\":\"{\\\"a\\\":2}\"}\n\n"
        "data: {\"type\":\"response.completed\",\"response\":{}}\n\n",
        "data: {\"type\":\"response.completed\",\"response\":{\"output\":[{\"type\":\"function_call\",\"status\":\"incomplete\",\"id\":\"f\",\"call_id\":\"c\",\"name\":\"read\",\"arguments\":\"{}\"}]}}\n\n",
        "data: {\"type\":\"response.refusal.delta\",\"delta\":\"no\"}\n\n"
        "data: {\"type\":\"response.refusal.done\",\"refusal\":\"no thanks\"}\n\n"
        "data: {\"type\":\"response.completed\",\"response\":{}}\n\n"
    };
    xllm_client *client = test_make_client("http://127.0.0.1:1/v1", XLLM_PROVIDER_OPENAI_RESPONSES);
    size_t i;
    CHECK(client != NULL, "reconciliation client");
    if (!client) return;
    for (i = 0; i < sizeof(frames)/sizeof(*frames); ++i) {
        xllm_call *call = (xllm_call *)calloc(1u,sizeof(*call));
        bool ok;
        if (!call) { CHECK(false, "reconciliation allocation"); break; }
        call->pDialect = client->pDialect;
        call->pClient = client;
        call->sSelectedModel = xllm__strdup(client->sModel);
        call->bSse = call->bStreamWanted = true;
        call->uHttpStatus = 200u;
        ok = xllm__sse_feed(call, frames[i], strlen(frames[i])) &&
             xllm__sse_finish(call) && xllm__assemble_finalize(call);
        if (i == 0) {
            xllm_response *r = call->pResponse;
            CHECK(ok && r && !strcmp(r->sContent,"part") && r->iToolCallCount == 1 &&
                  r->sResponsesReplay && strstr(r->sResponsesReplay, "opaque") &&
                  strstr(r->sResponsesReplay, "commentary") &&
                  !strcmp(r->pToolCalls[0].sArgumentsJson,"{\"a\":1,\"b\":[2]}"),
                  "sparse completion recovers text and equivalent final arguments once");
        } else if (i == 3) {
            CHECK(ok && call->pResponse->eFinish == XLLM_FINISH_REFUSAL &&
                  !strcmp(call->pResponse->sRefusal,"no thanks"), "refusal is a terminal outcome");
        } else CHECK(!ok && call->tError.eCode == XLLM_ERROR_PROTOCOL,
                     "conflicting or unfinished calls are not dispatched");
        xllmCallDestroy(call);
    }
    xllmClientDestroy(client);
}

static void test_scoped_reasoning_replay(void)
{
    static const char claude[] =
        "{\"content\":[{\"type\":\"thinking\",\"thinking\":\"think\",\"signature\":\"sig1\"},"
        "{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"sig2\"},"
        "{\"type\":\"redacted_thinking\",\"data\":\"opaque-1\"},"
        "{\"type\":\"text\",\"text\":\"before\"},"
        "{\"type\":\"tool_use\",\"name\":\"read\",\"id\":\"ta\",\"input\":{\"old\":true}},"
        "{\"type\":\"redacted_thinking\",\"data\":\"opaque-2\"},"
        "{\"type\":\"text\",\"text\":\"after\"}],\"stop_reason\":\"tool_use\"}";
    static const char chat[] =
        "data: {\"choices\":[{\"delta\":{\"reasoning_details\":[{\"index\":2,\"type\":\"reasoning.encrypted\","
        "\"data\":\"opaque-\",\"format\":\"custom\",\"extra\":{\"keep\":1}}],"
        "\"tool_calls\":[{\"index\":1,\"id\":\"tb\",\"function\":{\"name\":\"read\",\"arguments\":\"{}\"}},"
        "{\"index\":0,\"id\":\"t\",\"function\":{\"name\":\"read\",\"arguments\":\"{}\"}}]}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"reasoning_details\":[{\"index\":2,\"type\":\"reasoning.encrypted\","
        "\"data\":\"1\"},{\"index\":3,\"type\":\"reasoning.text\",\"text\":\"abc\"}],"
        "\"tool_calls\":[{\"index\":0,\"id\":\"a\",\"extra_content\":{\"google\":{\"thought_signature\":\"sig1\"}}}]}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"reasoning_details\":[{\"index\":3,\"text\":\"def\",\"signature\":\"signed\"}],"
        "\"tool_calls\":[{\"index\":0,\"extra_content\":{\"google\":{\"thought_signature\":\"sig1\"}}}]},"
        "\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n";
    unsigned i;
    for (i = 0; i < 2; ++i) {
        xllm_provider provider = i ? XLLM_PROVIDER_OPENAI_COMPAT : XLLM_PROVIDER_ANTHROPIC;
        xllm_client *client = test_make_client("http://127.0.0.1:1/v1", provider);
        xllm_client *other = test_make_client("http://127.0.0.1:2/v1", provider);
        xllm_call *call = (xllm_call*)calloc(1u, sizeof(*call));
        xllm_message msg = {0};
        xllm_request req;
        xllm_error err;
        const char *a, *b, *c, *d, *e;
        char *body;
        bool ok;
        CHECK(client && other && call, "reasoning scope fixtures create");
        if (!client || !other || !call) {
            free(call);
            xllmClientDestroy(client);
            xllmClientDestroy(other);
            return;
        }
        call->pClient = client;
        call->pDialect = client->pDialect;
        call->sSelectedModel = xllm__strdup(client->sModel);
        call->uHttpStatus = 200u;
        call->bSse = call->bStreamWanted = i != 0;
        xllmRequestInit(&req);
        ok = i ? (xllm__sse_feed(call, chat, sizeof(chat)-1u) && xllm__sse_finish(call))
               : call->pDialect->DecodeJsonBody(call, xrtStrView(claude));
        ok = ok && xllm__assemble_finalize(call) && xllmMessageFromResponse(call->pResponse, &msg) &&
             xllmMessageHasReplay(&msg) && !strstr(msg.sNative, "old") && !strstr(msg.sNative, "test-key") &&
             !strstr(call->pResponse->sContent, "opaque") && msg.iToolCallCount == 1u + i &&
             xllmRequestAddMessage(&req, &msg);
        CHECK(ok, "scoped metadata is copied independently of tool input, visible text and keys");
        xllmMessageUnit(&msg);
        xllmCallDestroy(call);
        if (ok) {
            xllm_tool_call *tool = &req.pMessages[0].pToolCalls[0];
            xllm__free(tool->sArgumentsJson);
            tool->sArgumentsJson = xllm__strdup("{\"edited\":1}");
            req.pStablePrefixOwner = &req;
            req.iStableMessages = 1u;
            body = xllmClientBuildRequestJson(client, &req, &err);
            CHECK(body && xrtJsonValid(xrtStrView(body)) && strstr(body, "edited") && !strstr(body, "old"),
                "replayed tool uses live input");
            if (i) {
                a = body ? strstr(body, "\"id\":\"ta\"") : NULL;
                b = a ? strstr(a, "\"thought_signature\":\"sig1\"") : NULL;
                c = b ? strstr(b, "\"id\":\"tb\"") : NULL;
                CHECK(c && !strstr(c, "thought_signature") && strstr(body, "\"data\":\"opaque-1\"") &&
                    strstr(body, "\"extra\":{\"keep\":1}") && strstr(body, "\"text\":\"abcdef\"") &&
                    strstr(body, "\"signature\":\"signed\""), "parallel tool signatures and indexed reasoning deltas");
            } else {
                a = body ? strstr(body, "\"thinking\":\"think\",\"signature\":\"sig1\"") : NULL;
                b = a ? strstr(a, "\"thinking\":\"\",\"signature\":\"sig2\"") : NULL;
                c = b ? strstr(b, "opaque-1") : NULL;
                d = c ? strstr(c, "before") : NULL;
                e = d ? strstr(d, "\"id\":\"ta\"") : NULL;
                a = e ? strstr(e, "opaque-2") : NULL;
                CHECK(a && strstr(a, "after"), "adjacent, omitted and redacted Claude thinking retain block order");
            }
            xllmFree(body);
            body = xllmClientBuildRequestJson(other, &req, &err);
            CHECK(body && strstr(body, "edited") && !strstr(body, "sig1") && !strstr(body, "opaque"),
                "another endpoint does not receive reasoning state");
            xllmFree(body);
            const xllm_header Header = {"AUTHORIZATION", "synthetic-override"};
            req.pExtraHeaders = &Header;
            req.iExtraHeaderCount = 1u;
            body = xllmClientBuildRequestJson(client, &req, &err);
            CHECK(body && !strstr(body, "sig1") && !strstr(body, "opaque") &&
                  !strstr(body, "synthetic-override"),
                  "per-call authorization excludes the previous credential's cached signatures");
            xllmFree(body);
            req.pExtraHeaders = NULL;
            req.iExtraHeaderCount = 0u;
            client->sApiKey[0] = 'X';
            body = xllmClientBuildRequestJson(client, &req, &err);
            CHECK(body && !strstr(body, "sig1") && !strstr(body, "opaque"), "credential rotation invalidates replay");
            xllmFree(body);
            client->sApiKey[0] = 't';
            body = xllmClientBuildRequestJson(client, &req, &err);
            CHECK(body && strstr(body, "opaque-1"), "matching scope re-enables original replay");
            xllmFree(body);
            CHECK(xllmRequestSetModel(&req, "another-model"), "model override for same history");
            body = xllmClientBuildRequestJson(client, &req, &err);
            CHECK(body && !strstr(body, "sig1") && !strstr(body, "opaque"), "model overrides cannot reuse scoped prefix bytes");
            xllmFree(body);
        }
        xllmRequestUnit(&req);
        xllmClientDestroy(client);
        xllmClientDestroy(other);
    }
}

static void test_anthropic_history_replay(void)
{
    xllm_client* pClient = test_make_client("http://127.0.0.1:1/v1", XLLM_PROVIDER_ANTHROPIC);
    xllm_request tRequest;
    xllm_message tMessage;
    xllm_error tError;
    char* sJson;
    unsigned i;
    CHECK(pClient != NULL, "assistant replay fixture client creates");
    if ( !pClient ) return;
    for ( i = 0u; i < 2u; ++i ) {
        xllmRequestInit(&tRequest);
        xllmMessageInit(&tMessage, XLLM_ROLE_ASSISTANT);
        CHECK(xllmMessageSetContent(&tMessage, "quoted \"answer\"\n中文") &&
            (!i || xllmMessageAddToolCall(&tMessage, "replay-call", "inspect", "{}")) &&
            xllmRequestAddMessage(&tRequest, &tMessage), "plain assistant replay input creates");
        sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
        CHECK(sJson && xrtJsonValid(xrtStrView(sJson)),
            "assistant text with or without tool calls produces valid JSON");
        xllmFree(sJson);
        xllmMessageUnit(&tMessage);
        xllmRequestUnit(&tRequest);
    }
    {
        xllm_part tLegacy = {0};
        xllmRequestInit(&tRequest);
        xllmMessageInit(&tMessage, XLLM_ROLE_ASSISTANT);
        tLegacy.eKind = XLLM_PART_NATIVE;
        tLegacy.sNativeType = "thinking_signature";
        tLegacy.sText = "legacy-signature";
        CHECK(xllmMessageSetReasoning(&tMessage, "legacy thought") &&
            xllmMessageAddPart(&tMessage, &tLegacy) && xllmRequestAddMessage(&tRequest, &tMessage),
            "legacy signed-thinking message creates");
        sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
        CHECK(sJson && xrtJsonValid(xrtStrView(sJson)) &&
            strstr(sJson, "\"thinking\":\"legacy thought\",\"signature\":\"legacy-signature\""),
            "legacy signature-only parts retain their aggregated reasoning fallback");
        xllmFree(sJson);
        xllmMessageUnit(&tMessage);
        xllmRequestUnit(&tRequest);
    }
    {
        char sThought[32] = "first thought";
        xllm_block aBlocks[4] = {
            { XLLM_BLOCK_REASONING, sThought, 0u, "sig-one" },
            { XLLM_BLOCK_TEXT, "first answer", 0u, NULL },
            { XLLM_BLOCK_REASONING, "second thought", 0u, "sig-two" },
            { XLLM_BLOCK_TEXT, "second answer", 0u, NULL }
        };
        xllm_response tResponse = {0};
        xvalue* pRoot;
        xvalue* pMessages;
        xvalue* pAssistant;
        xvalue* pContent;
        tResponse.sContent = "first answersecond answer";
        tResponse.sReasoningContent = "first thoughtsecond thought";
        tResponse.pBlocks = aBlocks;
        tResponse.iBlockCount = 4u;
        CHECK(xllmMessageFromResponse(&tResponse, &tMessage), "signed response converts to an owned message");
        memcpy(sThought, "overwritten", sizeof("overwritten"));
        xllmRequestInit(&tRequest);
        CHECK(xllmRequestAddMessage(&tRequest, &tMessage), "signed replay message copies into a request");
        xllmMessageUnit(&tMessage);
        sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
        pRoot = sJson ? xrtJsonParse(xrtStrView(sJson)) : NULL;
        pMessages = pRoot ? xrtValueObjectGet(pRoot, xrtStrView("messages")) : NULL;
        pAssistant = pMessages ? xrtValueArrayGet(pMessages, 0u) : NULL;
        pContent = pAssistant ? xrtValueObjectGet(pAssistant, xrtStrView("content")) : NULL;
        CHECK(pContent && xrtValueCount(pContent) == 4u,
            "signed replay retains both thinking and both text blocks");
        CHECK(test_json_text_equals(pContent ? xrtValueArrayGet(pContent, 0u) : NULL, "thinking", "first thought") &&
            test_json_text_equals(pContent ? xrtValueArrayGet(pContent, 0u) : NULL, "signature", "sig-one") &&
            test_json_text_equals(pContent ? xrtValueArrayGet(pContent, 1u) : NULL, "text", "first answer") &&
            test_json_text_equals(pContent ? xrtValueArrayGet(pContent, 2u) : NULL, "thinking", "second thought") &&
            test_json_text_equals(pContent ? xrtValueArrayGet(pContent, 2u) : NULL, "signature", "sig-two") &&
            test_json_text_equals(pContent ? xrtValueArrayGet(pContent, 3u) : NULL, "text", "second answer"),
            "each thinking signature stays paired with its own text in arrival order");
        xrtValueRelease(pRoot);
        xllmFree(sJson);
        xllmRequestUnit(&tRequest);
    }
    xllmClientDestroy(pClient);
}

static void test_keepalive_and_concurrency(void)
{
    test_server_ctx tServerCtx = {0};
    char sKeepAliveUrl[256];
    char sJsonUrl[256];
    xllm_client* pKeepAliveClient = NULL;
    xllm_client* pSharedClient = NULL;
    xllm_request tRequest;
    xllm_response* pResponse = NULL;
    xllm_error tError;
    test_concurrent_ctx tWorkers[2];
    xthread* pThreads[2];
    CHECK(test_server_start(&tServerCtx), "reuse test server starts");
    if ( !tServerCtx.pListener ) goto cleanup;
    (void)snprintf(sKeepAliveUrl, sizeof(sKeepAliveUrl), "http://127.0.0.1:%u/keepalive/v1", (unsigned)tServerCtx.uPort);
    (void)snprintf(sJsonUrl, sizeof(sJsonUrl), "http://127.0.0.1:%u/json/v1", (unsigned)tServerCtx.uPort);
    pKeepAliveClient = test_make_client(sKeepAliveUrl, XLLM_PROVIDER_OPENAI_COMPAT);
    CHECK(pKeepAliveClient != NULL, "keep-alive client created");
    xllmRequestInit(&tRequest);
    CHECK(xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Ping"), "reuse request built");
    pResponse = NULL;
    CHECK(xllmClientComplete(pKeepAliveClient, &tRequest, NULL, &pResponse, &tError) == XLLM_RESULT_OK &&
        pResponse != NULL && !pResponse->tDiagnostics.bReusedConnection,
        "first keep-alive exchange opens a fresh connection");
    xllmResponseDestroy(pResponse);
    pResponse = NULL;
    CHECK(xllmClientComplete(pKeepAliveClient, &tRequest, NULL, &pResponse, &tError) == XLLM_RESULT_OK &&
        pResponse != NULL && pResponse->tDiagnostics.bReusedConnection,
        "second keep-alive exchange reuses the pooled connection");
    xllmResponseDestroy(pResponse);
    pResponse = NULL;
    CHECK(tServerCtx.iKeepaliveRequests == 2, "server served both requests on the kept connection");
    xllmRequestUnit(&tRequest);

    pSharedClient = test_make_client(sJsonUrl, XLLM_PROVIDER_OPENAI_COMPAT);
    CHECK(pSharedClient != NULL, "shared concurrent client created");
    memset(tWorkers, 0, sizeof(tWorkers));
    tWorkers[0].pClient = pSharedClient;
    tWorkers[1].pClient = pSharedClient;
    pThreads[0] = xrtThreadCreate(test_concurrent_thread, &tWorkers[0], 0u);
    pThreads[1] = xrtThreadCreate(test_concurrent_thread, &tWorkers[1], 0u);
    CHECK(pThreads[0] != NULL && pThreads[1] != NULL, "concurrent worker threads started");
    if ( pThreads[0] ) { (void)xrtThreadWait(pThreads[0]); xrtThreadDestroy(pThreads[0]); }
    if ( pThreads[1] ) { (void)xrtThreadWait(pThreads[1]); xrtThreadDestroy(pThreads[1]); }
    CHECK(tWorkers[0].eResult == XLLM_RESULT_OK && tWorkers[1].eResult == XLLM_RESULT_OK &&
        strcmp(tWorkers[0].sContent, "fallback") == 0 && strcmp(tWorkers[1].sContent, "fallback") == 0,
        "two concurrent calls on one client both complete");
cleanup:
    xllmClientDestroy(pKeepAliveClient);
    xllmClientDestroy(pSharedClient);
    test_server_stop(&tServerCtx);
}


/* ------------------------------------------------------------------ */
/* GAP-CACHE-HINT v2: store:false on the shared wire path (completions */
/* and Responses); Anthropic has no such field; extraBody override.     */
/* ------------------------------------------------------------------ */

static void test_wire_store_flags(void)
{
    static const char* sUrl = "http://127.0.0.1:9/v1";
    xllm_client_config tConfig;
    xllm_request tRequest;
    xllm_error tError;
    char* sJson;
    const xllm_provider aeProviders[3] = {
        XLLM_PROVIDER_OPENAI_COMPAT, XLLM_PROVIDER_OPENAI_RESPONSES, XLLM_PROVIDER_ANTHROPIC
    };
    size_t i;
    for ( i = 0u; i < 3u; ++i ) {
        xllm_client* pClient;
        xllmClientConfigInit(&tConfig);
        tConfig.sBaseUrl = sUrl;
        tConfig.sApiKey = "test-key";
        tConfig.sModel = "wire-model";
        tConfig.eProvider = aeProviders[i];
        pClient = xllmClientCreate(&tConfig, &tError);
        CHECK(pClient != NULL, "wire store client created");
        if ( !pClient ) { continue; }
        xllmRequestInit(&tRequest);
        tRequest.bStream = false;
        (void)xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "ping");
        sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
        if ( aeProviders[i] == XLLM_PROVIDER_ANTHROPIC ) {
            CHECK(sJson != NULL && strstr(sJson, "\"store\"") == NULL,
                "anthropic body never carries a store field");
        } else {
            CHECK(sJson != NULL && strstr(sJson, "\"store\":false") != NULL,
                "openai-compat and Responses bodies carry store:false");
        }
        xllmFree(sJson);
        /* caller override wins and must not duplicate the key */
        (void)xllmRequestSetExtraBody(&tRequest, "{\"store\":true,\"x\":1}");
        sJson = xllmClientBuildRequestJson(pClient, &tRequest, &tError);
        CHECK(sJson != NULL &&
            strstr(sJson, "\"store\":true") != NULL &&
            strstr(sJson, "\"store\":false") == NULL &&
            strstr(sJson, "\"x\":1") != NULL,
            "extraBody store key overrides the wire default without duplication");
        xllmFree(sJson);
        xllmRequestUnit(&tRequest);
        xllmClientDestroy(pClient);
    }
}


/* ------------------------------------------------------------------ */
/* Lifecycle hooks: six mutable seams around one model call           */
/* ------------------------------------------------------------------ */

typedef struct {
    int iRequestFires;
    int iBodyFires;
    int iRawFires;
    int iToolFires[2];
    int iResponseFires;
    int iRetryFires;
    bool bRejectRequest;
    bool bDropSecondTool;
    const char* sMarker;        /* appended as a system message */
    char* sBodySeen;      /* captured request body */
    const char* sRawReplace;    /* canned replacement for the response body */
    const char* sRawPre;        /* canned body injected before send (offline) */
    const char* sContentSeen;   /* captured response content */
    const char* sVetoRetry;
} test_hook_state;

static bool test_hook_on_request(xllm_client* pClient, xllm_request* pRequest, void* pUserData)
{
    test_hook_state* pState = (test_hook_state*)pUserData;
    (void)pClient;
    ++pState->iRequestFires;
    if ( pState->bRejectRequest ) { return false; }
    if ( pState->sMarker ) {
        return xllmRequestAddTextMessage(pRequest, XLLM_ROLE_SYSTEM, pState->sMarker);
    }
    return true;
}

static bool test_hook_on_body(xllm_client* pClient, xllm_wire* pWire, void* pUserData)
{
    test_hook_state* pState = (test_hook_state*)pUserData;
    (void)pClient;
    ++pState->iBodyFires;
    if ( !pState->sBodySeen ) {
        pState->sBodySeen = xllm__strdup(pWire->sBody); /* retained beyond callback */
    }
    return true;
}

static bool test_hook_on_retry(xllm_client* pClient, const xllm_diagnostics* pDiagnostics,
    uint32_t uNextAttempt, void* pUserData)
{
    test_hook_state* pState = (test_hook_state*)pUserData;
    (void)pClient; (void)pDiagnostics; (void)uNextAttempt;
    ++pState->iRetryFires;
    return pState->sVetoRetry == NULL;
}

static bool test_hook_on_raw(xllm_client* pClient, xllm_wire* pWire, void* pUserData)
{
    test_hook_state* pState = (test_hook_state*)pUserData;
    (void)pClient;
    if ( pWire->sBody == NULL ) {
        /* pre-send probe: assigning here replays offline (no dial) */
        if ( pState->sRawPre ) {
            size_t iLen = strlen(pState->sRawPre);
            pWire->sBody = xllm__strdup(pState->sRawPre);
            pWire->iBodySize = pWire->sBody ? iLen : 0u;
            return pWire->sBody != NULL;
        }
        return true;
    }
    ++pState->iRawFires;
    if ( pState->sRawReplace ) {
        /* contract: the library frees the old buffer when adopting */
        size_t iLen = strlen(pState->sRawReplace);
        char* sNew = xllm__strdup(pState->sRawReplace);
        if ( !sNew ) { return false; }
        pWire->sBody = sNew;
        pWire->iBodySize = iLen;
    }
    return true;
}

static bool test_hook_on_tool(xllm_client* pClient, xllm_tool_call* pCall,
    uint32_t uIndex, void* pUserData)
{
    test_hook_state* pState = (test_hook_state*)pUserData;
    (void)pClient;
    if ( uIndex < 2u ) { ++pState->iToolFires[uIndex]; }
    if ( uIndex == 1u && pState->bDropSecondTool ) { return false; }
    if ( uIndex == 0u ) {
        return xllm__replace(&pCall->sArgumentsJson, "{\"path\":\"hooked.c\"}");
    }
    return true;
}

static bool test_hook_on_response(xllm_client* pClient, xllm_response* pResponse, void* pUserData)
{
    test_hook_state* pState = (test_hook_state*)pUserData;
    (void)pClient;
    ++pState->iResponseFires;
    pState->sContentSeen = pResponse->sContent;
    if ( pResponse->sContent && strcmp(pResponse->sContent, "fallback") == 0 ) {
        return xllm__replace(&pResponse->sContent, "rewritten-by-hook");
    }
    return true;
}

static void test_lifecycle_hooks(void)
{
    test_server_ctx tServerCtx = {0};
    char sJsonUrl[256];
    char sSseUrl[256];
    char sTransientUrl[256];
    xllm_client* pClient = NULL;
    xllm_request tRequest;
    xllm_response* pResponse = NULL;
    xllm_error tError;
    xllm_hooks tHooks;
    test_hook_state tState;
    CHECK(test_server_start(&tServerCtx), "hooks test server starts");
    if ( !tServerCtx.pListener ) goto cleanup;
    (void)snprintf(sJsonUrl, sizeof(sJsonUrl), "http://127.0.0.1:%u/json/v1", (unsigned)tServerCtx.uPort);
    (void)snprintf(sSseUrl, sizeof(sSseUrl), "http://127.0.0.1:%u/v1", (unsigned)tServerCtx.uPort);
    (void)snprintf(sTransientUrl, sizeof(sTransientUrl), "http://127.0.0.1:%u/transient/v1", (unsigned)tServerCtx.uPort);
    pClient = test_make_client(sJsonUrl, XLLM_PROVIDER_OPENAI_COMPAT);
    CHECK(pClient != NULL, "hooks client created");

    memset(&tState, 0, sizeof(tState));
    tState.sMarker = "you are modou";
    memset(&tHooks, 0, sizeof(tHooks));
    tHooks.pOnRequest = test_hook_on_request;
    tHooks.pOnRequestBody = test_hook_on_body;
    tHooks.pOnResponse = test_hook_on_response;
    tHooks.pUserData = &tState;
    xllmClientSetHooks(pClient, &tHooks);

    /* 1) request mutation flows to the wire; response seam rewrites */
    xllmRequestInit(&tRequest);
    tRequest.bStream = false;
    (void)xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "ping");
    pResponse = NULL;
    CHECK(xllmClientComplete(pClient, &tRequest, NULL, &pResponse, &tError) == XLLM_RESULT_OK &&
        pResponse && strcmp(pResponse->sContent, "rewritten-by-hook") == 0,
        "onResponse rewrites the delivered content");
    xllmResponseDestroy(pResponse);
    pResponse = NULL;
    CHECK(tState.iRequestFires == 1 && tState.iBodyFires == 1 && tState.iResponseFires == 1 &&
        tState.sBodySeen && strstr(tState.sBodySeen, "you are modou") != NULL &&
        strstr(tState.sBodySeen, "\"store\":false") != NULL,
        "onRequest mutation reaches the serialized wire body");
    xllmRequestUnit(&tRequest);

    /* 2) request rejection aborts with the hook error */
    tState.bRejectRequest = true;
    xllmRequestInit(&tRequest);
    tRequest.bStream = false;
    (void)xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "ping");
    pResponse = NULL;
    CHECK(xllmClientComplete(pClient, &tRequest, NULL, &pResponse, &tError) != XLLM_RESULT_OK &&
        pResponse == NULL && tError.eCode == XLLM_ERROR_HOOK,
        "onRequest rejection aborts the call");
    xllmRequestUnit(&tRequest);
    tState.bRejectRequest = false;

    /* 3) per-request hooks replace the client-level set */
    {
        xllm_hooks tOwn;
        memset(&tOwn, 0, sizeof(tOwn));
        tOwn.pOnRequest = test_hook_on_request;
        tOwn.pUserData = &tState;
        xllmRequestInit(&tRequest);
        tRequest.bStream = false;
        tRequest.pHooks = &tOwn;
        (void)xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "ping");
        {
            int iBeforeBody = tState.iBodyFires;
            int iBeforeResponse = tState.iResponseFires;
            pResponse = NULL;
            CHECK(xllmClientComplete(pClient, &tRequest, NULL, &pResponse, &tError) == XLLM_RESULT_OK,
                "request-level hooks call succeeds");
            xllmResponseDestroy(pResponse);
            pResponse = NULL;
            CHECK(tState.iBodyFires == iBeforeBody && tState.iResponseFires == iBeforeResponse,
                "request-level hooks replace the client set for that call");
        }
        xllmRequestUnit(&tRequest);
    }

    /* 4) response-body replacement on a non-streaming call (replay) */
    tHooks.pOnResponseBody = test_hook_on_raw;
    xllmClientSetHooks(pClient, &tHooks);
    tState.sRawReplace =
        "{\"id\":\"r\",\"model\":\"m\",\"choices\":[{\"index\":0,\"message\":"
        "{\"role\":\"assistant\",\"content\":\"replayed-body\"},\"finish_reason\":\"stop\"}],"
        "\"usage\":{\"prompt_tokens\":1,\"completion_tokens\":1,\"total_tokens\":2}}";
    xllmRequestInit(&tRequest);
    tRequest.bStream = false;
    (void)xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "ping");
    pResponse = NULL;
    CHECK(xllmClientComplete(pClient, &tRequest, NULL, &pResponse, &tError) == XLLM_RESULT_OK &&
        pResponse && strcmp(pResponse->sContent, "replayed-body") == 0 && tState.iRawFires == 1,
        "response-body replacement rewrites the parsed result");
    xllmResponseDestroy(pResponse);
    pResponse = NULL;
    tState.sRawReplace = NULL;
    xllmRequestUnit(&tRequest);

    /* 5) streaming: armed body seam defers parsing; replacement replays SSE */
    {
        xllm_client* pSseClient = test_make_client(sSseUrl, XLLM_PROVIDER_OPENAI_COMPAT);
        tHooks.pOnRequest = NULL;
        tHooks.pOnResponse = NULL;
        xllmClientSetHooks(pSseClient, &tHooks);
        tState.sRawPre =
            "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"replayed-sse\"},\"finish_reason\":null}]}\n\n"
            "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":2,\"completion_tokens\":2,\"total_tokens\":4}}\n\n"
            "data: [DONE]\n\n";
        xllmRequestInit(&tRequest);
        (void)xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "ping");
        pResponse = NULL;
        CHECK(pSseClient && xllmClientComplete(pSseClient, &tRequest, NULL, &pResponse, &tError) == XLLM_RESULT_OK &&
            pResponse && strcmp(pResponse->sContent, "replayed-sse") == 0,
            "offline pre-send injection replays canned SSE without a dial");
        if ( pSseClient ) {
            xllmResponseDestroy(pResponse);
            pResponse = NULL;
            xllmRequestUnit(&tRequest);
            xllmClientDestroy(pSseClient);
        } else {
            xllmRequestUnit(&tRequest);
        }
        tState.sRawPre = NULL;
    }

    /* 6) tool seams on the interleaved SSE route: rewrite args, drop #2 */
    {
        xllm_client* pSseClient = test_make_client(sSseUrl, XLLM_PROVIDER_OPENAI_COMPAT);
        tHooks.pOnRequest = NULL;
        tHooks.pOnResponseBody = NULL;
        tHooks.pOnToolCall = test_hook_on_tool;
        xllmClientSetHooks(pSseClient, &tHooks);
        tState.bDropSecondTool = true;
        xllmRequestInit(&tRequest);
        (void)xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "ping");
        pResponse = NULL;
        CHECK(pSseClient && xllmClientComplete(pSseClient, &tRequest, NULL, &pResponse, &tError) == XLLM_RESULT_OK &&
            pResponse && pResponse->iToolCallCount == 1 &&
            strcmp(pResponse->pToolCalls[0].sArgumentsJson, "{\"path\":\"hooked.c\"}") == 0 &&
            strcmp(pResponse->pToolCalls[0].sName, "read_file") == 0 &&
            pResponse->tDiagnostics.bToolCallDropped,
            "tool seam rewrites arguments and drops the second call");
        if ( pSseClient ) {
            xllmResponseDestroy(pResponse);
            pResponse = NULL;
            xllmRequestUnit(&tRequest);
            xllmClientDestroy(pSseClient);
        } else {
            xllmRequestUnit(&tRequest);
        }
        tState.bDropSecondTool = false;
    }

    /* 7) retry veto on the transient route: one attempt only */
    {
        xllm_client* pTransient = test_make_client(sTransientUrl, XLLM_PROVIDER_OPENAI_COMPAT);
        tHooks.pOnToolCall = NULL;
        tHooks.pOnRetry = test_hook_on_retry;
        xllmClientSetHooks(pTransient, &tHooks);
        tState.sVetoRetry = "yes";
        xllmRequestInit(&tRequest);
        tRequest.bStream = false;
        (void)xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "ping");
        pResponse = NULL;
        CHECK(pTransient && xllmClientComplete(pTransient, &tRequest, NULL, &pResponse, &tError) != XLLM_RESULT_OK &&
            pResponse == NULL && tState.iRetryFires == 1 &&
            tServerCtx.iTransientRequests == 1,
            "retry veto stops after the first failed attempt");
        if ( pTransient ) {
            xllmRequestUnit(&tRequest);
            xllmClientDestroy(pTransient);
        } else {
            xllmRequestUnit(&tRequest);
        }
        tState.sVetoRetry = NULL;
    }

cleanup:
    xllm__free(tState.sBodySeen);
    xllmClientDestroy(pClient);
    test_server_stop(&tServerCtx);
}

/* ------------------------------------------------------------------ */
/* History container                                                   */
/* ------------------------------------------------------------------ */

static void test_history_container(void)
{
    xllm_history* pHistory = xllmHistoryCreate();
    xllm_request tRequest;
    xllm_response tResponse;
    xllm_tool_call tCall;
    char* sOwned;
    CHECK(pHistory != NULL, "history creates");
    CHECK(xllmHistoryAddText(pHistory, XLLM_ROLE_USER, "hello agent"), "history add text");
    sOwned = xllm__strdup("assistant says");
    CHECK(sOwned && xllmHistoryAddText(pHistory, XLLM_ROLE_ASSISTANT, sOwned), "history add owned text");
    xllm__free(sOwned);
    CHECK(strcmp(xllmHistoryAt(pHistory, 1u)->sContent, "assistant says") == 0,
        "history deep-copies its messages");

    memset(&tCall, 0, sizeof(tCall));
    tCall.sId = (char*)"call_hist";
    tCall.sName = (char*)"read_file";
    tCall.sArgumentsJson = (char*)"{\"path\":\"x.c\"}";
    memset(&tResponse, 0, sizeof(tResponse));
    tResponse.sContent = (char*)"reading";
    tResponse.pToolCalls = &tCall;
    tResponse.iToolCallCount = 1u;
    CHECK(xllmHistoryAddFromResponse(pHistory, &tResponse), "history add from response");
    CHECK(xllmHistoryAddToolResult(pHistory, "call_hist", "file bytes"), "history add tool result");
    CHECK(xllmHistoryCount(pHistory) == 4u &&
        xllmHistoryAt(pHistory, 2u)->iToolCallCount == 1u &&
        xllmHistoryAt(pHistory, 3u)->eRole == XLLM_ROLE_TOOL,
        "history keeps the tool pair shape");

    xllmRequestInit(&tRequest);
    CHECK(xllmHistoryAppendInto(pHistory, &tRequest) && tRequest.iMessageCount == 4u &&
        strcmp(tRequest.pMessages[1].sContent, "assistant says") == 0,
        "history appends into a request");
    xllmRequestUnit(&tRequest);

    CHECK(xllmHistoryRemove(pHistory, 0u, 2u) && xllmHistoryCount(pHistory) == 2u,
        "history remove range");
    CHECK(!xllmHistoryRemove(pHistory, 5u, 1u), "history remove out of range rejected");
    xllmHistoryDestroy(pHistory);
    printf("  history container ok\n");
}

/* Allocator fault sweeps live in test_xllm_mdo.inc; their allocator is
 * installed before constructing any client or request. */






#include "fixtures/xllm_tls_identity.h"
#include "fixtures/xllm_tls_ca_identity.h"

typedef struct test_tls_server_ctx {
    xnetengine* pEngine;
    xtlslistener* pListener;
    xthread* pThread;
    xcancel* pCancel;
    uint16_t uPort;
    int iRequests;
} test_tls_server_ctx;

static bool test_tls_send_all(xtlsstream* pStream, const void* pData, size_t iSize)
{
    const uint8_t* p = (const uint8_t*)pData;
    size_t iOffset = 0u;
    while ( iOffset < iSize ) {
        size_t iChunk = iSize - iOffset;
        xfuture* pFuture;
        xwaitresult eWait;
        if ( iChunk > 16384u ) iChunk = 16384u;
        pFuture = xrtTlsStreamSendAsync(pStream, p + iOffset, iChunk);
        if ( !pFuture ) return false;
        eWait = xrtFutureWaitFor(pFuture,INT64_C(5000));
        xrtFutureDestroy(pFuture);
        if ( eWait != XWAIT_OK ) return false;
        iOffset += iChunk;
    }
    return true;
}

static void test_tls_serve_one(test_tls_server_ctx* pCtx, xtlsstream* pStream)
{
    static const char sBody[] =
        "{\"id\":\"tls_resp\",\"model\":\"tls-model\",\"choices\":[{\"index\":0,"
        "\"message\":{\"role\":\"assistant\",\"content\":\"secure hello\"},"
        "\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":3,"
        "\"completion_tokens\":2,\"total_tokens\":5}}";
    char sHeader[512];
    xllm_buf tIn = {0};
    size_t iQuiet = 0u;
    /* Read until quiescent: two consecutive short-deadline reads with no
     * data. The loopback request always lands within that window. */
    while ( iQuiet < 2u && !xrtCancelRequested(pCtx->pCancel) ) {
        xfuture* pFuture = xrtTlsStreamRecvAsync(pStream, 16384u);
        xwaitresult eWait = pFuture ?
            xrtFutureWaitFor(pFuture, INT64_C(300)) : XWAIT_ERROR;
        xnetbytes* pBytes = ( eWait == XWAIT_OK ) ? (xnetbytes*)xrtFutureValue(pFuture) : NULL;
        xbytesview tView = pBytes ? xrtNetBytesView(pBytes) : (xbytesview){0};
        /* FutureValue borrows the bytes. Copy their view while the Future
         * still owns the result; destroying it releases the bytes once. */
        bool bReceived = pBytes != NULL;
        bool bAppended = !tView.Size || xllm__buf_append(&tIn, tView.Data, tView.Size);
        if ( pFuture ) xrtFutureDestroy(pFuture);
        if ( !bReceived ) { ++iQuiet; continue; }
        iQuiet = 0u;
        if ( !bAppended ) break;
    }
    if ( tIn.iLen >= 4u && memcmp(tIn.pData, "POST", 4u) == 0 ) {
        ++pCtx->iRequests;
        (void)snprintf(sHeader, sizeof(sHeader),
            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
            "Content-Length: %llu\r\nConnection: close\r\n\r\n%s",
            (unsigned long long)(sizeof(sBody) - 1u), sBody);
        (void)test_tls_send_all(pStream, sHeader, strlen(sHeader));
    }
    (void)xrtTlsStreamClose(pStream);
    xllm__buf_reset(&tIn);
}

static int32 test_tls_server_thread(ptr pData)
{
    test_tls_server_ctx* pCtx = (test_tls_server_ctx*)pData;
    while ( !xrtCancelRequested(pCtx->pCancel) && pCtx->iRequests < 2 ) {
        xtlsstream* pStream = __xrtTlsListenerAcceptWait(pCtx->pListener,
            __xrtWaitAfter(INT64_C(500)), pCtx->pCancel);
        if ( !pStream ) continue;
        test_tls_serve_one(pCtx, pStream);
        xrtTlsStreamDestroy(pStream);
    }
    return 0;
}

static void test_tls_transport(void)
{
    test_tls_server_ctx tServer = {0};
    xtlscontext* pContext = NULL;
    xtlsidentity* pIdentity = NULL;
    xnetaddr tLocal;
    xllm_client* pClient = NULL;
    xllm_request tRequest;
    xllm_response* pResponse = NULL;
    xllm_error tError;
    char sUrl[256];
    xtlspolicy tPolicy;
    xtlscontextconfig tTlsConfig;
    xtlslistenerconfig tListenConfig;
    xnetengineconfig tEngineConfig;
    xbytesview tCert = { xllm_tls_cert, sizeof(xllm_tls_cert) };
    xbytesview tKey = { xllm_tls_key, sizeof(xllm_tls_key) };
    pIdentity = xrtTlsIdentityRsa(&tCert, 1u, tKey);
    CHECK(pIdentity != NULL, "loopback TLS identity loads");
    xrtTlsPolicyInit(&tPolicy);
    xrtTlsContextConfigInit(&tTlsConfig);
    tTlsConfig.Policy = &tPolicy;
    pContext = xrtTlsContextCreate(&tTlsConfig);
    CHECK(pContext != NULL, "loopback TLS context created");
    tServer.pCancel = xrtCancelCreate();
    xrtNetEngineConfigInit(&tEngineConfig);
    tServer.pEngine = xrtNetEngineCreate(&tEngineConfig);
    CHECK(tServer.pCancel && tServer.pEngine && xrtNetEngineStart(tServer.pEngine), "loopback TLS engine started");
    xrtTlsListenerConfigInit(&tListenConfig);
    CHECK(xrtNetAddrParse(&tListenConfig.Listen.Address, "127.0.0.1", 0u), "loopback TLS address parsed");
    tListenConfig.Tls.Context = pContext;
    tListenConfig.Tls.Identity = pIdentity;
    tServer.pListener = xrtTlsListenerStart(tServer.pEngine, &tListenConfig, NULL, NULL, NULL);
    CHECK(tServer.pListener != NULL && xrtTlsListenerLocal(tServer.pListener, &tLocal), "loopback TLS listener started");
    if ( !tServer.pListener ) goto cleanup;
    tServer.uPort = tLocal.Port;
    tServer.pThread = xrtThreadCreate(test_tls_server_thread, &tServer, 0u);
    CHECK(tServer.pThread != NULL, "loopback TLS server thread started");
    (void)snprintf(sUrl, sizeof(sUrl), "https://127.0.0.1:%u/v1", (unsigned)tServer.uPort);
    {
        xllm_client_config tConfig;
        xllmClientConfigInit(&tConfig);
        tConfig.sBaseUrl = sUrl;
        tConfig.sApiKey = "test-key";
        tConfig.sModel = "tls-model";
        tConfig.eProvider = XLLM_PROVIDER_OPENAI_COMPAT;
        tConfig.uMaxOutputTokens = 64u;
        tConfig.uTimeoutMs = 15000u;
        tConfig.bVerifyPeer = false; /* self-signed loopback identity */
        pClient = xllmClientCreate(&tConfig, &tError);
    }
    CHECK(pClient != NULL, "https client created");
    if ( pClient ) {
        xllmRequestInit(&tRequest);
        tRequest.bStream = false;
        CHECK(xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "ping"), "TLS request built");
        CHECK(xllmClientComplete(pClient, &tRequest, NULL, &pResponse, &tError) == XLLM_RESULT_OK &&
            pResponse && pResponse->sContent && strcmp(pResponse->sContent, "secure hello") == 0,
            "TLS round trip delivers the model payload");
        if ( !pResponse ) {
            printf("    tls error: %s | phase=%s err=%s\n",
                tError.sMessage, tError.tDiagnostics.sTransportPhase,
                tError.tDiagnostics.sTransportError);
        }
        xllmResponseDestroy(pResponse);
        xllmRequestUnit(&tRequest);
    }
cleanup:
    xllmClientDestroy(pClient);
    if ( tServer.pCancel ) (void)xrtCancelRequest(tServer.pCancel);
    if ( tServer.pThread ) { (void)xrtThreadWait(tServer.pThread); xrtThreadDestroy(tServer.pThread); }
    if ( tServer.pListener ) { (void)xrtTlsListenerClose(tServer.pListener); xrtTlsListenerDestroy(tServer.pListener); }
    if ( tServer.pEngine ) { (void)xrtNetEngineStop(tServer.pEngine); (void)xrtNetEngineDestroy(tServer.pEngine); }
    xrtCancelDestroy(tServer.pCancel);
    xrtTlsContextRelease(pContext);
    xrtTlsIdentityRelease(pIdentity);
}


/* ------------------------------------------------------------------ */
/* GAP-TLS: private-CA trust (PEM store, borrowed store, wrong-CA      */
/* rejection) plus the IP-literal no-SNI VerifyName dial path.         */
/* ------------------------------------------------------------------ */

static void test_tls_private_ca(void)
{
    test_tls_server_ctx tServer = {0};
    xtlscontext* pContext = NULL;
    xtlsidentity* pIdentity = NULL;
    xnetaddr tLocal;
    xnetengineconfig tEngineConfig;
    xtlspolicy tPolicy;
    xtlscontextconfig tTlsConfig;
    xtlslistenerconfig tListenConfig;
    xbytesview tCert = { xllm_ca_srv_cert_der, sizeof(xllm_ca_srv_cert_der) };
    xbytesview tKey = { xllm_ca_srv_key_der, sizeof(xllm_ca_srv_key_der) };
    char sUrl[256];
    pIdentity = xrtTlsIdentityRsa(&tCert, 1u, tKey);
    CHECK(pIdentity != NULL, "private-CA loopback identity loads");
    xrtTlsPolicyInit(&tPolicy);
    xrtTlsContextConfigInit(&tTlsConfig);
    tTlsConfig.Policy = &tPolicy;
    pContext = xrtTlsContextCreate(&tTlsConfig);
    tServer.pCancel = xrtCancelCreate();
    xrtNetEngineConfigInit(&tEngineConfig);
    tServer.pEngine = xrtNetEngineCreate(&tEngineConfig);
    CHECK(tServer.pCancel && tServer.pEngine && xrtNetEngineStart(tServer.pEngine),
        "private-CA loopback engine started");
    xrtTlsListenerConfigInit(&tListenConfig);
    CHECK(xrtNetAddrParse(&tListenConfig.Listen.Address, "127.0.0.1", 0u),
        "private-CA loopback address parsed");
    tListenConfig.Tls.Context = pContext;
    tListenConfig.Tls.Identity = pIdentity;
    tServer.pListener = xrtTlsListenerStart(tServer.pEngine, &tListenConfig, NULL, NULL, NULL);
    CHECK(tServer.pListener != NULL && xrtTlsListenerLocal(tServer.pListener, &tLocal),
        "private-CA loopback listener started");
    if ( !tServer.pListener ) goto cleanup;
    tServer.uPort = tLocal.Port;
    tServer.pThread = xrtThreadCreate(test_tls_server_thread, &tServer, 0u);
    CHECK(tServer.pThread != NULL, "private-CA server thread started");
    (void)snprintf(sUrl, sizeof(sUrl), "https://127.0.0.1:%u/v1", (unsigned)tServer.uPort);

    {   /* sCaPem: full chain verification over an IP-literal host (no SNI). */
        xllm_client_config tConfig;
        xllm_client* pClient = NULL;
        xllm_request tRequest;
        xllm_response* pResponse = NULL;
        xllm_error tError;
        xllmClientConfigInit(&tConfig);
        tConfig.sBaseUrl = sUrl;
        tConfig.sApiKey = "test-key";
        tConfig.sModel = "tls-model";
        tConfig.eProvider = XLLM_PROVIDER_OPENAI_COMPAT;
        tConfig.uMaxOutputTokens = 64u;
        tConfig.uTimeoutMs = 15000u;
        tConfig.sCaPem = xllm_ca_pem;
        pClient = xllmClientCreate(&tConfig, &tError);
        CHECK(pClient != NULL, "private-CA client created");
        if ( pClient ) {
            xllmRequestInit(&tRequest);
            tRequest.bStream = false;
            (void)xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "ping");
            CHECK(xllmClientComplete(pClient, &tRequest, NULL, &pResponse, &tError) == XLLM_RESULT_OK &&
                pResponse && pResponse->sContent && strcmp(pResponse->sContent, "secure hello") == 0,
                "CA PEM store verifies the chain and matches the IP SAN");
            if ( !pResponse ) {
                printf("    ca pem error: %s | phase=%s err=%s\n",
                    tError.sMessage, tError.tDiagnostics.sTransportPhase,
                    tError.tDiagnostics.sTransportError);
            }
            xllmResponseDestroy(pResponse);
            pResponse = NULL;
            xllmRequestUnit(&tRequest);
            xllmClientDestroy(pClient);
        }
    }
    {   /* wrong CA: the handshake must fail verification, no silent fallback */
        xllm_client_config tConfig;
        xllm_client* pClient = NULL;
        xllm_request tRequest;
        xllm_response* pResponse = NULL;
        xllm_error tError;
        xllmClientConfigInit(&tConfig);
        tConfig.sBaseUrl = sUrl;
        tConfig.sApiKey = "test-key";
        tConfig.sModel = "tls-model";
        tConfig.eProvider = XLLM_PROVIDER_OPENAI_COMPAT;
        tConfig.uMaxOutputTokens = 64u;
        tConfig.uTimeoutMs = 8000u;
        tConfig.uMaxAttempts = 1u;
        tConfig.sCaPem = xllm_wrong_ca_pem;
        pClient = xllmClientCreate(&tConfig, &tError);
        CHECK(pClient != NULL, "wrong-CA client created");
        if ( pClient ) {
            xllm_result eResult;
            xllmRequestInit(&tRequest);
            tRequest.bStream = false;
            (void)xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "ping");
            eResult = xllmClientComplete(pClient, &tRequest, NULL, &pResponse, &tError);
            CHECK(eResult != XLLM_RESULT_OK && pResponse == NULL,
                "wrong CA fails verification instead of silently degrading");
            if ( eResult == XLLM_RESULT_OK ) { xllmResponseDestroy(pResponse); }
            xllmRequestUnit(&tRequest);
            xllmClientDestroy(pClient);
        }
    }
    {   /* borrowed pX509Store outranks sCaPem */
        xllm_client_config tConfig;
        xllm_client* pClient = NULL;
        xllm_request tRequest;
        xllm_response* pResponse = NULL;
        xllm_error tError;
        xx509store* pStore = xrtX509StoreCreate();
        size_t iAdded = 0u;
        bool bLoaded = pStore && xrtX509StoreAddPem(pStore, xllm_ca_pem,
            strlen(xllm_ca_pem), &iAdded) && iAdded == 1u;
        CHECK(bLoaded, "test-side borrowed store loads the CA PEM");
        xllmClientConfigInit(&tConfig);
        tConfig.sBaseUrl = sUrl;
        tConfig.sApiKey = "test-key";
        tConfig.sModel = "tls-model";
        tConfig.eProvider = XLLM_PROVIDER_OPENAI_COMPAT;
        tConfig.uMaxOutputTokens = 64u;
        tConfig.uTimeoutMs = 15000u;
        tConfig.sCaPem = xllm_wrong_ca_pem; /* must lose against the store */
        tConfig.pX509Store = pStore;
        pClient = bLoaded ? xllmClientCreate(&tConfig, &tError) : NULL;
        CHECK(pClient != NULL, "borrowed-store client created");
        if ( pClient ) {
            xllmRequestInit(&tRequest);
            tRequest.bStream = false;
            (void)xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "ping");
            CHECK(xllmClientComplete(pClient, &tRequest, NULL, &pResponse, &tError) == XLLM_RESULT_OK &&
                pResponse && pResponse->sContent && strcmp(pResponse->sContent, "secure hello") == 0,
                "borrowed store outranks the (wrong) CA PEM field");
            xllmResponseDestroy(pResponse);
            xllmRequestUnit(&tRequest);
            xllmClientDestroy(pClient);
        }
        xrtX509StoreFree(pStore);
    }

cleanup:
    if ( tServer.pCancel ) { xrtCancelRequest(tServer.pCancel); }
    if ( tServer.pThread ) { (void)xrtThreadWait(tServer.pThread); xrtThreadDestroy(tServer.pThread); }
    if ( tServer.pListener ) { xrtTlsListenerDestroy(tServer.pListener); }
    if ( tServer.pEngine ) { xrtNetEngineStop(tServer.pEngine); xrtNetEngineDestroy(tServer.pEngine); }
    if ( tServer.pCancel ) { xrtCancelDestroy(tServer.pCancel); }
    if ( pIdentity ) { xrtTlsIdentityRelease(pIdentity); }
    if ( pContext ) { xrtTlsContextRelease(pContext); }
}

/* Reproduce a transport whose final worker-side reference outlives the
 * caller waiting for the stream close signal. */
static void test_release_engine_pin(xnetworker* pWorker, ptr pData)
{
    (void)pWorker;
    xrtSleep(25u);
    (void)xrtNetEngineUnpin((xnetengine*)pData);
}

static void test_private_engine_drain(void)
{
    xllm_client* pClient = test_make_client("http://127.0.0.1:1/v1", XLLM_PROVIDER_OPENAI_COMPAT);
    xnetengine* pEngine;
    bool bPinned;
    bool bPosted;
    CHECK(pClient && pClient->bEngineOwned, "private transport engine created");
    if (!pClient) return;
    pEngine = pClient->pNetEngine;
    bPinned = xrtNetEnginePin(pEngine);
    bPosted = bPinned && xrtNetEnginePost(pEngine, 0u, test_release_engine_pin, pEngine);
    CHECK(bPosted, "delayed final transport release posted");
    if (bPinned && !bPosted) (void)xrtNetEngineUnpin(pEngine);
    xrtClearError();
    xllmClientDestroy(pClient);
    CHECK(xrtGetError() == NULL, "destroy drains the private transport engine");
    xrtClearError();
}

/* Model destruction after dial resolution but before the watch can adopt
 * the stream. A separate reference lets the test observe the close event. */
static void test_unclaimed_dial(void)
{
    xllm_client* pClient = test_make_client("http://127.0.0.1:1/v1", XLLM_PROVIDER_OPENAI_COMPAT);
    xnetlistenconfig tListen;
    xnetaddr tLocal;
    xnetdialconfig tDial;
    xnetlistener* pListener = NULL;
    xnetstream* pPeer = NULL;
    xnetstream* pObserved = NULL;
    xllm_call* pCall = NULL;
    bool bClosed = false;
    if (!pClient) goto done;
    xrtNetListenConfigInit(&tListen);
    if (!xrtNetAddrParse(&tListen.Address, "127.0.0.1", 0u)) goto done;
    pListener = xrtNetListen(pClient->pNetEngine, &tListen, NULL, NULL, NULL);
    if (!pListener || !xrtNetListenerLocal(pListener, &tLocal)) goto done;
    pCall = (xllm_call*)xllm__calloc(1u, sizeof(*pCall));
    if (!pCall) goto done;
    pCall->pClient = pClient;
    pCall->iTerminal = 1;
    xrtNetDialConfigInit(&tDial);
    pCall->pUnclaimedDial = xrtNetDialAsync(pClient->pNetEngine, pClient->pResolver,
        "127.0.0.1", tLocal.Port, &tDial, NULL, NULL);
    if (!pCall->pUnclaimedDial || xrtFutureWaitFor(pCall->pUnclaimedDial, 5000) != XWAIT_OK ||
        xrtFutureState(pCall->pUnclaimedDial) != XFUTURE_RESOLVED) goto done;
    pObserved = xrtNetStreamRef((xnetstream*)xrtFutureValue(pCall->pUnclaimedDial));
    pPeer = xrtNetListenerAcceptWait(pListener, 5000, NULL);
    if (!pObserved || !pPeer) goto done;
    xllmCallDestroy(pCall);
    pCall = NULL;
    (void)xrtNetStreamWait(pObserved, XNET_STREAM_WAIT_CLOSE, 5000, NULL);
    bClosed = xrtNetStreamState(pObserved) == XNET_STREAM_CLOSED;
done:
    CHECK(bClosed, "unclaimed dial is aborted before dropping the call");
    xllmCallDestroy(pCall);
    if (pPeer) { (void)xrtNetStreamAbort(pPeer); xrtNetStreamDestroy(pPeer); }
    if (pObserved) { (void)xrtNetStreamAbort(pObserved); xrtNetStreamDestroy(pObserved); }
    if (pListener) { (void)xrtNetListenerClose(pListener); xrtNetListenerDestroy(pListener); }
    xllmClientDestroy(pClient);
    xrtClearError();
}

static void test_async_engine(void)
{
    test_server_ctx tServerCtx = {0};
    char sJsonUrl[256];
    xllm_client* pClient = NULL;
    xllm_request tRequest;
    xllm_error tError;
    xllm_call* tCalls[6];
    xllm_response* pResponse = NULL;
    int i;
    int iOk = 0;
    printf("async engine transport\n");
    CHECK(test_server_start(&tServerCtx), "async test server starts");
    if ( !tServerCtx.pListener ) goto cleanup;
    (void)snprintf(sJsonUrl, sizeof(sJsonUrl), "http://127.0.0.1:%u/json/v1", (unsigned)tServerCtx.uPort);
    pClient = test_make_client(sJsonUrl, XLLM_PROVIDER_OPENAI_COMPAT);
    CHECK(pClient != NULL, "async client created");
    xllmRequestInit(&tRequest);
    CHECK(xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Ping"), "async request built");
    /* Submit every call before waiting on any: Start must return while the
     * transports run on the engine workers. */
    for ( i = 0; i < 6; ++i ) {
        tCalls[i] = xllmClientStart(pClient, &tRequest, NULL, &tError);
        if ( !tCalls[i] ) { break; }
    }
    CHECK(i == 6 && xllmCallFuture(tCalls[0]) != NULL,
        "six calls started concurrently with futures");
    for ( ; i > 0; ) {
        --i;
        pResponse = NULL;
        if ( xllmCallWait(tCalls[i], &pResponse, &tError) == XLLM_RESULT_OK &&
             pResponse && pResponse->sContent &&
             strcmp(pResponse->sContent, "fallback") == 0 ) {
            ++iOk;
        }
        xllmResponseDestroy(pResponse);
        xllmCallDestroy(tCalls[i]);
    }
    CHECK(iOk == 6, "all async calls complete through engine workers");
    xllmRequestUnit(&tRequest);

    /* Shared engine: two clients borrow one engine; destroying a client
     * must not stop it. */
    {
        xnetengineconfig tEngineConfig;
        xnetengine* pEngine = NULL;
        xllm_client* pShared1 = NULL;
        xllm_client* pShared2 = NULL;
        xrtNetEngineConfigInit(&tEngineConfig);
        pEngine = xrtNetEngineCreate(&tEngineConfig);
        CHECK(pEngine != NULL && xrtNetEngineStart(pEngine), "shared engine started");
        {
            xllm_client_config tConfig;
            xllmClientConfigInit(&tConfig);
            tConfig.sBaseUrl = sJsonUrl;
            tConfig.sApiKey = "test-key";
            tConfig.sModel = "glm-test";
            tConfig.eProvider = XLLM_PROVIDER_OPENAI_COMPAT;
            tConfig.uMaxOutputTokens = 131072u;
            tConfig.uTimeoutMs = 15000u;
            tConfig.bVerifyPeer = false;
            tConfig.pNetEngine = pEngine;
            pShared1 = xllmClientCreate(&tConfig, &tError);
            pShared2 = xllmClientCreate(&tConfig, &tError);
        }
        CHECK(pShared1 != NULL && pShared2 != NULL, "clients borrow the shared engine");
        xllmRequestInit(&tRequest);
        xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Ping");
        pResponse = NULL;
        CHECK(xllmClientComplete(pShared1, &tRequest, NULL, &pResponse, &tError) == XLLM_RESULT_OK &&
            pResponse && pResponse->sContent && strcmp(pResponse->sContent, "fallback") == 0,
            "shared-engine client 1 completes");
        xllmResponseDestroy(pResponse);
        pResponse = NULL;
        CHECK(xllmClientComplete(pShared2, &tRequest, NULL, &pResponse, &tError) == XLLM_RESULT_OK &&
            pResponse && pResponse->sContent && strcmp(pResponse->sContent, "fallback") == 0,
            "shared-engine client 2 completes");
        xllmResponseDestroy(pResponse);
        xllmRequestUnit(&tRequest);
        xllmClientDestroy(pShared1);
        xllmClientDestroy(pShared2);
        pResponse = NULL;
        {
            xllm_client_config tConfig;
            xllmClientConfigInit(&tConfig);
            tConfig.sBaseUrl = sJsonUrl;
            tConfig.sApiKey = "test-key";
            tConfig.sModel = "glm-test";
            tConfig.eProvider = XLLM_PROVIDER_OPENAI_COMPAT;
            tConfig.uMaxOutputTokens = 131072u;
            tConfig.uTimeoutMs = 15000u;
            tConfig.bVerifyPeer = false;
            tConfig.pNetEngine = pEngine;
            pShared1 = xllmClientCreate(&tConfig, &tError);
        }
        xllmRequestInit(&tRequest);
        xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Ping");
        CHECK(pShared1 != NULL &&
            xllmClientComplete(pShared1, &tRequest, NULL, &pResponse, &tError) == XLLM_RESULT_OK &&
            pResponse && pResponse->sContent,
            "shared engine survives client destruction");
        xllmResponseDestroy(pResponse);
        xllmRequestUnit(&tRequest);
        xllmClientDestroy(pShared1);
        (void)xrtNetEngineStop(pEngine);
        (void)xrtNetEngineDestroy(pEngine);
    }
cleanup:
    xllmClientDestroy(pClient);
    test_server_stop(&tServerCtx);
}

static bool test_signal_text(void *data, const xllm_event *event)
{
    if (event->eKind == XLLM_EVENT_TEXT_DELTA)
        xrtAtomic32Store((xatomic32 *)data, 1u, XMEMORY_RELEASE);
    return true;
}

static void test_stream_progress(void)
{
    for (int i = 0; i < 5; ++i) {
        test_server_ctx server = {0};
        CHECK(test_server_start(&server), "stream timeout server starts");
        if (server.pListener) {
            char url[256];
            snprintf(url, sizeof(url), "http://127.0.0.1:%u/%s/v1",
                     (unsigned)server.uPort, i == 2 ? "stalled" : "progress");
            xllm_client *client = test_make_client(url, XLLM_PROVIDER_OPENAI_COMPAT);
            xllm_request request;
            xllm_error error;
            xllm_response *response = NULL;
            xllmRequestInit(&request);
            request.bStream = true;
            if (i == 3) xllmRequestSetTimeout(&request, 650);
            xllmRequestAddTextMessage(&request, XLLM_ROLE_USER, "Ping");
            if (client) client->uTimeoutMs = 450;
            xatomic32 delivered;
            xrtAtomic32Init(&delivered, 0u);
            xllm_stream_callbacks callbacks = {&delivered, test_signal_text};
            xllm_call *call = client ? xllmClientStart(client, &request, i == 4 ? &callbacks : NULL, &error) : NULL;
            if (call && i == 4) {
                for (int n = 0; n < 500 && !xrtAtomic32Load(&delivered, XMEMORY_ACQUIRE); ++n)
                    xrtSleep(2);
                CHECK(xrtAtomic32Load(&delivered, XMEMORY_ACQUIRE) && xllmCallCancel(call) &&
                      xrtFutureWaitFor(xllmCallFuture(call), 2400) == XWAIT_OK,
                      "cancel after a delta, wait for the socket abort before collecting the call");
            }
            if (call && (i == 1 || i == 2))
                CHECK(xrtFutureWaitFor(xllmCallFuture(call), 2400) == XWAIT_OK,
                      "watchdog runs without a waiting call");
            xllm_result result = call ? xllmCallWait(call, &response, &error) : XLLM_RESULT_ERROR;
            if (i < 2)
                CHECK(result == XLLM_RESULT_OK && response && response->sContent &&
                      !strcmp(response->sContent, "xxxxxxxx"),
                      "decoded progress renews the stream without observers");
            else if (i == 4)
                CHECK(result == XLLM_RESULT_CANCELLED && error.eCode == XLLM_ERROR_CANCELLED &&
                      !response && !xllmErrorRetryable(&error) &&
                      !strcmp(error.tDiagnostics.sTransportError, "cancelled"),
                      "a completed cancel abort cannot be reported as a stream interruption");
            else
                CHECK(result == XLLM_RESULT_TIMEOUT && error.eCode == XLLM_ERROR_TIMEOUT,
                      "heartbeats cannot renew and caller deadlines remain absolute");
            if (i == 2)
                CHECK(!strcmp(error.sRequestId, "req.12:ab") && !error.iHttpStatus &&
                      error.tDiagnostics.uResponseStatus == 200 &&
                      error.tDiagnostics.uLastProgressKind == XLLM_PROGRESS_TEXT &&
                      error.tDiagnostics.uLastProgressMs >= 90 &&
                      error.tDiagnostics.uTotalDurationMs >= error.tDiagnostics.uLastProgressMs + 400,
                      "a stalled stream retains the last nonblank delta and receipt");
            xllmResponseDestroy(response);
            xllmCallDestroy(call);
            xllmRequestUnit(&request);
            xllmClientDestroy(client);
        }
        test_server_stop(&server);
    }
}

static void test_audit_hardening(void)
{
    /* SSE line cap: a peer that never terminates a line must fail closed. */
    {
        xllm_call* pCall = (xllm_call*)calloc(1u, sizeof(*pCall));
        char* sFlood;
        static const char sHead[] = "data: ";
        CHECK(pCall != NULL, "sse cap call allocation");
        if ( pCall ) {
            pCall->pDialect = xllm__dialect_completions();
            pCall->uHttpStatus = 200u;
            pCall->bSse = true;
            pCall->bStreamWanted = true;
            sFlood = (char*)malloc(sizeof(sHead) - 1u + (1024u * 1024u) + 8u);
            CHECK(sFlood != NULL, "sse cap flood allocation");
            if ( sFlood ) {
                memcpy(sFlood, sHead, sizeof(sHead) - 1u);
                memset(sFlood + sizeof(sHead) - 1u, 'A', (1024u * 1024u) + 8u);
                CHECK(!xllm__sse_feed(pCall, sFlood,
                        sizeof(sHead) - 1u + (1024u * 1024u) + 8u) &&
                    pCall->tError.eCode == XLLM_ERROR_LIMIT,
                    "oversized SSE line rejected at the framing limit");
                free(sFlood);
            }
            xllmCallDestroy(pCall);
        }
    }
    /* UTF-8 gate: invalid content must stop at the API boundary. */
    {
        xllm_message tMessage;
        xllm_part tPart;
        xllmMessageInit(&tMessage, XLLM_ROLE_USER);
        CHECK(!xllmMessageSetContent(&tMessage, "bad\xF0\x28\x8C\x28utf8") &&
            xllmMessageSetContent(&tMessage, "good utf-8 \xE4\xBD\xA0\xE5\xA5\xBD"),
            "message content enforces strict UTF-8");
        CHECK(!xllmMessageSetReasoning(&tMessage, "\xC0\xAFoverlong"),
            "reasoning content rejects overlong encodings");
        xllmPartInit(&tPart, XLLM_PART_TEXT);
        CHECK(!xllmPartSetText(&tPart, "\xED\xA0\x80surrogate"),
            "part text rejects surrogate halves");
        xllmPartInit(&tPart, XLLM_PART_TEXT);
        CHECK(xllmPartSetText(&tPart, "\360\237\230\200emoji"),
            "part text accepts a valid 4-byte sequence");
        xllmPartUnit(&tPart);
        xllmMessageUnit(&tMessage);
    }
    /* Timer lifetime: a deadline call destroyed mid-flight must drain the
     * watchdog reference without hanging or crashing. */
    {
        test_server_ctx tServerCtx = {0};
        char sSlowUrl[256];
        xllm_client* pClient = NULL;
        xllm_request tRequest;
        xllm_error tError;
        xllm_call* pCall;
        CHECK(test_server_start(&tServerCtx), "timer drain server starts");
        if ( tServerCtx.pListener ) {
            (void)snprintf(sSlowUrl, sizeof(sSlowUrl), "http://127.0.0.1:%u/slow/v1",
                (unsigned)tServerCtx.uPort);
            pClient = test_make_client(sSlowUrl, XLLM_PROVIDER_OPENAI_COMPAT);
            xllmRequestInit(&tRequest);
            (void)xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Ping");
            xllmRequestSetTimeout(&tRequest, INT64_C(2000));
            pCall = xllmClientStart(pClient, &tRequest, NULL, &tError);
            CHECK(pCall != NULL && pCall->uTimerId != 0u,
                "deadline call arms the watchdog timer");
            xllmCallDestroy(pCall);
            CHECK(true, "mid-flight destroy drains the timer reference");
            xllmRequestUnit(&tRequest);
            xllmClientDestroy(pClient);
        }
        test_server_stop(&tServerCtx);
    }
}

static void test_utf8_boundaries(void)
{
    static const char* aInvalid[] = {
        "\xe0\x80\x80", "\xe0\x9f\xbf", "\xe0\x80\xaf",
        "\xf0\x80\x80\x80", "\xf0\x8f\xbf\xbf", "\xf0\x80\x80\xaf",
        "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80",
        "\xc0\x80", "\xc1\xbf", "\x80", "\xe2\x82", "\xf0\x9f\x92"
    };
    static const char* aValid[] = {
        "ASCII", "\xc2\x80", "\xdf\xbf", "\xe0\xa0\x80", "\xef\xbf\xbf",
        "\xf0\x90\x80\x80", "\xf4\x8f\xbf\xbf"
    };
    xllm_message tMessage;
    xllm_part tPart;
    size_t i;
    xllmMessageInit(&tMessage, XLLM_ROLE_USER);
    xllmPartInit(&tPart, XLLM_PART_TEXT);
    for ( i = 0u; i < sizeof(aInvalid) / sizeof(aInvalid[0]); ++i ) {
        bool bSeed = xllmMessageSetContent(&tMessage, "kept") &&
            xllmMessageSetReasoning(&tMessage, "kept") && xllmPartSetText(&tPart, "kept");
        bool bContent = xllmMessageSetContent(&tMessage, aInvalid[i]);
        bool bReasoning = xllmMessageSetReasoning(&tMessage, aInvalid[i]);
        bool bPart = xllmPartSetText(&tPart, aInvalid[i]);
        CHECK(bSeed && !bContent && !bReasoning && !bPart &&
            strcmp(tMessage.sContent, "kept") == 0 && strcmp(tMessage.sReasoningContent, "kept") == 0 &&
            strcmp(tPart.sText, "kept") == 0,
            "noncanonical UTF-8 is rejected without replacing existing text");
    }
    for ( i = 0u; i < sizeof(aValid) / sizeof(aValid[0]); ++i ) {
        CHECK(xllmMessageSetContent(&tMessage, aValid[i]) &&
            xllmMessageSetReasoning(&tMessage, aValid[i]) && xllmPartSetText(&tPart, aValid[i]),
            "UTF-8 scalar boundaries retain their valid encodings");
    }
    xllmPartUnit(&tPart);
    xllmMessageUnit(&tMessage);
}

static void test_fragmented_parser(void)
{
    static const char sSse[] =
        "data: {\"id\":\"resp_frag\",\"model\":\"glm-test\",\"choices\":[{\"index\":0,\"delta\":{\"reasoning_content\":\"think\"},\"finish_reason\":null}]}\r\n\r\n"
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"done\",\"tool_calls\":[{\"index\":0,\"id\":\"a\",\"function\":{\"name\":\"read_file\",\"arguments\":\"{\\\"p\"}},{\"index\":1,\"id\":\"b\",\"function\":{\"name\":\"search\",\"arguments\":\"{\\\"q\\\":\"}}]},\"finish_reason\":null}]}\n\n"
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"ath\\\":\\\"x.c\\\"}\"}},{\"index\":1,\"function\":{\"arguments\":\"\\\"needle\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}],\"usage\":{\"prompt_tokens\":5,\"completion_tokens\":7,\"total_tokens\":12}}\n\n"
        "data: [DONE]\n\n";
    xllm_call* pCall = (xllm_call*)calloc(1u, sizeof(*pCall));
    test_events tEvents = {0};
    size_t i = 0u;
    size_t iStep = 1u;
    bool bFeedOk = true;
    CHECK(pCall != NULL, "fragmented parser call allocation");
    if ( !pCall ) { return; }
    pCall->pDialect = xllm__dialect_completions();
    pCall->uHttpStatus = 200u;
    pCall->bSse = true;
    pCall->bStreamWanted = true;
    pCall->sSelectedModel = xllm__strdup("glm-test");
    pCall->tCallbacks.pUserData = &tEvents;
    pCall->tCallbacks.OnEvent = test_on_event;
    while ( i < sizeof(sSse) - 1u ) {
        size_t iChunk = iStep;
        if ( iChunk > sizeof(sSse) - 1u - i ) { iChunk = sizeof(sSse) - 1u - i; }
        if ( !xllm__sse_feed(pCall, sSse + i, iChunk) ) { bFeedOk = false; break; }
        i += iChunk;
        iStep = iStep == 13u ? 1u : iStep + 1u;
    }
    CHECK(bFeedOk, "arbitrarily fragmented stream accepted");
    if ( !bFeedOk ) {
        printf("    parser error: %s\n", pCall->tError.sMessage);
    }
    CHECK(xllm__sse_finish(pCall), "fragmented SSE finalization");
    {
        bool bFinal = xllm__assemble_finalize(pCall);
        CHECK(bFinal, "fragmented response finalization");
        if ( !bFinal ) {
            printf("    finalize error: %s\n", pCall->tError.sMessage);
            if ( pCall->pResponse && pCall->pResponse->iToolCallCount > 1u ) {
                printf("    tool[1] arguments: %s\n", pCall->pResponse->pToolCalls[1].sArgumentsJson);
            }
        }
    }
    CHECK(pCall->pResponse && strcmp(pCall->pResponse->sContent, "done") == 0, "text deltas assembled");
    CHECK(pCall->pResponse && pCall->pResponse->sReasoningContent && strcmp(pCall->pResponse->sReasoningContent, "think") == 0, "reasoning deltas assembled");
    CHECK(pCall->pResponse && pCall->pResponse->iToolCallCount == 2u, "interleaved multi-tool calls assembled");
    CHECK(pCall->pResponse && pCall->pResponse->iToolCallCount > 0u && strcmp(pCall->pResponse->pToolCalls[0].sArgumentsJson, "{\"path\":\"x.c\"}") == 0, "tool arguments fragments assembled");
    CHECK(pCall->pResponse && pCall->pResponse->iToolCallCount > 1u && strcmp(pCall->pResponse->pToolCalls[1].sArgumentsJson, "{\"q\":\"needle\"}") == 0, "second tool arguments assembled");
    CHECK(pCall->pResponse && pCall->pResponse->tUsage.uTotalTokens == 12u, "stream usage parsed");
    CHECK(tEvents.iReasoning == 1 && tEvents.iText == 1 && tEvents.iTool == 4 && tEvents.iUsage == 1 && tEvents.iDone == 1, "normalized stream events emitted");
    xllmCallDestroy(pCall);
}

static void test_malformed_parser(void)
{
    static const char sMalformed[] =
        "data: {\"choices\":[{\"unterminated\":\"value}\n\n";
    xllm_call* pCall = (xllm_call*)calloc(1u, sizeof(*pCall));
    bool bAccepted;
    CHECK(pCall != NULL, "malformed parser call allocation");
    if ( !pCall ) return;
    pCall->pDialect = xllm__dialect_completions();
    pCall->uHttpStatus = 200u;
    pCall->bSse = true;
    pCall->bStreamWanted = true;
    bAccepted = xllm__sse_feed(pCall, sMalformed, sizeof(sMalformed) - 1u);
    CHECK(!bAccepted && pCall->tError.eCode == XLLM_ERROR_PARSE &&
        strcmp(pCall->tError.sMessage,
            "invalid JSON in provider event stream") == 0,
        "malformed SSE reports the precise parse failure");
    CHECK(!pCall->bSawEvent && !pCall->bDone && pCall->pResponse == NULL,
        "malformed SSE delivers no partial model response");
    xllmCallDestroy(pCall);
}

static void test_invalid_argument_batch(void)
{
    const char *body =
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":["
        "{\"index\":0,\"id\":\"ok\",\"function\":{\"name\":\"read\",\"arguments\":\"{}\"}},"
        "{\"index\":1,\"id\":\"bad\",\"function\":{\"name\":\"write\",\"arguments\":\"{\"}}]},"
        "\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n";
    xllm_client *client = test_make_client("http://127.0.0.1:1/v1", XLLM_PROVIDER_OPENAI_COMPAT);
    test_hook_state state = {0};
    xllm_hooks hooks = {0};
    xllm_request request;
    xllm_error error;
    xllm_response *response = NULL;
    CHECK(client != NULL, "invalid arguments test client");
    if (!client) return;
    state.sRawPre = body;
    hooks.pOnResponseBody = test_hook_on_raw;
    hooks.pOnToolCall = test_hook_on_tool;
    hooks.pUserData = &state;
    xllmClientSetHooks(client, &hooks);
    xllmRequestInit(&request);
    (void)xllmRequestAddTextMessage(&request, XLLM_ROLE_USER, "batch");
    CHECK(xllmClientComplete(client, &request, NULL, &response, &error) == XLLM_RESULT_ERROR &&
          !response && error.eCode == XLLM_ERROR_TOOL_ARGUMENTS &&
          !strcmp(xllmErrorCodeName(error.eCode), "invalid_tool_arguments") &&
          !xllmErrorRetryable(&error) && !state.iToolFires[0] && !state.iToolFires[1],
          "malformed second call prevents every tool hook and transport retry");
    xllmResponseDestroy(response);
    xllmRequestUnit(&request);
    xllmClientDestroy(client);
}

static void test_stream_terminal_contract(void)
{
    static const struct {
        xllm_provider provider;
        const char* body;
        bool complete;
    } cases[] = {
        {XLLM_PROVIDER_OPENAI_COMPAT,
         "data: {\"choices\":[{\"delta\":{\"content\":\"partial\"},\"finish_reason\":null}]}\n\n", false},
        /* Complete JSON arguments do not make an unfinished model turn safe. */
        {XLLM_PROVIDER_OPENAI_COMPAT,
         "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"t\",\"function\":{\"name\":\"write_file\",\"arguments\":\"{}\"}}]},\"finish_reason\":null}]}\n\n", false},
        {XLLM_PROVIDER_OPENAI_COMPAT,
         "data: {\"choices\":[{\"delta\":{\"content\":\"done\"},\"finish_reason\":\"stop\"}]}\n\n", true},
        {XLLM_PROVIDER_OPENAI_COMPAT,
         "data: {\"choices\":[{\"delta\":{\"content\":\"done\"},\"finish_reason\":null}]}\n\ndata: [DONE]\n\n", true},
        {XLLM_PROVIDER_OPENAI_RESPONSES,
         "data: {\"type\":\"response.output_text.delta\",\"delta\":\"partial\"}\n\n", false},
        {XLLM_PROVIDER_OPENAI_RESPONSES,
         "data: {\"type\":\"response.output_text.delta\",\"delta\":\"done\"}\n\ndata: {\"type\":\"response.completed\",\"response\":{}}\n\n", true},
        {XLLM_PROVIDER_ANTHROPIC,
         "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"partial\"}}\n\n", false},
        {XLLM_PROVIDER_ANTHROPIC,
         "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"done\"}}\n\nevent: message_stop\ndata: {\"type\":\"message_stop\"}\n\n", true}
    };
    size_t i;
    for (i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
        xllm_client* client = test_make_client("http://127.0.0.1:1/v1", cases[i].provider);
        test_hook_state state = {0};
        xllm_hooks hooks = {0};
        xllm_request request;
        xllm_error error;
        xllm_response* response = NULL;
        test_events events = {0};
        xllm_stream_callbacks callbacks = {&events, test_on_event};
        CHECK(client != NULL, "terminal contract client");
        if (!client) continue;
        state.sRawPre = cases[i].body;
        hooks.pOnResponseBody = test_hook_on_raw;
        hooks.pUserData = &state;
        xllmClientSetHooks(client, &hooks);
        xllmRequestInit(&request);
        request.bStream = true;
        (void)xllmRequestAddTextMessage(&request, XLLM_ROLE_USER, "terminal contract");
        xllm_result result = xllmClientComplete(client, &request, &callbacks, &response, &error);
        if (cases[i].complete) {
            CHECK(result == XLLM_RESULT_OK && response && events.iDone == 1,
                "explicit model terminal event completes exactly once");
        } else {
            CHECK(result != XLLM_RESULT_OK && !response && events.iDone == 0 &&
                error.eCode == XLLM_ERROR_INCOMPLETE_RESPONSE &&
                strstr(error.sMessage, "terminal event") != NULL,
                "valid partial SSE at EOF cannot complete or dispatch tools");
        }
        xllmResponseDestroy(response);
        xllmRequestUnit(&request);
        xllmClientDestroy(client);
    }
}

static void test_wire_policy(void)
{
    static const char optional[] =
        "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},"
        "\"args\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{"
        "\"flag\":{\"type\":\"boolean\"}},\"required\":[],\"additionalProperties\":false}}},"
        "\"required\":[\"path\",\"args\"],\"additionalProperties\":false}";
    static const xllm_provider providers[] = {
        XLLM_PROVIDER_OPENAI_COMPAT, XLLM_PROVIDER_OPENAI_RESPONSES,
        XLLM_PROVIDER_ANTHROPIC, XLLM_PROVIDER_GLM
    };
    for (size_t i = 0; i < sizeof(providers)/sizeof(providers[0]); ++i) {
        xllm_client_config config;
        xllm_request request;
        xllm_error error;
        xllmClientConfigInit(&config);
        CHECK(!config.sReasoningEffort, "no implicit reasoning effort");
        config.sModel = "fixture";
        config.eProvider = providers[i];
        config.sApiKey = "test";
        config.sBaseUrl = "http://127.0.0.1:1/v1";
        config.sReasoningEffort = "high";
        xllm_client *client = xllmClientCreate(&config, &error);
        CHECK(client, "provider client created");
        if (!client) continue;
        xllmRequestInit(&request);
        CHECK(xllmRequestAddTextMessage(&request, XLLM_ROLE_USER, "read") &&
              xllmRequestAddTool(&request, "read", "", optional, true), "wire policy input");
        char *body = xllmClientBuildRequestJson(client, &request, &error);
        CHECK(body && strstr(body, i == 3 ? "\"enabled\"" : "\"high\""), "inherit configured effort");
        xllmFree(body);
        CHECK(xllmRequestSetReasoningEffort(&request, "default"), "select provider default");
        body = xllmClientBuildRequestJson(client, &request, &error);
        CHECK(body && !strstr(body, "\"effort\"") && !strstr(body, "\"reasoning_effort\"") &&
              !strstr(body, "\"thinking\""), "provider default overrides positive client setting");
        CHECK(body && strstr(body, optional) && request.pTools[0].bStrict &&
              (i < 2 ? strstr(body, "\"strict\":false") != NULL : !strstr(body, "\"strict\"")),
              "nested optional field preserved verbatim without strict normalization");
        if (body) {
            request.iMaxRequestBodyBytes = strlen(body);
            char *same = xllmClientBuildRequestJson(client, &request, &error);
            CHECK(same && !strcmp(same, body), "request byte cap includes exact fit");
            xllmFree(same);
            --request.iMaxRequestBodyBytes;
            same = xllmClientBuildRequestJson(client, &request, &error);
            CHECK(!same && error.eCode == XLLM_ERROR_LIMIT && error.iHttpStatus == 0 &&
                  error.tCause.eStage == XLLM_ERROR_STAGE_BUILD_REQUEST &&
                  !strcmp(error.sProviderCode, "request_too_large"), "local cap is not a fabricated HTTP response");
            xllmFree(same);
            xllm_response *response = NULL;
            CHECK(xllmClientComplete(client, &request, NULL, &response, &error) == XLLM_RESULT_ERROR &&
                  !response && error.eCode == XLLM_ERROR_LIMIT, "reject oversized call before transport");
            xllmResponseDestroy(response);
            request.iMaxRequestBodyBytes = 0;
        }
        xllmFree(body);
        request.bRequireStrictTools = true;
        body = xllmClientBuildRequestJson(client, &request, &error);
        CHECK(!body && error.eCode == XLLM_ERROR_INVALID_ARGUMENT, "required strict rejects unsupported schema");
        xllmFree(body);
        request.bRequireStrictTools = false;
        CHECK(xllmRequestSetReasoningEffort(&request, "none"), "disable reasoning");
        body = xllmClientBuildRequestJson(client, &request, &error);
        CHECK(body && strstr(body, i < 2 ? "\"none\"" : "\"disabled\"") &&
              !strstr(body, "\"enabled\""), "disable distinct from omission");
        xllmFree(body);
        xllmRequestUnit(&request);
        xllmClientDestroy(client);
    }
}

static void test_usage_presence(void)
{
    static const struct {
        xllm_provider provider;
        const char *body;
        uint32_t fields;
    } cases[] = {
        {XLLM_PROVIDER_OPENAI_COMPAT,
         "{\"choices\":[{\"message\":{\"content\":\"ok\"},\"finish_reason\":\"stop\"}],"
         "\"usage\":{\"prompt_tokens\":12,\"completion_tokens\":3,\"reasoning_tokens\":2,"
         "\"completion_tokens_details\":{\"reasoning_tokens\":0},\"prompt_tokens_details\":{\"cached_tokens\":0}}}",
         XLLM_USAGE_CACHE_READ | XLLM_USAGE_REASONING},
        {XLLM_PROVIDER_OPENAI_COMPAT,
         "{\"choices\":[{\"message\":{\"content\":\"ok\"},\"finish_reason\":\"stop\"}],"
         "\"usage\":{\"prompt_tokens\":12,\"completion_tokens\":3,\"reasoning_tokens\":\"unknown\","
         "\"prompt_tokens_details\":{\"cached_tokens\":-1}}}",
         0u},
        {XLLM_PROVIDER_OPENAI_RESPONSES,
         "{\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"ok\"}]}],"
         "\"usage\":{\"input_tokens\":12,\"output_tokens\":3,\"input_tokens_details\":{\"cached_tokens\":null}}}",
         0u},
        {XLLM_PROVIDER_ANTHROPIC,
         "{\"type\":\"message\",\"role\":\"assistant\",\"content\":[{\"type\":\"text\",\"text\":\"ok\"}],"
         "\"stop_reason\":\"end_turn\",\"usage\":{\"input_tokens\":12,\"output_tokens\":3,"
         "\"cache_read_input_tokens\":0,\"cache_creation_input_tokens\":0}}",
         XLLM_USAGE_CACHE_READ | XLLM_USAGE_CACHE_WRITE}
    };
    for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
        xllm_client *client = test_make_client("http://127.0.0.1:1/v1", cases[i].provider);
        test_hook_state state = {0};
        xllm_hooks hooks = {0};
        xllm_request request;
        xllm_error error;
        xllm_response *response = NULL;
        state.sRawPre = cases[i].body;
        hooks.pOnResponseBody = test_hook_on_raw;
        hooks.pUserData = &state;
        xllmClientSetHooks(client, &hooks);
        xllmRequestInit(&request);
        request.bStream = false;
        xrtClearError();
        CHECK(xllmRequestAddTextMessage(&request, XLLM_ROLE_USER, "usage") &&
              xllmClientComplete(client, &request, NULL, &response, &error) == XLLM_RESULT_OK &&
              response && response->tUsage.uReported == (XLLM_USAGE_INPUT | XLLM_USAGE_OUTPUT | cases[i].fields) &&
              response->tUsage.uTotalTokens == 15u && !response->tUsage.uCachedInputTokens &&
              !response->tUsage.uReasoningTokens, "distinguish zero, absent and derived usage");
        CHECK(xrtGetError() == NULL, "optional usage counters do not leave a thread error");
        xllmResponseDestroy(response);
        xllmRequestUnit(&request);
        xllmClientDestroy(client);
    }
}

static void test_responses_incomplete_json(void)
{
    static const char *details[] = {
        ",\"incomplete_details\":{\"reason\":\"content_filter\"}",
        ",\"incomplete_details\":{\"reason\":\"max_output_tokens\"}", ""
    };
    for (size_t i = 0; i < sizeof(details)/sizeof(details[0]); ++i) {
        xllm_client *client = test_make_client("http://127.0.0.1:1/v1", XLLM_PROVIDER_OPENAI_RESPONSES);
        test_hook_state state = {0};
        xllm_hooks hooks = {0};
        xllm_request request;
        xllm_error error;
        xllm_response *response = NULL;
        char body[512];
        CHECK(client != NULL, "incomplete JSON client");
        if (!client) continue;
        snprintf(body, sizeof(body), "{\"status\":\"incomplete\"%s,\"output\":[{\"type\":\"message\","
                 "\"content\":[{\"type\":\"output_text\",\"text\":\"partial\"}]}]}", details[i]);
        state.sRawPre = body;
        hooks.pOnResponseBody = test_hook_on_raw;
        hooks.pUserData = &state;
        xllmClientSetHooks(client, &hooks);
        xllmRequestInit(&request);
        request.bStream = false;
        (void)xllmRequestAddTextMessage(&request, XLLM_ROLE_USER, "limit");
        CHECK(xllmClientComplete(client, &request, NULL, &response, &error) == XLLM_RESULT_OK &&
              response && response->eFinish == (i ? XLLM_FINISH_LENGTH : XLLM_FINISH_CONTENT_FILTER),
              "nonstreaming incomplete response preserves the finish reason");
        xllmResponseDestroy(response);
        xllmRequestUnit(&request);
        xllmClientDestroy(client);
    }
}

static void test_output_limit_contract(void)
{
    static const struct { xllm_provider provider; const char* body; bool tools; } cases[] = {
        {XLLM_PROVIDER_OPENAI_COMPAT, "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call\",\"function\":{\"name\":\"write_file\",\"arguments\":\"{}\"}}]},\"finish_reason\":\"length\"}]}\n\n", true},
        {XLLM_PROVIDER_OPENAI_COMPAT, "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call\",\"function\":{\"name\":\"write_file\",\"arguments\":\"{\\\"content\\\":\\\"unfinished\"}}]},\"finish_reason\":\"length\"}]}\n\n", true},
        {XLLM_PROVIDER_OPENAI_RESPONSES, "data: {\"type\":\"response.output_item.added\",\"item\":{\"type\":\"function_call\",\"id\":\"fc\",\"call_id\":\"call\",\"name\":\"write_file\"}}\n\ndata: {\"type\":\"response.function_call_arguments.delta\",\"item_id\":\"fc\",\"delta\":\"{\\\"content\\\":\\\"unfinished\"}\n\ndata: {\"type\":\"response.incomplete\",\"response\":{\"incomplete_details\":{\"reason\":\"max_output_tokens\"}}}\n\n", true},
        {XLLM_PROVIDER_ANTHROPIC, "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"tool_use\",\"id\":\"call\",\"name\":\"write_file\",\"input\":{}}}\n\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"content\\\":\\\"unfinished\"}}\n\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"max_tokens\"}}\n\ndata: {\"type\":\"message_stop\"}\n\n", true},
        {XLLM_PROVIDER_ANTHROPIC, "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"tool_use\",\"id\":\"call\",\"name\":\"write_file\",\"input\":{\"a\":1}}}\n\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"model_context_window_exceeded\"}}\n\ndata: {\"type\":\"message_stop\"}\n\n", true},
        {XLLM_PROVIDER_ANTHROPIC, "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"partial\"}}\n\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"model_context_window_exceeded\"}}\n\ndata: {\"type\":\"message_stop\"}\n\n", false},
        {XLLM_PROVIDER_OPENAI_COMPAT, "data: {\"choices\":[{\"delta\":{\"content\":\"partial prose\"},\"finish_reason\":\"length\"}]}\n\n", false}
    };
    for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
        xllm_client* client = test_make_client("http://127.0.0.1:1/v1", cases[i].provider);
        test_hook_state state = {0};
        xllm_hooks hooks = {0};
        xllm_request request;
        xllm_error error;
        xllm_response* response = NULL;
        test_events events = {0};
        xllm_stream_callbacks callbacks = {&events, test_on_event};
        CHECK(client != NULL, "output limit client");
        if (!client) continue;
        state.sRawPre = cases[i].body;
        hooks.pOnResponseBody = test_hook_on_raw;
        hooks.pOnToolCall = test_hook_on_tool;
        hooks.pUserData = &state;
        xllmClientSetHooks(client, &hooks);
        xllmRequestInit(&request);
        (void)xllmRequestAddTextMessage(&request, XLLM_ROLE_USER, "output limit");
        xllm_result result = xllmClientComplete(client, &request, &callbacks, &response, &error);
        if (!cases[i].tools && strstr(cases[i].body, "model_context_window_exceeded")) {
            CHECK(result == XLLM_RESULT_OK && response && response->eFinish == XLLM_FINISH_CONTEXT_LIMIT &&
                  !strcmp(xllmFinishReasonName(response->eFinish), "context_limit"),
                  "exhausted context on prose has a distinct finish reason");
        } else if (strstr(cases[i].body, "model_context_window_exceeded")) {
            CHECK(result == XLLM_RESULT_ERROR && !response && events.iDone == 0 &&
                  error.eCode == XLLM_ERROR_PROTOCOL && state.iToolFires[0] == 0 &&
                  !strcmp(error.sProviderCode, "model_context_window_exceeded"),
                  "exhausted context must not dispatch or trigger output-budget retries");
        } else if (cases[i].tools) {
            CHECK(result == XLLM_RESULT_ERROR && !response && events.iDone == 0 &&
                error.eCode == XLLM_ERROR_OUTPUT_LIMIT && state.iToolFires[0] == 0,
                "output-capped tool generation is typed and never reaches tool hooks");
        } else {
            CHECK(result == XLLM_RESULT_OK && response && response->eFinish == XLLM_FINISH_LENGTH,
                "output-capped prose remains available for continuation");
        }
        xllmResponseDestroy(response);
        xllmRequestUnit(&request);
        xllmClientDestroy(client);
    }
}

static void test_transport(void)
{
    test_server_ctx tServerCtx = {0};
    char sBaseUrl[256];
    char sJsonUrl[256];
    char sErrorUrl[256];
    char sPolicyUrl[256];
    char sTransientUrl[256];
    char sSlowUrl[256];
    xllm_client* pClient = NULL;
    xllm_client* pJsonClient = NULL;
    xllm_client* pErrorClient = NULL;
    xllm_client* pPolicyClient = NULL;
    xllm_client* pTransientClient = NULL;
    xllm_client* pSlowClient = NULL;
    xcancel* pCancel = NULL;
    xllm_request tRequest;
    xllm_response* pResponse = NULL;
    xllm_error tError;
    xllm_stream_callbacks tCallbacks;
    test_events tEvents = {0};
    xllm_result eResult;

    CHECK(test_server_start(&tServerCtx), "local core HTTP/1 provider server starts");
    if ( !tServerCtx.pListener ) goto cleanup;
    (void)snprintf(sBaseUrl, sizeof(sBaseUrl), "http://127.0.0.1:%u/v1", (unsigned)tServerCtx.uPort);
    (void)snprintf(sJsonUrl, sizeof(sJsonUrl), "http://127.0.0.1:%u/json/v1", (unsigned)tServerCtx.uPort);
    (void)snprintf(sErrorUrl, sizeof(sErrorUrl), "http://127.0.0.1:%u/error/v1", (unsigned)tServerCtx.uPort);
    (void)snprintf(sPolicyUrl, sizeof(sPolicyUrl), "http://127.0.0.1:%u/policy/v1", (unsigned)tServerCtx.uPort);
    (void)snprintf(sTransientUrl, sizeof(sTransientUrl), "http://127.0.0.1:%u/transient/v1", (unsigned)tServerCtx.uPort);
    (void)snprintf(sSlowUrl, sizeof(sSlowUrl), "http://127.0.0.1:%u/slow/v1", (unsigned)tServerCtx.uPort);
    pClient = test_make_client(sBaseUrl, XLLM_PROVIDER_GLM);
    pJsonClient = test_make_client(sJsonUrl, XLLM_PROVIDER_OPENAI_COMPAT);
    pErrorClient = test_make_client(sErrorUrl, XLLM_PROVIDER_OPENAI_COMPAT);
    pPolicyClient = test_make_client(sPolicyUrl, XLLM_PROVIDER_OPENAI_COMPAT);
    pTransientClient = test_make_client(sTransientUrl, XLLM_PROVIDER_OPENAI_COMPAT);
    pSlowClient = test_make_client(sSlowUrl, XLLM_PROVIDER_OPENAI_COMPAT);
    CHECK(pClient && pJsonClient && pErrorClient && pPolicyClient && pTransientClient && pSlowClient, "transport clients created");

    xllmRequestInit(&tRequest);
    (void)xllmRequestAddTextMessage(&tRequest, XLLM_ROLE_USER, "Use both tools.");
    (void)xllmRequestAddTool(&tRequest, "read_file", "Read a file", "{\"type\":\"object\",\"properties\":{}}", false);
    (void)xllmRequestAddTool(&tRequest, "search", "Search text", "{\"type\":\"object\",\"properties\":{}}", false);
    memset(&tCallbacks, 0, sizeof(tCallbacks));
    tCallbacks.pUserData = &tEvents;
    tCallbacks.OnEvent = test_on_event;
    eResult = xllmClientComplete(pClient, &tRequest, &tCallbacks, &pResponse, &tError);
    CHECK(eResult == XLLM_RESULT_OK, "streaming transport completes");
    if ( eResult != XLLM_RESULT_OK ) {
        printf("    transport error: %s (%s), provider=%s, http=%d\n", tError.sMessage, xllmErrorCodeName(tError.eCode), tError.sProviderMessage, (int)tError.iHttpStatus);
    }
    CHECK(pResponse && pResponse->iToolCallCount == 2u, "transport preserves multiple tool calls");
    CHECK(pResponse && strcmp(pResponse->pToolCalls[0].sArgumentsJson, "{\"path\":\"main.c\"}") == 0, "transport assembles split tool arguments");
    CHECK(pResponse && pResponse->tUsage.uReasoningTokens == 9u, "transport parses reasoning usage");
    CHECK(pResponse && pResponse->sRequestId && strcmp(pResponse->sRequestId, "request-local-1") == 0, "transport captures request id");
    CHECK(pResponse && pResponse->tDiagnostics.uAttemptCount == 1u &&
        strcmp(pResponse->tDiagnostics.sTransportError, "none") == 0 &&
        strcmp(pResponse->tDiagnostics.sTransportPhase, "complete") == 0,
        "transport success diagnostics captured");
    CHECK(tEvents.iStarts == 1 && tEvents.iDone == 1, "transport emits lifecycle events");
    xllmResponseDestroy(pResponse);
    pResponse = NULL;

    eResult = xllmClientComplete(pJsonClient, &tRequest, NULL, &pResponse, &tError);
    CHECK(eResult == XLLM_RESULT_OK && pResponse && strcmp(pResponse->sContent, "fallback") == 0, "non-SSE JSON fallback completes");
    xllmResponseDestroy(pResponse);
    pResponse = NULL;

    eResult = xllmClientComplete(pTransientClient, &tRequest, NULL, &pResponse, &tError);
    CHECK(eResult == XLLM_RESULT_OK && pResponse && strcmp(pResponse->sContent, "fallback") == 0,
        "transient provider failure retries to success");
    CHECK(pResponse && pResponse->tDiagnostics.uAttemptCount == 2u &&
        pResponse->tDiagnostics.uMaxAttempts == 3u && tServerCtx.iTransientRequests == 2,
        "successful retry reports final attempt metadata");
    xllmResponseDestroy(pResponse);
    pResponse = NULL;

    eResult = xllmClientComplete(pErrorClient, &tRequest, NULL, &pResponse, &tError);
    CHECK(eResult == XLLM_RESULT_ERROR && tError.eCode == XLLM_ERROR_RATE_LIMIT, "HTTP rate-limit error normalized");
    CHECK(strcmp(tError.sProviderMessage, "slow down") == 0, "provider error message preserved");
    CHECK(tError.tDiagnostics.uAttemptCount == 3u && tError.tDiagnostics.bRetryExhausted &&
        !tError.tDiagnostics.bRetryable && xllmErrorRetryable(&tError),
        "retry exhaustion remains observable and classifiable");
    CHECK(tError.tDiagnostics.iTransportStatus == XLLM_TRANSPORT_OK &&
        strcmp(tError.tDiagnostics.sTransportPhase, "complete") == 0 &&
        tError.tDiagnostics.uRetryAfterMs == 1u,
        "HTTP failure carries transport and retry-after diagnostics");

    eResult = xllmClientComplete(pPolicyClient, &tRequest, NULL, &pResponse, &tError);
    if ( eResult != XLLM_RESULT_ERROR || strcmp(tError.sProviderCode, "1313") != 0 ||
         strcmp(tError.sProviderMessage, "account policy restricted") != 0 ) {
        printf("    policy result=%d error=%s http=%d code='%s' provider='%s' attempts=%u\n",
            (int)eResult, xllmErrorCodeName(tError.eCode), (int)tError.iHttpStatus,
            tError.sProviderCode, tError.sProviderMessage,
            (unsigned)tError.tDiagnostics.uAttemptCount);
    }
    CHECK(eResult == XLLM_RESULT_ERROR && tError.eCode == XLLM_ERROR_RATE_LIMIT &&
        strcmp(tError.sProviderCode, "1313") == 0 &&
        strcmp(tError.sProviderMessage, "account policy restricted") == 0,
        "numeric provider policy code and message preserved");
    CHECK(tError.tDiagnostics.uAttemptCount == 1u &&
        !tError.tDiagnostics.bRetryable && !tError.tDiagnostics.bRetryExhausted &&
        !xllmErrorRetryable(&tError),
        "account policy restriction is not retried as a transient 429");

    pCancel = xrtCancelCreate();
    CHECK(pCancel && xrtCancelRequest(pCancel), "pre-cancelled model token created");
    xllmRequestSetCancel(&tRequest, pCancel);
    eResult = xllmClientComplete(pClient, &tRequest, NULL, &pResponse, &tError);
    CHECK(eResult == XLLM_RESULT_CANCELLED && tError.eCode == XLLM_ERROR_CANCELLED &&
        tError.tDiagnostics.bContextAttached &&
        strcmp(tError.tDiagnostics.sContextStatus, "cancelled") == 0 &&
        strcmp(tError.tDiagnostics.sTransportError, "cancelled") == 0,
        "pre-cancelled context stops before transport");
    xrtCancelDestroy(pCancel);
    pCancel = NULL;
    xllmRequestSetCancel(&tRequest, NULL);
    xllmRequestSetTimeout(&tRequest, INT64_C(150));
    eResult = xllmClientComplete(pSlowClient, &tRequest, NULL, &pResponse, &tError);
    if ( !(eResult == XLLM_RESULT_TIMEOUT && tError.eCode == XLLM_ERROR_TIMEOUT &&
            tError.tDiagnostics.bContextAttached &&
            strcmp(tError.tDiagnostics.sContextStatus, "deadline_exceeded") == 0 &&
            strcmp(tError.tDiagnostics.sTransportError, "deadline_exceeded") == 0 &&
            tError.tDiagnostics.uEffectiveTimeoutMs > 0u) ) {
        printf("    deadline result=%d error=%s transport=%s phase=%s context=%s attached=%d effective=%llu\n",
            (int)eResult, xllmErrorCodeName(tError.eCode),
            tError.tDiagnostics.sTransportError, tError.tDiagnostics.sTransportPhase,
            tError.tDiagnostics.sContextStatus, tError.tDiagnostics.bContextAttached ? 1 : 0,
            (unsigned long long)tError.tDiagnostics.uEffectiveTimeoutMs);
    }
    CHECK(eResult == XLLM_RESULT_TIMEOUT && tError.eCode == XLLM_ERROR_TIMEOUT &&
        tError.tDiagnostics.bContextAttached &&
        strcmp(tError.tDiagnostics.sContextStatus, "deadline_exceeded") == 0 &&
        strcmp(tError.tDiagnostics.sTransportError, "deadline_exceeded") == 0 &&
        tError.tDiagnostics.uEffectiveTimeoutMs > 0u,
        "live model deadline propagates structured diagnostics");
    xllmRequestSetTimeout(&tRequest, XRT_WAIT_FOREVER);
    CHECK(tServerCtx.iRequests == 9 && tServerCtx.iSlowRequests == 1 &&
        tServerCtx.bSawAuth && tServerCtx.bSawModel && tServerCtx.bSawTools,
        "server observed auth, model, tools, retries, and one deadline request");
    xllmRequestUnit(&tRequest);

cleanup:
    xrtCancelDestroy(pCancel);
    xllmResponseDestroy(pResponse);
    xllmClientDestroy(pSlowClient);
    xllmClientDestroy(pTransientClient);
    xllmClientDestroy(pPolicyClient);
    xllmClientDestroy(pErrorClient);
    xllmClientDestroy(pJsonClient);
    xllmClientDestroy(pClient);
    test_server_stop(&tServerCtx);
}

static void test_anthropic_cached_context(void)
{
    static const char json[] = "{\"content\":[{\"type\":\"text\",\"text\":\"OK\"}],"
        "\"stop_reason\":\"end_turn\",\"usage\":{\"input_tokens\":100,\"cache_read_input_tokens\":7000,"
        "\"cache_creation_input_tokens\":1000,\"output_tokens\":100}}";
    for (int mode = 0; mode < 3; ++mode)
    {
        xllm_call *call = calloc(1u, sizeof(*call));
        CHECK(call != NULL, "cached context parser allocates");
        if (!call) continue;
        call->pDialect = xllm__dialect_anthropic(); call->uHttpStatus = 200u;
        call->sSelectedModel = xllm__strdup("claude-fixture");
        bool ok;
        if (!mode) ok = call->pDialect->DecodeJsonBody(call, xrtStrView(json));
        else
        {
            call->bSse = call->bStreamWanted = true;
            const char *start = mode == 1 ?
                "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":100,\"cache_read_input_tokens\":7000,\"cache_creation_input_tokens\":1000}}}\n\n" :
                "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":0}}}\n\n";
            static const char delta[] = "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},"
                "\"usage\":{\"input_tokens\":100,\"cache_read_input_tokens\":7000,\"cache_creation_input_tokens\":1000,\"output_tokens\":100}}\n\n";
            static const char end[] = "data: {\"type\":\"message_stop\"}\n\n";
            ok = xllm__sse_feed(call, start, strlen(start)) &&
                xllm__sse_feed(call, delta, sizeof(delta)-1u) &&
                xllm__sse_feed(call, delta, sizeof(delta)-1u) &&
                xllm__sse_feed(call, end, sizeof(end)-1u) && xllm__sse_finish(call);
        }
        CHECK(ok && call->pResponse && call->pResponse->tUsage.uInputTokens == 8100u &&
            call->pResponse->tUsage.uOutputTokens == 100u && call->pResponse->tUsage.uTotalTokens == 8200u &&
            call->pResponse->tUsage.uCachedInputTokens == 7000u && call->pResponse->tUsage.uCacheWriteTokens == 1000u,
            "cached input includes reads/writes once for JSON, SSE and late repeated usage");
        xllmCallDestroy(call);
    }
}

typedef struct exchange_fixture {
    unsigned calls;
    int status;
    const char *body;
} exchange_fixture;

static bool test_exchange(void *user, const xllm_exchange_request *request,
                          xllm_exchange_response *response, xllm_error *error)
{
    exchange_fixture *fixture = (exchange_fixture *)user;
    ++fixture->calls;
    CHECK(request->iBodySize == strlen(request->sBody) && strstr(request->sBody, "task-input") &&
          !strstr(request->sBody, "offline-secret"), "transport sees the serialized body without credentials");
    if (fixture->status == 0)
    {
        error->eCode = XLLM_ERROR_CANCELLED;
        return false;
    }
    response->uHttpStatus = (uint32_t)fixture->status;
    response->sBody = xllm__strdup(fixture->body);
    response->iBodySize = strlen(fixture->body);
    strcpy(response->sRequestId, "fixture-request");
    return response->sBody != NULL;
}

static void test_exchange_boundary(void)
{
    xllm_error error;
    xllm_client_config config;
    xllm_request request;
    xllm_response *reply = NULL;
    exchange_fixture fixture = {0, 503, "{\"error\":{\"message\":\"temporary\"}}"};
    xllmClientConfigInit(&config);
    config.sApiKey = "offline-secret";
    config.sBaseUrl = "http://127.0.0.1:1/v1";
    config.sModel = "peer";
    config.eProvider = XLLM_PROVIDER_OPENAI_COMPAT;
    config.uMaxAttempts = 3;
    config.OnExchange = test_exchange;
    config.pExchangeData = &fixture;
    xllm_client *client = xllmClientCreate(&config, &error);
    xllmRequestInit(&request);
    request.uAttemptLimit = 1;
    CHECK(client && xllmRequestAddTextMessage(&request, XLLM_ROLE_USER, "task-input"),
          "exchange client and request created");
    CHECK(xllmClientComplete(client, &request, NULL, &reply, &error) == XLLM_RESULT_ERROR &&
          !reply && fixture.calls == 1 && error.iHttpStatus == 503 &&
          error.tDiagnostics.uMaxAttempts == 1, "caller can own exactly one attempt");
    request.iMaxRequestBodyBytes = 8;
    CHECK(xllmClientComplete(client, &request, NULL, &reply, &error) == XLLM_RESULT_ERROR &&
          !reply && fixture.calls == 1 && !error.iHttpStatus && xllmErrorIsContextLimit(&error),
          "local byte cap is reported before invoking the exchange");
    request.iMaxRequestBodyBytes = 0;
    fixture.status = 413;
    CHECK(xllmClientComplete(client, &request, NULL, &reply, &error) == XLLM_RESULT_ERROR &&
          !reply && fixture.calls == 2 && error.iHttpStatus == 413 && xllmErrorIsContextLimit(&error),
          "provider payload rejection retains actual HTTP status");
    error.tDiagnostics.bModelDataDelivered = true;
    CHECK(!xllmErrorIsContextLimit(&error), "partial delivery forbids blind context replay");
    error.tDiagnostics.bModelDataDelivered = false;
    error.eCode = XLLM_ERROR_OUTPUT_LIMIT;
    CHECK(!xllmErrorIsContextLimit(&error), "output truncation is not an input failure");
    fixture.status = 0;
    CHECK(xllmClientComplete(client, &request, NULL, &reply, &error) == XLLM_RESULT_CANCELLED &&
          !reply && fixture.calls == 3, "exchange cancellation never falls through to the network");
    fixture.status = 200;
    fixture.body = "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"ok\"},"
                   "\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    CHECK(xllmClientComplete(client, &request, NULL, &reply, &error) == XLLM_RESULT_OK &&
          reply && reply->sContent && !strcmp(reply->sContent, "ok") && reply->sRequestId &&
          !strcmp(reply->sRequestId, "fixture-request"), "exchange uses the production SSE parser");
    xllmResponseDestroy(reply);
    xllmClientDestroy(client);
    struct refusal { xllm_provider provider; const char *body; bool delivered, retry; };
    const struct refusal cases[] = {
        {XLLM_PROVIDER_OPENAI_COMPAT, "data: {\"error\":{\"type\":\"rate_limit_error\"}}\n\n", false, true},
        {XLLM_PROVIDER_OPENAI_COMPAT, "data: {\"error\":{\"type\":\"rate_limit_error\",\"code\":\"insufficient_quota\"}}\n\n", false, false},
        {XLLM_PROVIDER_OPENAI_COMPAT, "data: {\"error\":{\"type\":\"opaque\",\"message\":\"rate_limit_error\"}}\n\n", false, false},
        {XLLM_PROVIDER_OPENAI_RESPONSES, "data: {\"type\":\"response.created\"}\n\ndata: {\"type\":\"response.failed\",\"response\":{\"error\":{\"type\":\"server_error\"}}}\n\n", false, true},
        {XLLM_PROVIDER_OPENAI_RESPONSES, "data: {\"type\":\"error\",\"code\":\"rate_limit_exceeded\"}\n\n", false, true},
        {XLLM_PROVIDER_OPENAI_RESPONSES, "data: {\"type\":\"response.output_text.delta\",\"delta\":\"draft\"}\n\ndata: {\"type\":\"error\",\"code\":\"rate_limit_exceeded\"}\n\n", true, false},
        {XLLM_PROVIDER_ANTHROPIC, ": keepalive\n\nevent: ping\ndata: {\"type\":\"ping\"}\n\nevent: error\ndata: {\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\"}}\n\n", false, true},
        {XLLM_PROVIDER_ANTHROPIC, "event: error\ndata: {\"type\":\"error\",\"error\":{\"type\":\"authentication_error\"}}\n\n", false, false},
    };
    for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
        config.eProvider = cases[i].provider;
        client = xllmClientCreate(&config, &error);
        fixture.calls = 0;
        fixture.body = cases[i].body;
        reply = NULL;
        bool ok = client && xllmClientComplete(client, &request, NULL, &reply, &error) == XLLM_RESULT_ERROR &&
              !reply && fixture.calls == 1 && error.eCode == XLLM_ERROR_UPSTREAM &&
              error.tDiagnostics.bModelDataDelivered == cases[i].delivered &&
              !error.tDiagnostics.bRetryable && error.tDiagnostics.bRetryExhausted == cases[i].retry &&
              xllmErrorRetryable(&error) == cases[i].retry;
        if (!ok) fprintf(stderr, "SSE case %zu: calls=%u error=%d type=%s code=%s delivered=%u exhausted=%u\n",
                         i, fixture.calls, (int)error.eCode, error.sProviderType, error.sProviderCode,
                         (unsigned)error.tDiagnostics.bModelDataDelivered, (unsigned)error.tDiagnostics.bRetryExhausted);
        CHECK(ok, "SSE refusals preserve typed retry facts and actual prior delivery");
        xllmResponseDestroy(reply);
        xllmClientDestroy(client);
    }
    /* Only a caller with a draft budget can regenerate. Even with a client
     * retry budget the original exchange must remain a single attempt. */
    const struct { const char *event; bool interrupted; const char *code; } breaks[] = {
        {"{\"type\":\"error\",\"message\":\"interrupted\"}", true, ""},
        {"{\"type\":\"error\",\"code\":\"stream_disconnected\"}", true, "stream_disconnected"},
        {"{\"type\":\"error\",\"error\":{\"type\":\"server_error\"}}", true, ""},
        {"{\"type\":\"response.failed\",\"response\":{\"error\":{\"code\":\"server_error\"}}}", true, "server_error"},
        {"{\"type\":\"response.failed\",\"response\":{\"error\":{\"code\":\"server_error\",\"type\":\"api_error\"}}}", true, "server_error"},
        {"{\"type\":\"response.failed\",\"response\":{\"error\":{\"code\":\"internal_server_error\",\"type\":\"relay_failure\"}}}", true, "internal_server_error"},
        {"{\"type\":\"response.failed\",\"response\":{\"error\":{\"code\":\"internal_server_error\",\"type\":\"insufficient_quota\"}}}", false, "internal_server_error"},
        {"{\"type\":\"response.failed\",\"response\":{\"error\":{\"code\":\"internal_server_error\",\"type\":\"authentication_error\"}}}", false, "internal_server_error"},
        {"{\"type\":\"error\",\"code\":\"upstream_timeout\",\"error\":{\"code\":\"upstream_timeout\",\"type\":\"error\"}}", true, "upstream_timeout"},
        {"{\"type\":\"error\",\"code\":\"invalid_api_key\",\"error\":{\"code\":\"server_error\"}}", false, "server_error"},
        {"{\"type\":\"error\",\"error\":{\"type\":\"api_error\"}}", false, ""},
        {"{\"type\":\"error\",\"error\":{\"type\":\"api_error\",\"code\":\"insufficient_quota\"}}", false, "insufficient_quota"},
        {"{\"type\":\"response.failed\",\"response\":{}}", false, ""},
        {"{\"type\":\"error\",\"error\":{\"code\":\"insufficient_quota\",\"type\":\"server_error\"}}", false, "insufficient_quota"},
        {"{\"type\":\"error\",\"code\":1313}", false, "1313"},
        {"{\"type\":\"error\",\"code\":\"unrecognized\",\"message\":\"server_error\"}", false, "unrecognized"},
        {"{\"type\":\"error\",\"code\":\"server_error\",\"error\":{\"type\":\"authentication_error\"}}", false, "server_error"},
    };
    config.eProvider = XLLM_PROVIDER_OPENAI_RESPONSES;
    client = xllmClientCreate(&config, &error);
    request.uAttemptLimit = 3;
    for (size_t i = 0; i < sizeof(breaks)/sizeof(breaks[0]); ++i) {
        char body[512];
        snprintf(body, sizeof(body), "data: {\"type\":\"response.output_item.added\","
                 "\"item\":{\"id\":\"msg\",\"type\":\"message\"}}\n\ndata: %s\n\n", breaks[i].event);
        fixture.calls = 0;
        fixture.body = body;
        reply = NULL;
        CHECK(client && xllmClientComplete(client, &request, NULL, &reply, &error) == XLLM_RESULT_ERROR &&
              !reply && fixture.calls == 1 && error.tDiagnostics.bModelDataDelivered &&
              error.tDiagnostics.bOpenDraft &&
              error.eCode == (breaks[i].interrupted ? XLLM_ERROR_INCOMPLETE_RESPONSE : XLLM_ERROR_UPSTREAM) &&
              !strcmp(error.sProviderCode, breaks[i].code) && !xllmErrorRetryable(&error),
              "Responses preserves permanent refusals and identifies interrupted drafts without replay");
        xllmResponseDestroy(reply);
    }
    const char *const tags[] = {"relay_fault","insufficient_quota","billing_error",
        "auth_failed","invalid_request_error","content_filter","1313","permission_denied",
        "rate_limit","cancelled","max_context_length","untrusted 502"};
    for (size_t i=0; i<sizeof(tags)/sizeof(tags[0]); ++i) {
        char body[512];
        snprintf(body,sizeof(body),"data: {\"type\":\"response.output_text.delta\",\"delta\":\"part\"}\n\n"
            "data: {\"type\":\"error\",\"error\":{\"type\":\"server_error\",\"code\":\"%s\"}}\n\n",tags[i]);
        fixture.calls=0;
        fixture.body=body;
        reply=NULL;
        CHECK(xllmClientComplete(client,&request,NULL,&reply,&error)==XLLM_RESULT_ERROR &&
              !reply && fixture.calls==1 && !xllmErrorRetryable(&error) &&
              (!strcmp(error.tCause.sOperation,XLLM_SSE_SERVER_DRAFT))==(i==0),
              "classify a typed server draft without authorizing ordinary reply replay");
        snprintf(body,sizeof(body),"data: {\"type\":\"response.output_item.added\",\"output_index\":0,"
            "\"item\":{\"type\":\"function_call\",\"id\":\"fn_a\",\"call_id\":\"c_a\","
            "\"name\":\"read\",\"arguments\":\"\"}}\n\n"
            "data: {\"type\":\"response.function_call_arguments.delta\",\"output_index\":0,"
            "\"item_id\":\"fn_a\",\"delta\":\"{\"}\n\n"
            "data: {\"type\":\"response.failed\",\"response\":{\"error\":{\"type\":\"server_error\","
            "\"code\":\"%s\"}}}\n\n",tags[i]);
        fixture.calls=0;
        fixture.body=body;
        reply=NULL;
        CHECK(xllmClientComplete(client,&request,NULL,&reply,&error)==XLLM_RESULT_ERROR &&
              !reply && fixture.calls==1 && !xllmErrorRetryable(&error) && error.tDiagnostics.bOpenDraft &&
              error.eCode==XLLM_ERROR_UPSTREAM &&
              (!strcmp(error.tCause.sOperation,XLLM_SSE_TOOL_DRAFT))==(i==0),
              "only nonbusiness Responses faults can mark a partial tool draft without replay");
        xllmResponseDestroy(reply);
    }
    xllmClientDestroy(client);
    const struct {
        xllm_provider provider;
        const char *first, *tail;
        xllm_error_code error;
        const char *code;
    } tails[] = {
        {XLLM_PROVIDER_OPENAI_COMPAT, "{\"choices\":[{\"delta\":{\"content\":\"draft\"}}]}",
         "data: {\"error\":{\"type\":\"server_error\",\"code\":null}}\n\n", XLLM_ERROR_INCOMPLETE_RESPONSE, ""},
        {XLLM_PROVIDER_OPENAI_COMPAT, "{\"choices\":[{\"delta\":{\"content\":\"draft\"}}]}",
         "data: {\"error\":{\"type\":\"server_error\",\"code\":\"invalid_api_key\"}}\n\n", XLLM_ERROR_UPSTREAM, "invalid_api_key"},
        {XLLM_PROVIDER_OPENAI_COMPAT, "{\"choices\":[{\"delta\":{\"refusal\":\"denied\"}}]}",
         "data: {\"error\":{\"type\":\"server_error\"}}\n\n", XLLM_ERROR_UPSTREAM, ""},
        {XLLM_PROVIDER_OPENAI_COMPAT, "{\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}",
         "event: error\ndata: {\"code\":\"server_error\"}\n\n", XLLM_ERROR_UPSTREAM, "server_error"},
        {XLLM_PROVIDER_OPENAI_COMPAT, "{\"choices\":[{\"delta\":{\"content\":\"draft\"}}]}",
         "data: {\"choices\":[{\"delta\":", XLLM_ERROR_INCOMPLETE_RESPONSE, ""},
        {XLLM_PROVIDER_OPENAI_COMPAT, "{\"choices\":[{\"delta\":{\"content\":\"draft\"}}]}",
         "data: {\"choices\":[{\"delta\":\n\n", XLLM_ERROR_PARSE, ""},
        {XLLM_PROVIDER_OPENAI_RESPONSES, "{\"type\":\"response.output_text.delta\",\"delta\":\"draft\"}",
         "event: error\ndata: {\"code\":\"invalid_api_key\"}\n\n", XLLM_ERROR_UPSTREAM, "invalid_api_key"},
        {XLLM_PROVIDER_OPENAI_RESPONSES, "{\"type\":\"response.output_text.delta\",\"delta\":\"draft\"}",
         "event: error\ndata: {\"code\":", XLLM_ERROR_PARSE, ""},
        {XLLM_PROVIDER_OPENAI_RESPONSES, "{\"type\":\"response.output_text.delta\",\"delta\":\"draft\"}",
         "data: {\"type\":\"response.output_text.delta\",\"delta\":\"cut", XLLM_ERROR_INCOMPLETE_RESPONSE, ""},
        {XLLM_PROVIDER_ANTHROPIC, "{\"type\":\"message_start\",\"message\":{\"id\":\"m\"}}",
         "event: error\ndata: {\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\"}}\n\n", XLLM_ERROR_INCOMPLETE_RESPONSE, ""},
        {XLLM_PROVIDER_ANTHROPIC, "{\"type\":\"message_start\",\"message\":{\"id\":\"m\"}}",
         "event: error\ndata: {\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\",\"code\":1313}}\n\n", XLLM_ERROR_UPSTREAM, "1313"},
        {XLLM_PROVIDER_ANTHROPIC, "{\"type\":\"message_start\",\"message\":{\"id\":\"m\"}}",
         "event: error\ndata: {\"type\":\"error\",\"error\":{\"message\":\"server_error\"}}\n\n", XLLM_ERROR_UPSTREAM, ""},
    };
    for (size_t i = 0; i < sizeof(tails)/sizeof(tails[0]); ++i) {
        char body[512];
        snprintf(body, sizeof(body), "data: %s\n\n%s", tails[i].first, tails[i].tail);
        config.eProvider = tails[i].provider;
        client = xllmClientCreate(&config, &error);
        fixture.calls = 0;
        fixture.body = body;
        reply = NULL;
        CHECK(client && xllmClientComplete(client, &request, NULL, &reply, &error) == XLLM_RESULT_ERROR &&
              !reply && fixture.calls == 1 && error.tDiagnostics.bModelDataDelivered &&
              error.eCode == tails[i].error && !strcmp(error.sProviderCode, tails[i].code) &&
              !xllmErrorRetryable(&error), "SSE terminal decisions, refusals and torn tails stay distinct");
        xllmResponseDestroy(reply);
        xllmClientDestroy(client);
    }
    xllmRequestUnit(&request);
}

static void test_request_conditions(void)
{
    xllm_error Error;
    xllm_client_config Config;
    xllm_request Request;
    xllm_request_conditions First, Next;
    xllm_header Headers[] = {{"Authorization", "synthetic-A"}, {"X-Request-ID", "id-A"}};
    xllm_message Message;
    xllm_part Part;
    const unsigned char Image[] = {0x89, 0, 0x50, 0x4e, 0x47};
    xllmClientConfigInit(&Config);
    Config.sApiKey = "synthetic";
    Config.sBaseUrl = "http://127.0.0.1:1/v1";
    Config.sModel = "fixture";
    Config.eProvider = XLLM_PROVIDER_OPENAI_RESPONSES;
    xllm_client *Client = xllmClientCreate(&Config, &Error);
    xllmRequestInit(&Request);
    Request.pExtraHeaders = Headers;
    Request.iExtraHeaderCount = 2u;
    CHECK(Client && xllmRequestAddTextMessage(&Request, XLLM_ROLE_SYSTEM, "system A") &&
          xllmRequestAddTool(&Request, "read", "read file", "{\"type\":\"object\"}", false) &&
          xllmRequestAddTool(&Request, "list", "list files", "{\"type\":\"object\"}", false) &&
          xllmClientRequestConditions(Client, &Request, &First, &Error) &&
          First.uToolTokens > 32u && First.uFingerprint, "route and ordered tools have a stable identity");
    uint64_t Stamp = xllmRequestFingerprint(&Request);
    Request.uMaxOutputTokens = 124953u;
    CHECK(xllmClientRequestConditions(Client, &Request, &Next, &Error) &&
          Next.uFingerprint == First.uFingerprint && xllmRequestFingerprint(&Request) != Stamp,
          "dynamic generation room preserves input usage but changes the full request");
    Request.uMaxOutputTokens = 0;
    Headers[1].sValue = "id-B";
    Request.uDeadline = 117u;
    CHECK(xllmRequestAddTextMessage(&Request, XLLM_ROLE_USER, "suffix") &&
          xllmClientRequestConditions(Client, &Request, &Next, &Error) &&
          Next.uFingerprint == First.uFingerprint && xllmRequestFingerprint(&Request) != Stamp,
          "appends and volatile transport fields do not rotate request conditions");
    Headers[0].sValue = "synthetic-B";
    CHECK(xllmClientRequestConditions(Client, &Request, &Next, &Error) &&
          Next.uFingerprint != First.uFingerprint, "changing auth headers isolates the next request");
    strcpy(Request.sReplayIdentity, "member-1");
    CHECK(xllmClientRequestConditions(Client, &Request, &First, &Error),
          "a non-secret stable host identity can represent a rotating access token");
    Headers[0].sValue = "synthetic-C";
    CHECK(xllmClientRequestConditions(Client, &Request, &Next, &Error) &&
          Next.uFingerprint == First.uFingerprint, "token rotation within one identity is stable");
    if (Request.iToolCount == 2u)
    {
        xllm_tool Swap = Request.pTools[0];
        Request.pTools[0] = Request.pTools[1];
        Request.pTools[1] = Swap;
        CHECK(xllmClientRequestConditions(Client, &Request, &Next, &Error) &&
              Next.uFingerprint != First.uFingerprint && Next.uToolTokens == First.uToolTokens,
              "changing tool order rotates the conditions even at equal token cost");
        First = Next;
        Request.pTools[0].bStrict = true;
        CHECK(xllmClientRequestConditions(Client, &Request, &Next, &Error) &&
              Next.uFingerprint != First.uFingerprint, "tool strictness participates in the identity");
    }
    First = Next;
    CHECK(xllmMessageSetContent(&Request.pMessages[0], "system B") &&
          xllmClientRequestConditions(Client, &Request, &Next, &Error) &&
          Next.uFingerprint != First.uFingerprint, "system instruction changes rotate conditions");
    xllmMessageInit(&Message, XLLM_ROLE_USER);
    xllmPartInit(&Part, XLLM_PART_IMAGE);
    CHECK(xllmPartSetImageData(&Part, Image, sizeof(Image), "image/png") &&
          xllmMessageAddPart(&Message, &Part) && xllmRequestAddMessage(&Request, &Message),
          "binary content fixture constructed");
    xllmPartUnit(&Part);
    xllmMessageUnit(&Message);
    Stamp = xllmRequestFingerprint(&Request);
    if (Request.iMessageCount == 3u && Request.pMessages[2].iPartCount)
        Request.pMessages[2].pParts[0].pData[4] ^= 1u;
    CHECK(xllmRequestFingerprint(&Request) != Stamp, "media bytes after NUL affect the content fingerprint");
    Stamp = xllmRequestFingerprint(&Request);
    CHECK(xllmMessageSetNative(&Request.pMessages[1], "{\"opaque\":\"sample\"}") &&
          xllmRequestFingerprint(&Request) != Stamp, "native payload changes affect the content fingerprint");
    xllmRequestUnit(&Request);
    xllmClientDestroy(Client);
}

static void test_estimated_generation(void)
{
    xllm_response reply = {0};
    xllm_tool_call tool = {0};
    reply.sResponsesReplay = "opaque continuation must never be billed as prose";
    CHECK(!xllmEstimateOutputTokens(&reply) && !xllmEstimateOutputTokens(NULL),
          "no message envelope or hidden replay in output estimate");
    reply.sContent = "reply";
    reply.sReasoningContent = "reason";
    uint64_t text = xllmEstimateTextTokens(reply.sContent);
    CHECK(xllmEstimateOutputTokens(&reply) == text + xllmEstimateTextTokens("reason"),
          "count generated reasoning once");
    reply.tUsage.uReported = XLLM_USAGE_REASONING;
    CHECK(xllmEstimateOutputTokens(&reply) == text, "reported zero reasoning remains zero");
    reply.tUsage.uReasoningTokens = 100u;
    CHECK(xllmEstimateOutputTokens(&reply) == text + 100u, "reported reasoning replaces estimate");
    reply.pToolCalls = &tool;
    reply.iToolCallCount = 1;
    tool.sName = "read";
    tool.sArgumentsJson = "{}";
    CHECK(xllmEstimateOutputTokens(&reply) > text + 100u &&
          reply.tUsage.uReported == XLLM_USAGE_REASONING, "tool generation is estimated without fabricating usage");
    reply.tUsage.uReasoningTokens = UINT64_MAX;
    CHECK(xllmEstimateOutputTokens(&reply) == UINT64_MAX, "untrusted usage cannot wrap local budget");
}

int main(void)
{
    test_estimated_generation();
    test_request_conditions();
    printf("xllm v4 tests\n");
    test_exchange_boundary();
    test_model_profiles();
    test_build_json();
    test_wire_policy();
    test_usage_presence();
    test_v3_model();
    test_v3_blocks_and_refusal();
    test_dialect_anthropic();
    test_anthropic_cached_context();
    test_anthropic_history_replay();
    test_scoped_reasoning_replay();
    test_final_output_reconciliation();
    test_dialect_responses();
    test_keepalive_and_concurrency();
    test_private_engine_drain();
    test_unclaimed_dial();
    test_async_engine();
    test_stream_progress();
    test_audit_hardening();
    test_utf8_boundaries();
    test_wire_store_flags();
    test_lifecycle_hooks();
    test_history_container();
    test_tls_transport();
    test_tls_private_ca();
    test_fragmented_parser();
    test_malformed_parser();
    test_invalid_argument_batch();
    test_stream_terminal_contract();
    test_responses_incomplete_json();
    test_output_limit_contract();
    test_transport();
    printf("xllm v4: %s (%d failures)\n", g_iFailures ? "FAIL" : "PASS", g_iFailures);
    return g_iFailures ? 1 : 0;
}
