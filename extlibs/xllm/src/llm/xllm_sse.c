#include "../internal/xllm_internal.h"

/* Independent SSE framing limits: the HTTP body cap does not cover the
 * framing buffers, so a peer that never terminates a line or an event block
 * must not be able to grow them without bound. */
#define XLLM_SSE_LINE_LIMIT (1024u * 1024u)
#define XLLM_SSE_EVENT_LIMIT (16u * 1024u * 1024u)

static size_t xllm__sse_line_limit(const xllm_call *pCall)
{
    return pCall && pCall->uMaxSseLineBytes ? pCall->uMaxSseLineBytes : XLLM_SSE_LINE_LIMIT;
}

static size_t xllm__sse_event_limit(const xllm_call *pCall)
{
    return pCall && pCall->uMaxSseEventBytes ? pCall->uMaxSseEventBytes : XLLM_SSE_EVENT_LIMIT;
}

static bool xllm__sse_interruption_tag(xstrview tag)
{
    return !tag.Size || xllm__view_is(tag, "stream_error") ||
           xllm__view_is(tag, "stream_disconnected") || xllm__view_is(tag, "server_error") ||
           xllm__view_is(tag, "internal_server_error") || xllm__view_is(tag, "overloaded_error") ||
           xllm__view_is(tag, "service_unavailable") || xllm__view_is(tag, "gateway_timeout") ||
           xllm__view_is(tag, "upstream_timeout") || xllm__view_is(tag, "bad_gateway");
}

bool xllm__sse_open_draft(const xllm_call *call)
{
    const xllm_response *r = call->pResponse;
    return call->bSawEvent && !call->bDone && call->uHttpStatus >= 200 && call->uHttpStatus < 300 &&
           !(r && (r->sRefusal || (r->sFinishReason && r->sFinishReason[0])));
}

/* A nested code can veto a generic temporary type. Preserve both fields,
 * including numeric provider codes. Only the Responses error event permits
 * an untagged interruption. A regular JSON error never comes through here. */
static bool xllm__sse_nonbusiness_tag(xstrview type)
{
    static const char *const veto[] = {
        "auth","permission","denied","forbid","request","invalid","unsupported","config",
        "account","credential","key","token","quota","limit","rate","balance","billing",
        "payment","credit","policy","safety","content","filter","refus","block","cancel",
        "moderation","context","length","input","access","budget","subscription","exhaust",
        "fund","insufficien","reject","restrict","disabled","usage","exceed","suspend",
        "too_many","too_large","entitlement","prohibit","denial","expired",
        "unauthor","license","banned","abuse","security","unsafe","malformed","forbidden",
        "not_found","not_allowed","not_supported","misuse"
    };
    char tag[96];
    if (type.Size >= sizeof(tag)) return false;
    for (size_t i=0; i<type.Size; ++i) {
        unsigned char c=(unsigned char)type.Data[i];
        if (c < 33 || c >= 127) return false;
        tag[i]=(char)(c>='A' && c<='Z' ? c+32 : c);
    }
    tag[type.Size]=0;
    for (size_t i=0;i<sizeof(veto)/sizeof(veto[0]);++i)
        if (strstr(tag,veto[i])) return false;
    return true;
}

/* Attest to the shape of an unfinished Responses draft. Only the caller
 * knows whether it can discard the generation without repeating effects. */
static bool xllm__sse_server_fault(const xllm_call *call, xstrview code, xstrview type)
{
    if (call->pDialect != xllm__dialect_responses() || call->bCompactionTrigger ||
        !call->pResponse || !xllm__view_is(type,"server_error") ||
        !code.Data || !code.Size || code.Size >= sizeof(call->tError.sProviderCode)) return false;
    if (xllm__view_is(code, "500") || xllm__view_is(code,"502") ||
        xllm__view_is(code, "503") || xllm__view_is(code,"504")) return true;
    if (!(code.Data[0]>='a' && code.Data[0]<='z') &&
        !(code.Data[0]>='A' && code.Data[0]<='Z')) return false;
    for (size_t i=1; i<code.Size; ++i) {
        unsigned char c=(unsigned char)code.Data[i];
        if (!((c>='a' && c<='z') || (c>='A' && c<='Z') || c=='_' || c=='-' || c=='.')) return false;
    }
    return xllm__sse_nonbusiness_tag(code);
}

static bool xllm__sse_failure_wrapper(const xllm_call *call, xstrview code, xstrview type)
{
    if (!code.Size) return false;
    if (xllm__view_is(type, "api_error") || xllm__view_is(type, "error")) return true;
    /* Some Responses relays put a provider-specific class around an explicit
     * internal failure. Limit this exception to a structural draft. Refusals,
     * invalid requests and billing errors must never be reclassified. */
    if (call->pDialect != xllm__dialect_responses() ||
        call->eLastProgress != XLLM_PROGRESS_NONE ||
        !xllm__view_is(code, "internal_server_error") || !type.Data || type.Size >= 96u)
        return false;
    return xllm__sse_nonbusiness_tag(type);
}

void xllm__sse_provider_error(xllm_call *call, xvalue *envelope, bool allowUntagged,
                              const char *message)
{
    xvalue *nested = xllm__json_get(envelope, "error");
    xvalue *inner = xllm__json_get(nested, "code");
    xvalue *outer = xllm__json_get(envelope, "code");
    if (inner && xrtValueType(inner) == XVALUE_NULL) inner = NULL;
    if (outer && xrtValueType(outer) == XVALUE_NULL) outer = NULL;
    xvalue *raw = inner ? inner : outer;
    xstrview code = xllm__json_text(inner ? nested : envelope, "code");
    xstrview type = xllm__json_text(nested, "type");
    xstrview detail = xllm__json_text(nested, "message");
    xllm_error *error = &call->tError;
    int64 number;
    if (!detail.Data) detail = xllm__json_text(envelope, "message");
    if (!type.Data && call->pDialect == xllm__dialect_completions()) {
        xstrview top = xllm__json_text(envelope, "type");
        if (!xllm__view_is(top, "error")) type = top;
    }
    if (code.Data) xllm__copy_view(error->sProviderCode, sizeof(error->sProviderCode), code);
    else if (raw && xrtValueGetInt(raw, &number))
        (void)snprintf(error->sProviderCode, sizeof(error->sProviderCode), "%lld", (long long)number);
    if (type.Data) xllm__copy_view(error->sProviderType, sizeof(error->sProviderType), type);
    if (detail.Data) xllm__copy_view(error->sProviderMessage, sizeof(error->sProviderMessage), detail);

    /* A wrapper is neutral only alongside a specific transient code.
     * A conflicting business type or unknown code must still veto replay. */
    bool wrapper = xllm__sse_failure_wrapper(call, code, type);
    bool open = xllm__sse_open_draft(call) &&
        (!nested || xrtValueType(nested) == XVALUE_OBJECT) &&
        (!raw || code.Data) && (!xllm__json_get(nested, "type") || type.Data) &&
        (!(inner && outer) || (code.Size && xrtStrEqual(code, xllm__json_text(envelope, "code")))) &&
        (allowUntagged || code.Size || type.Size);
    bool incomplete = open &&
        xllm__sse_interruption_tag(code) && (wrapper || xllm__sse_interruption_tag(type));
    xllm__error_set(error, incomplete ? XLLM_ERROR_INCOMPLETE_RESPONSE : XLLM_ERROR_UPSTREAM,
                    incomplete ? "provider interrupted an unfinished response stream" : message);
    if (open && !incomplete && xllm__sse_server_fault(call,code,type)) {
        /* Deferred decoding has no live progress clock. Inspect the assembled
         * blocks so mixed drafts never qualify as private text summaries. */
        bool text = false, tool = call->pResponse->iToolCallCount != 0;
        for (size_t i=0; i<call->pResponse->iBlockCount; ++i) {
            const xllm_block *block = &call->pResponse->pBlocks[i];
            if (block->eKind == XLLM_BLOCK_TOOL_CALL) tool = true;
            if (block->eKind == XLLM_BLOCK_TEXT && block->sText &&
                block->sText[strspn(block->sText," \r\n\t")]) text = true;
        }
        if (tool) strcpy(error->tCause.sOperation, XLLM_SSE_TOOL_DRAFT);
        else if (text) strcpy(error->tCause.sOperation, XLLM_SSE_SERVER_DRAFT);
    }
}

/* SSE framing: split the byte stream into lines, collect field values into
 * per-event buffers, and dispatch the assembled field set to the active
 * dialect when a blank line closes an event. Arbitrary fragmentation is
 * safe; a final unterminated line is flushed by xllm__sse_finish. */

static bool xllm__sse_dispatch(xllm_call *pCall)
{
    bool bOk = true;
    if (pCall->tEventData.iLen)
    {
        xllm_sse_fields tFields;
        tFields.tEvent.Data =
            pCall->bHaveEventName && pCall->tEventName.iLen ? pCall->tEventName.pData : NULL;
        tFields.tEvent.Size = pCall->bHaveEventName ? pCall->tEventName.iLen : 0u;
        tFields.tData.Data = pCall->tEventData.pData;
        tFields.tData.Size = pCall->tEventData.iLen;
        tFields.tId.Data = NULL;
        tFields.tId.Size = 0u;
        bOk = pCall->pDialect->DecodeSseEvent(pCall, &tFields);
    }
    pCall->tEventData.iLen = 0u;
    if (pCall->tEventData.pData)
    {
        pCall->tEventData.pData[0] = '\0';
    }
    pCall->tEventName.iLen = 0u;
    pCall->bHaveEventName = false;
    return bOk;
}

static bool xllm__sse_process_line(xllm_call *pCall, const char *sLine, size_t iLen)
{
    const char *sValue;
    size_t iValueLen;
    bool bData;
    size_t iLimit;
    size_t iSeparator;
    if (iLen && sLine[iLen - 1u] == '\r')
    {
        --iLen;
    }
    if (iLen == 0u)
    {
        return xllm__sse_dispatch(pCall);
    }
    if (sLine[0] == ':')
    {
        return true;
    }
    if (iLen >= 5u && memcmp(sLine, "data:", 5u) == 0)
    {
        sValue = sLine + 5u;
        iValueLen = iLen - 5u;
        bData = true;
    }
    else if (iLen >= 6u && memcmp(sLine, "event:", 6u) == 0)
    {
        sValue = sLine + 6u;
        iValueLen = iLen - 6u;
        bData = false;
    }
    else if (iLen >= 3u && memcmp(sLine, "id:", 3u) == 0)
    {
        /* Collected by the framing contract but unused by shipped dialects. */
        return true;
    }
    else if (iLen >= 6u && memcmp(sLine, "retry:", 6u) == 0)
    {
        return true;
    }
    else
    {
        return true;
    }
    if (iValueLen && *sValue == ' ')
    {
        ++sValue;
        --iValueLen;
    }
    if (bData)
    {
        iLimit = xllm__sse_event_limit(pCall);
        iSeparator = pCall->tEventData.iLen ? 1u : 0u;
        if (iValueLen > iLimit || iSeparator > iLimit - iValueLen ||
            pCall->tEventData.iLen > iLimit - iValueLen - iSeparator)
        {
            xllm__error_set(&pCall->tError, XLLM_ERROR_LIMIT,
                            "provider event exceeds the configured SSE event limit");
            return false;
        }
        if (pCall->tEventData.iLen && !xllm__buf_append_char(&pCall->tEventData, '\n'))
            goto oom;
        if (!xllm__buf_append(&pCall->tEventData, sValue, iValueLen))
            goto oom;
        return true;
    }
    iLimit = xllm__sse_line_limit(pCall);
    iSeparator = pCall->tEventName.iLen ? 1u : 0u;
    if (iValueLen > iLimit || iSeparator > iLimit - iValueLen ||
        pCall->tEventName.iLen > iLimit - iValueLen - iSeparator)
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_LIMIT,
                        "provider event name exceeds the configured SSE line limit");
        return false;
    }
    if (pCall->tEventName.iLen && !xllm__buf_append_char(&pCall->tEventName, '\n'))
        goto oom;
    pCall->bHaveEventName = true;
    if (!xllm__buf_append(&pCall->tEventName, sValue, iValueLen))
        goto oom;
    return true;
oom:
    xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                    "failed to buffer provider event fields");
    return false;
}

bool xllm__sse_feed(xllm_call *pCall, const void *pData, size_t iLen)
{
    const unsigned char *p = (const unsigned char *)pData;
    size_t iStart = 0u;
    size_t iLimit;
    size_t i;
    if (!pCall || !pCall->pDialect || (!pData && iLen))
    {
        return false;
    }
    iLimit = xllm__sse_line_limit(pCall);
    for (i = 0u; i < iLen; ++i)
    {
        if (p[i] != '\n')
        {
            continue;
        }
        if (i > iStart && !xllm__buf_append(&pCall->tLine, p + iStart, i - iStart))
            goto oom;
        if (!xllm__sse_process_line(pCall, pCall->tLine.pData ? pCall->tLine.pData : "",
                                    pCall->tLine.iLen))
            return false;
        pCall->tLine.iLen = 0u;
        if (pCall->tLine.pData)
        {
            pCall->tLine.pData[0] = '\0';
        }
        iStart = i + 1u;
    }
    if (iStart < iLen)
    {
        size_t iTail = iLen - iStart;
        if (pCall->tLine.iLen > iLimit || iTail > iLimit - pCall->tLine.iLen)
        {
            xllm__error_set(&pCall->tError, XLLM_ERROR_LIMIT,
                            "provider event exceeds the configured SSE line limit");
            return false;
        }
        if (!xllm__buf_append(&pCall->tLine, p + iStart, iLen - iStart))
            goto oom;
    }
    return true;
oom:
    xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                    "failed to buffer provider event stream");
    return false;
}

bool xllm__sse_finish(xllm_call *pCall)
{
    if (!pCall)
    {
        return false;
    }
    bool tail = pCall->tLine.iLen >= 5u && !memcmp(pCall->tLine.pData, "data:", 5u);
    if (pCall->tLine.iLen)
    {
        if (!xllm__sse_process_line(pCall, pCall->tLine.pData, pCall->tLine.iLen))
            return false;
        pCall->tLine.iLen = 0u;
    }
    /* Only an unterminated data line ending inside a JSON object can be
     * a torn tail. A complete malformed event, an explicit error event and
     * anything after a terminal decision keep their original classification. */
    size_t len = pCall->tEventData.iLen;
    const char *data = pCall->tEventData.pData;
    xstrview event = {pCall->tEventName.pData, pCall->tEventName.iLen};
    bool torn = tail && len && data[0] == '{' && data[len - 1u] != '}' &&
        xllm__sse_open_draft(pCall) && !xllm__view_is(event, "error") &&
        !xllm__view_is(event, "response.failed");
    if (len && !xllm__sse_dispatch(pCall))
    {
        if (torn && pCall->tError.eCode == XLLM_ERROR_PARSE)
            xllm__error_set(&pCall->tError, XLLM_ERROR_INCOMPLETE_RESPONSE,
                            "provider event stream ended inside an unfinished event");
        return false;
    }
    return true;
}

void xllm__sse_reset(xllm_call *pCall)
{
    if (!pCall)
    {
        return;
    }
    pCall->tEventData.iLen = 0u;
    pCall->tEventName.iLen = 0u;
    pCall->tLine.iLen = 0u;
    pCall->bHaveEventName = false;
}
