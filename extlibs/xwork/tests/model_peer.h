/* Scripted Chat Completions peer. Assertions see only decoded wire bytes.
 * Replies (including tool calls) must survive the actual xllm SSE parser. */
#ifndef XWORK_TEST_MODEL_PEER_H
#define XWORK_TEST_MODEL_PEER_H

typedef xllm_result (*test_script_fn)(void *, const xllm_request *,
    const xllm_stream_callbacks *, xllm_response **, xllm_error *);

typedef struct test_peer {
    xllm_client *client;
    test_script_fn script;
    void *data;
} test_peer;

static bool test_peer_parse(xllm_request *request, xvalue *root)
{
    xvalue *messages = xwork__json_get(root, "messages");
    xvalue *tools = xwork__json_get(root, "tools");
    const char *model = xwork__json_text(root, "model");
    const char *effort = xwork__json_text(root, "reasoning_effort");
    if (!model || !messages || !xllmRequestSetModel(request, model) ||
        (effort && !xllmRequestSetReasoningEffort(request, effort))) return false;
    request->uMaxOutputTokens = (uint32_t)xwork__json_u64(root, "max_completion_tokens",
        xwork__json_u64(root, "max_tokens", 0, NULL), NULL);
    request->bParallelToolCalls = xwork__json_bool(root, "parallel_tool_calls", false, NULL);
    for (size_t i = 0; i < xrtValueCount(messages); ++i)
    {
        xvalue *item = xrtValueArrayGet(messages, i);
        const char *role = xwork__json_text(item, "role");
        const char *text = xwork__json_text(item, "content");
        char *parts = NULL;
        if (!role) return false;
        if (!text && xrtValueIs(xwork__json_get(item, "content"), XVALUE_ARRAY))
            text = parts = xrtJsonStringify(xwork__json_get(item, "content"), NULL, NULL);
        xllm_role kind = !strcmp(role, "assistant") ? XLLM_ROLE_ASSISTANT :
                         !strcmp(role, "tool") ? XLLM_ROLE_TOOL :
                         !strcmp(role, "user") ? XLLM_ROLE_USER : XLLM_ROLE_SYSTEM;
        bool ok = kind == XLLM_ROLE_TOOL ?
            xllmRequestAddToolResult(request, xwork__json_text(item, "tool_call_id"), text) :
            xllmRequestAddTextMessage(request, kind, text ? text : "");
        xrtFree(parts);
        if (!ok) return false;
    }
    for (size_t i = 0; tools && i < xrtValueCount(tools); ++i)
    {
        xvalue *fn = xwork__json_get(xrtValueArrayGet(tools, i), "function");
        char *parameters = xrtJsonStringify(xwork__json_get(fn, "parameters"), NULL, NULL);
        bool ok = parameters && xllmRequestAddTool(request, xwork__json_text(fn, "name"),
            xwork__json_text(fn, "description"), parameters, false);
        xrtFree(parameters);
        if (!ok) return false;
    }
    return true;
}

static bool test_peer_reply(xwork_buf *out, const xllm_response *reply)
{
    if (!xwork__buf_append_cstr(out, "data: {\"id\":\"test\",\"model\":") ||
        !xwork__json_string(out, reply->sModel ? reply->sModel : "mock-model") ||
        !xwork__buf_append_cstr(out, ",\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\",\"content\":") ||
        !xwork__json_string(out, reply->sContent ? reply->sContent : "")) return false;
    if (reply->iToolCallCount)
    {
        if (!xwork__buf_append_cstr(out, ",\"tool_calls\":[")) return false;
        for (size_t i = 0; i < reply->iToolCallCount; ++i)
        {
            const xllm_tool_call *call = &reply->pToolCalls[i];
            if ((i && !xwork__buf_append_char(out, ',')) ||
                !xwork__buf_appendf(out, "{\"index\":%u,\"type\":\"function\",\"id\":", (unsigned)i) ||
                !xwork__json_string(out, call->sId) ||
                !xwork__buf_append_cstr(out, ",\"function\":{\"name\":") ||
                !xwork__json_string(out, call->sName) ||
                !xwork__buf_append_cstr(out, ",\"arguments\":") ||
                !xwork__json_string(out, call->sArgumentsJson) ||
                !xwork__buf_append_cstr(out, "}}")) return false;
        }
        if (!xwork__buf_append_char(out, ']')) return false;
    }
    if (!xwork__buf_append_cstr(out, "},\"finish_reason\":") ||
        !xwork__json_string(out, reply->sFinishReason ? reply->sFinishReason :
            reply->iToolCallCount ? "tool_calls" : "stop") ||
        !xwork__buf_append_cstr(out, "}]")) return false;
    if (reply->tUsage.uInputTokens &&
        !xwork__buf_appendf(out, ",\"usage\":{\"prompt_tokens\":%llu,\"completion_tokens\":%llu}",
            (unsigned long long)reply->tUsage.uInputTokens, (unsigned long long)reply->tUsage.uOutputTokens))
        return false;
    return xwork__buf_append_cstr(out, "}\n\ndata: [DONE]\n\n");
}

static bool test_peer_exchange(void *data, const xllm_exchange_request *wire,
                               xllm_exchange_response *response, xllm_error *error)
{
    test_peer *peer = (test_peer *)data;
    xvalue *root = xrtJsonParse(xrtStrView(wire->sBody));
    xllm_request request;
    xllm_response *reply = NULL;
    xwork_buf out = {0};
    xllmRequestInit(&request);
    request.pCancel = wire->pCancel;
    request.uDeadline = wire->uDeadline;
    bool ok = root && test_peer_parse(&request, root);
    xrtValueRelease(root);
    if (ok)
    {
        xllm_result result = peer->script(peer->data, &request, NULL, &reply, error);
        ok = result == XLLM_RESULT_OK && reply && test_peer_reply(&out, reply);
        if (result == XLLM_RESULT_CANCELLED) error->eCode = XLLM_ERROR_CANCELLED;
        if (result == XLLM_RESULT_TIMEOUT) error->eCode = XLLM_ERROR_TIMEOUT;
        if (ok)
        {
            response->uHttpStatus = 200;
            snprintf(response->sRequestId, sizeof(response->sRequestId), "%s",
                     reply->sRequestId ? reply->sRequestId : "fixture");
            response->sBody = xwork__buf_detach(&out);
            response->iBodySize = strlen(response->sBody);
        }
    }
    xwork__buf_unit(&out);
    xllmResponseDestroy(reply);
    xllmRequestUnit(&request);
    return ok;
}

static void test_peer_release(void *lease, xllm_result result, const xllm_usage *usage, uint64_t estimate, const xllm_error *error)
{
    test_peer *peer = (test_peer *)lease;
    (void)result; (void)usage; (void)estimate; (void)error;
    xllmClientDestroy(peer->client);
    free(peer);
}

static bool test_peer_open(test_script_fn script, void *data, xwork_model_route *route, xllm_error *error)
{
    xllm_client_config config;
    test_peer *peer = (test_peer *)calloc(1, sizeof(*peer));
    if (!peer) return false;
    peer->script = script;
    peer->data = data;
    xllmClientConfigInit(&config);
    config.sBaseUrl = "http://127.0.0.1:1/v1";
    config.sApiKey = "local-test-only";
    config.sModel = "mock-model";
    config.eProvider = XLLM_PROVIDER_OPENAI_COMPAT;
    config.uMaxOutputTokens = 131072;
    config.uTimeoutMs = 0;
    config.OnExchange = test_peer_exchange;
    config.pExchangeData = peer;
    route->pClient = peer->client = xllmClientCreate(&config, error);
    route->pLease = peer;
    route->Release = test_peer_release;
    return route->pClient != NULL;
}

#define TEST_PEER(script) \
    static xllm_result script(void *, const xllm_request *, const xllm_stream_callbacks *, \
                              xllm_response **, xllm_error *); \
    static bool acquire_##script(void *data, const xwork_model_attempt *attempt, \
                                 xwork_model_route *route, xllm_error *error) \
    { \
        (void)attempt; \
        return test_peer_open(script, data, route, error); \
    }

#endif
