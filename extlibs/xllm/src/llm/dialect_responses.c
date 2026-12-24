#include "../internal/xllm_internal.h"

/* OpenAI Responses dialect.
 *
 * Request: system messages lift to the top-level instructions field; the
 * conversation rides a typed input item array (message / function_call /
 * function_call_output). Streaming: typed events in the data payload
 * (response.output_text.delta, response.reasoning_summary_text.delta,
 * response.function_call_arguments.delta, response.completed/failed/
 * incomplete). Stateless usage only: previous_response_id and server-side
 * state are deliberately not used. */

static size_t xllm__responses_build_auth(const xllm_client *pClient, xllm_auth_header *pOut,
                                         size_t iCap)
{
    size_t iKeyLen;
    if (!pClient || !pOut || !iCap || !pClient->sApiKey[0])
    {
        return 0u;
    }
    iKeyLen = strlen(pClient->sApiKey);
    pOut[0].sValue = (char *)xllm__malloc(iKeyLen + 8u);
    if (!pOut[0].sValue)
    {
        return 0u;
    }
    memcpy(pOut[0].sValue, "Bearer ", 7u);
    memcpy(pOut[0].sValue + 7u, pClient->sApiKey, iKeyLen + 1u);
    xllm__copy_text(pOut[0].sName, sizeof(pOut[0].sName), "Authorization");
    return 1u;
}

static bool xllm__responses_append_input_image(xllm_buf *pBuf, const xllm_part *pPart,
                                               xllm_error *pError)
{
    if (pPart->sSourceUrl && pPart->sSourceUrl[0])
    {
        if (!xllm__buf_append_cstr(pBuf, "{\"type\":\"input_image\",\"image_url\":") ||
            !xllm__json_string(pBuf, pPart->sSourceUrl) || !xllm__buf_append_char(pBuf, '}'))
        {
            return false;
        }
        return true;
    }
    if (pPart->pData && pPart->iDataSize)
    {
        str sEncoded = xrtBase64EncodeNew(pPart->pData, pPart->iDataSize, NULL);
        bool bOk;
        if (!sEncoded)
        {
            return false;
        }
        bOk = xllm__buf_append_cstr(pBuf, "{\"type\":\"input_image\",\"image_url\":\"data:") &&
              xllm__buf_append_cstr(pBuf, pPart->sMediaType ? pPart->sMediaType : "image/png") &&
              xllm__buf_append_cstr(pBuf, ";base64,") && xllm__buf_append_cstr(pBuf, sEncoded) &&
              xllm__buf_append_cstr(pBuf, "\"}");
        xrtFree(sEncoded);
        return bOk;
    }
    xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT, "image part has neither bytes nor URL");
    return false;
}

static bool xllm__responses_append_content_part(xllm_buf *pBuf, const xllm_part *pPart,
                                                bool bOutput, xllm_error *pError)
{
    switch (pPart->eKind)
    {
    case XLLM_PART_TEXT:
        if (!xllm__buf_append_cstr(pBuf, bOutput ? "{\"type\":\"output_text\",\"text\":"
                                                 : "{\"type\":\"input_text\",\"text\":") ||
            !xllm__json_string(pBuf, pPart->sText ? pPart->sText : "") ||
            !xllm__buf_append_char(pBuf, '}'))
        {
            return false;
        }
        return true;
    case XLLM_PART_IMAGE:
        return xllm__responses_append_input_image(pBuf, pPart, pError);
    case XLLM_PART_NATIVE:
        return xllm__buf_append_cstr(pBuf, pPart->sText ? pPart->sText : "{}");
    default:
        /* audio/file inputs are not mapped on this dialect yet. */
        xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                        "content part kind is not supported by the responses dialect");
        return false;
    }
}

/* Stateless continuation. Keep the opaque items in their original positions.
 * Store only spans for assistant text and references to accepted calls. Never
 * replay an old command, or a second copy of text, from provider JSON. */
static bool xllm__responses_is(xstrview tValue, const char *s)
{
    return tValue.Data && tValue.Size == strlen(s) && !memcmp(tValue.Data, s, tValue.Size);
}

/* A persisted conversation may be reopened with another model, provider or
 * credential. Never forward state across those boundaries. */
static bool xllm__responses_scope(const xllm_client *pClient, const char *sModel, char sHex[65])
{
    static const char sDigits[] = "0123456789abcdef";
    xsha256 tHash;
    unsigned char aDigest[32];
    size_t i;
    if (!pClient || !pClient->sBaseUrl || !pClient->sApiKey || !sModel) return false;
    xrtSha256Init(&tHash);
    if (!xrtSha256Update(&tHash, pClient->sBaseUrl, strlen(pClient->sBaseUrl) + 1u) ||
        !xrtSha256Update(&tHash, sModel, strlen(sModel) + 1u) ||
        !xrtSha256Update(&tHash, pClient->sApiKey, strlen(pClient->sApiKey)) ||
        !xrtSha256Final(&tHash, aDigest)) return false;
    for (i = 0; i < sizeof(aDigest); ++i) {
        sHex[2*i] = sDigits[aDigest[i] >> 4];
        sHex[2*i+1] = sDigits[aDigest[i] & 15];
    }
    sHex[64] = 0;
    return true;
}

static bool xllm__responses_write_value(xllm_buf *pBuf, xvalue *pValue)
{
    size_t n = 0;
    char *s = xrtJsonStringify(pValue, false, &n);
    bool ok = s && xllm__buf_append(pBuf, s, n);
    xrtFree(s);
    return ok;
}

static bool xllm__responses_copy_field(xllm_buf *pBuf, xvalue *pItem, const char *sKey)
{
    xvalue *pValue = xllm__json_get(pItem, sKey);
    return !pValue || xrtValueType(pValue) != XVALUE_STRING || (
        xllm__buf_append_char(pBuf, ',') && xllm__json_string(pBuf, sKey) &&
        xllm__buf_append_char(pBuf, ':') && xllm__responses_write_value(pBuf, pValue));
}

static bool xllm__responses_capture(xllm_call *pCall, xvalue *pOutput)
{
    xllm_buf tBuf = {0};
    char sScope[65];
    size_t i, n, count = 0;
    bool needed = false;
    xllm_response *pResponse;
    if (!pOutput || xrtValueType(pOutput) != XVALUE_ARRAY) return true;
    n = xrtValueCount(pOutput);
    for (i = 0; i < n; ++i) {
        xvalue *item = xrtValueArrayGet(pOutput, i);
        if (xllm__responses_is(xllm__json_text(item, "type"), "reasoning") ||
            xllm__json_text(item, "phase").Size || xllm__json_text(item, "encrypted_content").Size) {
            needed = true;
            break;
        }
    }
    if (!needed || !xllm__responses_scope(pCall->pClient, pCall->sSelectedModel, sScope)) return true;
    pResponse = xllm__assemble_ensure(pCall);
    if (!pResponse || !xllm__buf_append_cstr(&tBuf, XLLM_RESPONSES_REPLAY_PREFIX) ||
        !xllm__buf_append_cstr(&tBuf, sScope) || !xllm__buf_append_cstr(&tBuf, "\",\"items\":[")) goto fail;
    for (i = 0; i < n; ++i) {
        xvalue *item = xrtValueArrayGet(pOutput, i);
        xstrview type = xllm__json_text(item, "type");
        bool reasoning = xllm__responses_is(type, "reasoning");
        bool message = xllm__responses_is(type, "message");
        if (!reasoning && !message && !xllm__responses_is(type, "function_call")) continue;
        if (count++ && !xllm__buf_append_char(&tBuf, ',')) goto fail;
        if (reasoning) {
            if (!xllm__responses_write_value(&tBuf, item)) goto fail;
            continue;
        }
        if (message) {
            xvalue *parts = xllm__json_get(item, "content");
            size_t j, bytes = 0;
            char number[32];
            for (j = 0; parts && j < xrtValueCount(parts); ++j) {
                xvalue *part = xrtValueArrayGet(parts, j);
                if (xllm__responses_is(xllm__json_text(part, "type"), "output_text"))
                    bytes += xllm__json_text(part, "text").Size;
            }
            snprintf(number, sizeof(number), "%llu", (unsigned long long)bytes);
            if (!xllm__buf_append_cstr(&tBuf, "{\"type\":\"message\",\"bytes\":") ||
                !xllm__buf_append_cstr(&tBuf, number) ||
                !xllm__responses_copy_field(&tBuf, item, "phase")) goto fail;
        } else {
            if (!xllm__buf_append_cstr(&tBuf, "{\"type\":\"function_call\"") ||
                !xllm__responses_copy_field(&tBuf, item, "call_id")) goto fail;
        }
        if (!xllm__responses_copy_field(&tBuf, item, "id") ||
            !xllm__responses_copy_field(&tBuf, item, "encrypted_content") ||
            !xllm__buf_append_char(&tBuf, '}')) goto fail;
    }
    if (!xllm__buf_append_cstr(&tBuf, "]}")) goto fail;
    xllm__free(pResponse->sResponsesReplay);
    pResponse->sResponsesReplay = xllm__buf_detach(&tBuf);
    if (pResponse->sResponsesReplay) return true;
fail:
    xllm__buf_reset(&tBuf);
    xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "cannot retain Responses continuation");
    return false;
}

/* Return 0 to use normal history for unrelated/stale metadata, 1 on replay
 * and -1 on serialization failure. Never emit a half-matched item sequence. */
static int xllm__responses_replay(xllm_buf *pBuf, const xllm_message *pMessage, const char *sScope)
{
    const char *text = pMessage->sContent ? pMessage->sContent : "";
    size_t left = strlen(text), i, calls = 0, start = pBuf->iLen;
    int result = 0;
    xvalue *root = xrtJsonParse(xrtStrView(pMessage->sNative));
    xvalue *items = xllm__json_get(root, "items");
    if (!root) return -1;
    if (!xllm__responses_is(xllm__json_text(root, "xllm_responses_v1"), sScope) ||
        !items || xrtValueType(items) != XVALUE_ARRAY || !xrtValueCount(items)) goto done;
    for (i = 0; i < xrtValueCount(items); ++i) {
        xvalue *item = xrtValueArrayGet(items, i);
        xstrview type = xllm__json_text(item, "type");
        if (i && !xllm__buf_append_char(pBuf, ',')) goto fail;
        if (xllm__responses_is(type, "reasoning")) {
            if (xllm__json_get(item, "role")) goto done;
            if (!xllm__responses_write_value(pBuf, item)) goto fail;
            continue;
        }
        if (xllm__responses_is(type, "function_call")) {
            const xllm_tool_call *call;
            if (calls >= pMessage->iToolCallCount) goto done;
            call = &pMessage->pToolCalls[calls++];
            if (!call->sId || !xllm__responses_is(xllm__json_text(item, "call_id"), call->sId)) goto done;
            if (!xllm__buf_append_cstr(pBuf, "{\"type\":\"function_call\",\"call_id\":") ||
                !xllm__json_string(pBuf, call->sId) || !xllm__buf_append_cstr(pBuf, ",\"name\":") ||
                !xllm__json_string(pBuf, call->sName) || !xllm__buf_append_cstr(pBuf, ",\"arguments\":") ||
                !xllm__json_string(pBuf, call->sArgumentsJson ? call->sArgumentsJson : "{}")) goto fail;
        } else if (xllm__responses_is(type, "message")) {
            int64 bytes;
            xvalue *part;
            bool ok;
            if (!xrtValueGetInt(xllm__json_get(item, "bytes"), &bytes) || bytes < 0 ||
                (uint64)bytes > left ||
                ((uint64)bytes < left && ((unsigned char)text[bytes] & 0xc0) == 0x80)) goto done;
            part = xrtValueString((xstrview){text, (size_t)bytes});
            ok = part && xllm__buf_append_cstr(pBuf, "{\"type\":\"message\",\"role\":\"assistant\","
                       "\"content\":[{\"type\":\"output_text\",\"text\":") &&
                 xllm__responses_write_value(pBuf, part) && xllm__buf_append_cstr(pBuf, "}]") &&
                 xllm__responses_copy_field(pBuf, item, "phase");
            xrtValueRelease(part);
            if (!ok) goto fail;
            text += bytes;
            left -= (size_t)bytes;
        } else goto done;
        if (!xllm__responses_copy_field(pBuf, item, "id") ||
            !xllm__responses_copy_field(pBuf, item, "encrypted_content") ||
            !xllm__buf_append_char(pBuf, '}')) goto fail;
    }
    if (!left && calls == pMessage->iToolCallCount) result = 1;
    goto done;
fail:
    result = -1;
done:
    if (result != 1) {
        pBuf->iLen = start;
        if (pBuf->pData) pBuf->pData[start] = 0;
    }
    xrtValueRelease(root);
    return result;
}

static bool xllm__responses_append_items(xllm_buf *pBuf, const xllm_request *pRequest,
                                         const xllm_client *pClient, const char *sModel,
                                         xllm_error *pError)
{
    size_t i;
    char scope[65] = {0};
    bool bFirst = true;
    for (i = 0; i < pRequest->iMessageCount; ++i)
    {
        const xllm_message *pMessage = &pRequest->pMessages[i];
        size_t j;
        if (pMessage->eRole == XLLM_ROLE_SYSTEM)
        {
            continue;
        }
        if (!bFirst && !xllm__buf_append_char(pBuf, ','))
        {
            return false;
        }
        bFirst = false;
        if (pMessage->eRole == XLLM_ROLE_ASSISTANT && !pMessage->iPartCount &&
            pMessage->sNative && !strncmp(pMessage->sNative, XLLM_RESPONSES_REPLAY_PREFIX,
                                           sizeof(XLLM_RESPONSES_REPLAY_PREFIX) - 1u)) {
            int result;
            if (!scope[0] && !xllm__responses_scope(pClient, sModel, scope)) return false;
            result = xllm__responses_replay(pBuf, pMessage, scope);
            if (result < 0) return false;
            if (result > 0) continue;
        }
        if (pMessage->eRole == XLLM_ROLE_TOOL)
        {
            if (!xllm__buf_append_cstr(pBuf, "{\"type\":\"function_call_output\",\"call_id\":") ||
                !xllm__json_string(pBuf, pMessage->sToolCallId ? pMessage->sToolCallId : "") ||
                !xllm__buf_append_cstr(pBuf, ",\"output\":"))
            {
                return false;
            }
            if (pMessage->iPartCount == 1u && pMessage->pParts[0].eKind == XLLM_PART_TEXT)
            {
                if (!xllm__json_string(pBuf, pMessage->pParts[0].sText ? pMessage->pParts[0].sText
                                                                       : "") ||
                    !xllm__buf_append_char(pBuf, '}'))
                {
                    return false;
                }
            }
            else if (pMessage->iPartCount > 0u)
            {
                if (!xllm__buf_append_char(pBuf, '['))
                    return false;
                for (j = 0u; j < pMessage->iPartCount; ++j)
                {
                    if (j && !xllm__buf_append_char(pBuf, ','))
                        return false;
                    if (!xllm__responses_append_content_part(pBuf, &pMessage->pParts[j], false,
                                                             pError))
                        return false;
                }
                if (!xllm__buf_append_cstr(pBuf, "]}"))
                    return false;
            }
            else if (!xllm__json_string(pBuf, pMessage->sContent ? pMessage->sContent : "") ||
                     !xllm__buf_append_char(pBuf, '}'))
            {
                return false;
            }
            continue;
        }
        if (pMessage->eRole == XLLM_ROLE_ASSISTANT && pMessage->iToolCallCount > 0u &&
            (!pMessage->sContent || !pMessage->sContent[0]) && pMessage->iPartCount == 0u)
        {
            for (j = 0u; j < pMessage->iToolCallCount; ++j)
            {
                const xllm_tool_call *pCall = &pMessage->pToolCalls[j];
                if (j && !xllm__buf_append_char(pBuf, ','))
                {
                    return false;
                }
                if (!xllm__buf_append_cstr(pBuf, "{\"type\":\"function_call\",\"call_id\":") ||
                    !xllm__json_string(pBuf, pCall->sId ? pCall->sId : "") ||
                    !xllm__buf_append_cstr(pBuf, ",\"name\":") ||
                    !xllm__json_string(pBuf, pCall->sName ? pCall->sName : "") ||
                    !xllm__buf_append_cstr(pBuf, ",\"arguments\":") ||
                    !xllm__json_string(pBuf,
                                       pCall->sArgumentsJson ? pCall->sArgumentsJson : "{}") ||
                    !xllm__buf_append_char(pBuf, '}'))
                {
                    return false;
                }
            }
            continue;
        }
        size_t iUsable = 0u;
        bool bArray = false;
        for (j = 0u; j < pMessage->iPartCount; ++j)
        {
            if (pMessage->pParts[j].eKind == XLLM_PART_REASONING ||
                xllm__part_is_thinking_signature(&pMessage->pParts[j]))
            {
                continue;
            }
            ++iUsable;
            if (pMessage->pParts[j].eKind != XLLM_PART_TEXT)
            {
                bArray = true;
            }
        }
        /* An explicit assistant message type selects ResponseOutputMessage in
         * strict Responses servers, whose content must be an output-part array.
         * String history uses EasyInputMessage instead: omit the discriminator
         * rather than mixing the two schemas. Keep structured items typed. */
        bool bAssistantText = pMessage->eRole == XLLM_ROLE_ASSISTANT &&
                              (pMessage->iPartCount == 0u || (iUsable <= 1u && !bArray));
        if (!xllm__buf_append_cstr(pBuf, bAssistantText ? "{\"role\":"
                                                        : "{\"type\":\"message\",\"role\":") ||
            !xllm__json_string(pBuf,
                               pMessage->eRole == XLLM_ROLE_ASSISTANT ? "assistant" : "user") ||
            !xllm__buf_append_cstr(pBuf, ",\"content\":"))
        {
            return false;
        }
        if (pMessage->iPartCount > 0u)
        {
            if (iUsable <= 1u && !bArray)
            {
                const char *sText = NULL;
                for (j = 0u; j < pMessage->iPartCount; ++j)
                {
                    if (pMessage->pParts[j].eKind == XLLM_PART_REASONING ||
                        xllm__part_is_thinking_signature(&pMessage->pParts[j]))
                    {
                        continue;
                    }
                    sText = pMessage->pParts[j].sText;
                }
                if (!xllm__json_string(pBuf, sText ? sText : ""))
                {
                    return false;
                }
            }
            else
            {
                if (!xllm__buf_append_char(pBuf, '['))
                {
                    return false;
                }
                {
                    bool bPartFirst = true;
                    for (j = 0u; j < pMessage->iPartCount; ++j)
                    {
                        if (pMessage->pParts[j].eKind == XLLM_PART_REASONING ||
                            xllm__part_is_thinking_signature(&pMessage->pParts[j]))
                        {
                            continue;
                        }
                        if (!bPartFirst && !xllm__buf_append_char(pBuf, ','))
                        {
                            return false;
                        }
                        if (!xllm__responses_append_content_part(
                                pBuf, &pMessage->pParts[j], pMessage->eRole == XLLM_ROLE_ASSISTANT,
                                pError))
                        {
                            return false;
                        }
                        bPartFirst = false;
                    }
                }
                if (!xllm__buf_append_char(pBuf, ']'))
                {
                    return false;
                }
            }
        }
        else if (!xllm__json_string(pBuf, pMessage->sContent ? pMessage->sContent : ""))
        {
            return false;
        }
        if (!xllm__buf_append_char(pBuf, '}'))
        {
            return false;
        }
        if (pMessage->eRole == XLLM_ROLE_ASSISTANT && pMessage->iToolCallCount > 0u)
        {
            for (j = 0u; j < pMessage->iToolCallCount; ++j)
            {
                const xllm_tool_call *pCall = &pMessage->pToolCalls[j];
                if (!xllm__buf_append_char(pBuf, ',') ||
                    !xllm__buf_append_cstr(pBuf, "{\"type\":\"function_call\",\"call_id\":") ||
                    !xllm__json_string(pBuf, pCall->sId ? pCall->sId : "") ||
                    !xllm__buf_append_cstr(pBuf, ",\"name\":") ||
                    !xllm__json_string(pBuf, pCall->sName ? pCall->sName : "") ||
                    !xllm__buf_append_cstr(pBuf, ",\"arguments\":") ||
                    !xllm__json_string(pBuf,
                                       pCall->sArgumentsJson ? pCall->sArgumentsJson : "{}") ||
                    !xllm__buf_append_char(pBuf, '}'))
                {
                    return false;
                }
            }
        }
    }
    return true;
}

static char *xllm__responses_build_request(xllm_client *pClient, const xllm_request *pRequest,
                                           xllm_error *pError)
{
    xllm_buf tBody = {0};
    xllm_buf tSystem = {0};
    const char *sModel;
    const char *sEffort;
    uint32_t uMaxTokens;
    size_t i;
    char sValue[64];
    char *sResult = NULL;
    sModel = (pRequest->sModel && pRequest->sModel[0]) ? pRequest->sModel : pClient->sModel;
    if (!sModel || !sModel[0])
    {
        xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT, "no model is configured");
        return NULL;
    }
    if (pRequest->iMessageCount == 0u)
    {
        xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT, "request has no messages");
        return NULL;
    }
    for (i = 0u; i < pRequest->iMessageCount; ++i)
    {
        const xllm_message *pMessage = &pRequest->pMessages[i];
        if (pMessage->eRole != XLLM_ROLE_SYSTEM)
        {
            continue;
        }
        if (tSystem.iLen && !xllm__buf_append_cstr(&tSystem, "\n\n"))
            goto oom;
        if (pMessage->sContent && !xllm__buf_append_cstr(&tSystem, pMessage->sContent))
            goto oom;
    }
    if (!xllm__buf_append_cstr(&tBody, "{\"model\":") || !xllm__json_string(&tBody, sModel))
        goto oom;
    if (tSystem.iLen && (!xllm__buf_append_cstr(&tBody, ",\"instructions\":") ||
                         !xllm__json_string(&tBody, tSystem.pData ? tSystem.pData : "")))
        goto oom;
    /* Wire alignment (pi behavior): never persist this exchange server-side;
     * a caller-provided extraBody "store" key wins (see completions). */
    if (!pRequest->sExtraBodyJson || strstr(pRequest->sExtraBodyJson, "\"store\"") == NULL)
    {
        if (!xllm__buf_append_cstr(&tBody, ",\"store\":false"))
            goto oom;
    }
    uMaxTokens =
        pRequest->uMaxOutputTokens ? pRequest->uMaxOutputTokens : pClient->uMaxOutputTokens;
    if (uMaxTokens)
    {
        (void)snprintf(sValue, sizeof(sValue), "%u", (unsigned)uMaxTokens);
        if (!xllm__buf_append_cstr(&tBody, ",\"max_output_tokens\":") ||
            !xllm__buf_append_cstr(&tBody, sValue))
            goto oom;
    }
    if (pRequest->bHasTemperature)
    {
        (void)snprintf(sValue, sizeof(sValue), "%.17g", pRequest->fTemperature);
        if (!xllm__buf_append_cstr(&tBody, ",\"temperature\":") ||
            !xllm__buf_append_cstr(&tBody, sValue))
            goto oom;
    }
    if (pRequest->bHasTopP)
    {
        (void)snprintf(sValue, sizeof(sValue), "%.17g", pRequest->fTopP);
        if (!xllm__buf_append_cstr(&tBody, ",\"top_p\":") || !xllm__buf_append_cstr(&tBody, sValue))
            goto oom;
    }
    sEffort = (pRequest->sReasoningEffort && pRequest->sReasoningEffort[0])
                  ? pRequest->sReasoningEffort
                  : pClient->sReasoningEffort;
    if (sEffort && sEffort[0] && strcmp(sEffort, "off") != 0)
    {
        if (!xllm__buf_append_cstr(&tBody, ",\"reasoning\":{\"effort\":") ||
            !xllm__json_string(&tBody, sEffort) || !xllm__buf_append_char(&tBody, '}'))
            goto oom;
    }
    if (pRequest->eJsonMode == XLLM_JSON_OBJECT)
    {
        if (!xllm__buf_append_cstr(&tBody, ",\"text\":{\"format\":{\"type\":\"json_object\"}}"))
            goto oom;
    }
    if (pRequest->iToolCount > 0u)
    {
        if (!xllm__buf_append_cstr(&tBody, ",\"tools\":["))
            goto oom;
        for (i = 0u; i < pRequest->iToolCount; ++i)
        {
            const xllm_tool *pTool = &pRequest->pTools[i];
            const char *sSchema = pTool->sParametersJson
                                      ? pTool->sParametersJson
                                      : "{\"type\":\"object\",\"properties\":{}}";
            if (!pTool->sName || !pTool->sName[0] ||
                !xrtJsonValid((xstrview){sSchema, strlen(sSchema)}))
            {
                xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                                "tool has an invalid name or JSON parameter schema");
                goto fail;
            }
            if (i && !xllm__buf_append_char(&tBody, ','))
                goto oom;
            if (!xllm__buf_append_cstr(&tBody, "{\"type\":\"function\",\"name\":") ||
                !xllm__json_string(&tBody, pTool->sName) ||
                !xllm__buf_append_cstr(&tBody, ",\"description\":") ||
                !xllm__json_string(&tBody, pTool->sDescription ? pTool->sDescription : "") ||
                !xllm__buf_append_cstr(&tBody, ",\"parameters\":") ||
                !xllm__buf_append_cstr(&tBody, sSchema))
                goto oom;
            /* Preserve the caller's mode instead of requesting implicit strict normalization. */
            if (!xllm__buf_append_cstr(&tBody,
                                       pTool->bStrict ? ",\"strict\":true" : ",\"strict\":false"))
                goto oom;
            if (!xllm__buf_append_char(&tBody, '}'))
                goto oom;
        }
        if (!xllm__buf_append_char(&tBody, ']') ||
            !xllm__buf_append_cstr(&tBody, ",\"tool_choice\":"))
            goto oom;
        switch (pRequest->eToolChoice)
        {
        case XLLM_TOOL_CHOICE_AUTO:
            if (!xllm__json_string(&tBody, "auto"))
                goto oom;
            break;
        case XLLM_TOOL_CHOICE_NONE:
            if (!xllm__json_string(&tBody, "none"))
                goto oom;
            break;
        case XLLM_TOOL_CHOICE_REQUIRED:
            if (!xllm__json_string(&tBody, "required"))
                goto oom;
            break;
        case XLLM_TOOL_CHOICE_NAMED:
            if (!pRequest->sNamedTool || !pRequest->sNamedTool[0])
            {
                xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                                "named tool choice is missing a tool name");
                goto fail;
            }
            if (!xllm__buf_append_cstr(&tBody, "{\"type\":\"function\",\"name\":") ||
                !xllm__json_string(&tBody, pRequest->sNamedTool) ||
                !xllm__buf_append_char(&tBody, '}'))
                goto oom;
            break;
        default:
            xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT, "invalid tool choice");
            goto fail;
        }
    }
    /* Older stateless endpoints require an explicit request for the opaque item. */
    if (sEffort && sEffort[0] && strcmp(sEffort, "off") &&
        (!pRequest->sExtraBodyJson || !strstr(pRequest->sExtraBodyJson, "\"include\"")) &&
        !xllm__buf_append_cstr(&tBody, ",\"include\":[\"reasoning.encrypted_content\"]"))
        goto oom;
    if (!xllm__buf_append_cstr(&tBody, ",\"input\":") || !xllm__buf_append_char(&tBody, '[') ||
        !xllm__responses_append_items(&tBody, pRequest, pClient, sModel, pError) ||
        !xllm__buf_append_char(&tBody, ']'))
    {
        if (pError && pError->eCode == XLLM_ERROR_NONE)
        {
            xllm__error_set(pError, XLLM_ERROR_OUT_OF_MEMORY, "failed to build request JSON");
        }
        goto fail;
    }
    if (pRequest->sExtraBodyJson && pRequest->sExtraBodyJson[0])
    {
        const char *s = pRequest->sExtraBodyJson;
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        {
            ++s;
        }
        if (*s == '{')
        {
            size_t iEnd = strlen(s);
            /* strip trailing whitespace, then exactly one closing brace:
             * nested objects legitimately end with multiple braces. */
            while (iEnd && (s[iEnd - 1u] == ' ' || s[iEnd - 1u] == '\t' || s[iEnd - 1u] == '\r' ||
                            s[iEnd - 1u] == '\n'))
            {
                --iEnd;
            }
            if (iEnd && s[iEnd - 1u] == '}')
            {
                --iEnd;
            }
            if (iEnd > 1u && !xllm__buf_append_cstr(&tBody, ","))
                goto oom;
            if (iEnd > 1u && !xllm__buf_append(&tBody, s + 1u, iEnd - 1u))
                goto oom;
        }
    }
    if (pRequest->bStream)
    {
        if (!xllm__buf_append_cstr(&tBody, ",\"stream\":true}"))
            goto oom;
    }
    else if (!xllm__buf_append_char(&tBody, '}'))
    {
        goto oom;
    }
    sResult = xllm__buf_detach(&tBody);
    if (!sResult)
        goto oom;
    xllm__buf_reset(&tSystem);
    return sResult;
oom:
    xllm__error_set(pError, XLLM_ERROR_OUT_OF_MEMORY, "failed to build request JSON");
fail:
    xllm__buf_reset(&tBody);
    xllm__buf_reset(&tSystem);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Streaming / body decode                                             */
/* ------------------------------------------------------------------ */

static void xllm__responses_fill_usage(xllm_usage *pUsage, xvalue *pUsageObject)
{
    if (!pUsageObject || xrtValueType(pUsageObject) != XVALUE_OBJECT)
    {
        return;
    }
    pUsage->uInputTokens = xllm__json_u64(pUsageObject, "input_tokens");
    pUsage->uOutputTokens = xllm__json_u64(pUsageObject, "output_tokens");
    pUsage->uTotalTokens = xllm__json_u64(pUsageObject, "total_tokens");
    {
        xvalue *pDetails = xllm__json_get(pUsageObject, "input_tokens_details");
        pUsage->uCachedInputTokens = xllm__json_u64(pDetails, "cached_tokens");
    }
    {
        xvalue *pDetails = xllm__json_get(pUsageObject, "output_tokens_details");
        pUsage->uReasoningTokens = xllm__json_u64(pDetails, "reasoning_tokens");
    }
}

static bool xllm__responses_decode_sse(xllm_call *pCall, const xllm_sse_fields *pFields)
{
    xvalue *pRoot;
    xstrview tType;
    bool bOk = true;
    if (!pCall || !pFields)
    {
        return false;
    }
    if (!pFields->tData.Data || !pFields->tData.Size)
    {
        return true;
    }
    if (!xrtJsonValid(pFields->tData))
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_PARSE, "invalid JSON in provider event stream");
        return false;
    }
    pRoot = xrtJsonParse(pFields->tData);
    if (!pRoot)
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_PARSE, "invalid JSON in provider event stream");
        return false;
    }
    pCall->bSawEvent = true;
    tType = xllm__json_text(pRoot, "type");
#define XLLM_IS(name)                                                                              \
    (tType.Size == sizeof(name) - 1u && memcmp(tType.Data, name, sizeof(name) - 1u) == 0)
    if (XLLM_IS("response.output_text.delta"))
    {
        if (!xllm__assemble_text(pCall, XLLM_BLOCK_TEXT, xllm__json_text(pRoot, "delta"), NULL))
        {
            bOk = false;
        }
    }
    else if (XLLM_IS("response.reasoning_summary_text.delta") ||
             XLLM_IS("response.reasoning_text.delta"))
    {
        if (!xllm__assemble_text(pCall, XLLM_BLOCK_REASONING, xllm__json_text(pRoot, "delta"),
                                 NULL))
        {
            bOk = false;
        }
    }
    else if (XLLM_IS("response.output_item.added"))
    {
        xvalue *pItem = xllm__json_get(pRoot, "item");
        xstrview tItemType = xllm__json_text(pItem, "type");
        xstrview tItemId = xllm__json_text(pItem, "id");
        if (tItemType.Size == 13u && memcmp(tItemType.Data, "function_call", 13u) == 0)
        {
            xstrview tCallId = xllm__json_text(pItem, "call_id");
            xstrview tName = xllm__json_text(pItem, "name");
            char sId[80];
            size_t iTool;
            if (!tCallId.Data && tItemId.Data && tItemId.Size < sizeof(sId))
            {
                memcpy(sId, tItemId.Data, tItemId.Size);
                sId[tItemId.Size] = 0;
                tCallId.Data = sId;
                tCallId.Size = tItemId.Size;
            }
            iTool = xllm__assemble_add_item_tool(
                pCall, tItemId.Data ? (const char *)tItemId.Data : "", tCallId, tName);
            if (iTool == (size_t)-1 || !xllm__assemble_block_mark_tool(pCall, iTool))
            {
                bOk = false;
            }
        }
    }
    else if (XLLM_IS("response.function_call_arguments.delta"))
    {
        char sId[80];
        size_t iTool;
        xstrview tItemId = xllm__json_text(pRoot, "item_id");
        if (tItemId.Data && tItemId.Size < sizeof(sId))
        {
            memcpy(sId, tItemId.Data, tItemId.Size);
            sId[tItemId.Size] = 0;
            iTool = xllm__assemble_find_item_tool(pCall, sId);
            if (iTool != (size_t)-1 &&
                !xllm__assemble_tool(pCall, iTool, (xstrview){0}, (xstrview){0},
                                     xllm__json_text(pRoot, "delta")))
            {
                bOk = false;
            }
        }
    }
    if (bOk && (XLLM_IS("response.output_item.done") || XLLM_IS("response.output_item.added")))
    {
        xvalue *item = xllm__json_get(pRoot, "item");
        int64 position;
        xvalue *field = xllm__json_get(pRoot, "output_index");
        bool indexed = field && xrtValueGetInt(field, &position) && position >= 0;
        uint64 index = indexed ? (uint64)position : 0;
        /* Some compatible streams omit completed.output. Use the final item
         * at each index, even when parallel calls finish out of order. */
        if (item && (indexed || XLLM_IS("response.output_item.done"))) {
            if (!pCall->pResponsesItems) pCall->pResponsesItems = xrtValueArray();
            if (!pCall->pResponsesItems) bOk = false;
            if (!indexed && bOk) index = xrtValueCount(pCall->pResponsesItems);
            if (index < 4096u) {
                while (bOk && xrtValueCount(pCall->pResponsesItems) < index)
                    bOk = xrtValueArrayAppendNew(pCall->pResponsesItems, xrtValueNull());
                if (bOk) bOk = index == xrtValueCount(pCall->pResponsesItems)
                    ? xrtValueArrayAppend(pCall->pResponsesItems, item)
                    : xrtValueArraySet(pCall->pResponsesItems, (size_t)index, item);
            }
            if (!bOk) {
                xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "cannot retain output item");
            }
        }
    }
    else if (XLLM_IS("response.completed"))
    {
        xvalue *pResponse = xllm__json_get(pRoot, "response");
        xvalue *pOutput = xllm__json_get(pResponse, "output");
        xllm_usage tUsage;
        if (!pOutput || !xrtValueCount(pOutput)) pOutput = pCall->pResponsesItems;
        bOk = xllm__responses_capture(pCall, pOutput);
        xrtValueRelease(pCall->pResponsesItems);
        pCall->pResponsesItems = NULL;
        memset(&tUsage, 0, sizeof(tUsage));
        xllm__responses_fill_usage(&tUsage, xllm__json_get(pResponse, "usage"));
        if (tUsage.uTotalTokens || tUsage.uInputTokens || tUsage.uOutputTokens)
        {
            if (!xllm__assemble_usage(pCall, &tUsage))
            {
                bOk = false;
            }
        }
        pCall->bDone = true;
    }
    else if (XLLM_IS("response.incomplete"))
    {
        xvalue *pResponse = xllm__json_get(pRoot, "response");
        xllm_usage tUsage;
        memset(&tUsage, 0, sizeof(tUsage));
        xllm__responses_fill_usage(&tUsage, xllm__json_get(pResponse, "usage"));
        if (tUsage.uTotalTokens || tUsage.uInputTokens || tUsage.uOutputTokens)
        {
            if (!xllm__assemble_usage(pCall, &tUsage))
            {
                bOk = false;
            }
        }
        xvalue *pDetails = xllm__json_get(pResponse, "incomplete_details");
        xstrview tReason = xllm__json_text(pDetails, "reason");
        if (!xllm__assemble_finish(pCall,
                                   tReason.Size ? tReason : (xstrview){"max_output_tokens", 17u}))
        {
            bOk = false;
        }
        pCall->bDone = true;
    }
    else if (XLLM_IS("response.failed"))
    {
        xvalue *pResponse = xllm__json_get(pRoot, "response");
        xvalue *pError = xllm__json_get(pResponse, "error");
        xstrview tMessage = xllm__json_text(pError, "message");
        xstrview tCode = xllm__json_text(pError, "code");
        if (tMessage.Data)
            xllm__copy_view(pCall->tError.sProviderMessage, sizeof(pCall->tError.sProviderMessage),
                            tMessage);
        if (tCode.Data)
            xllm__copy_view(pCall->tError.sProviderCode, sizeof(pCall->tError.sProviderCode),
                            tCode);
        xllm__error_set(&pCall->tError, XLLM_ERROR_UPSTREAM, "provider reported a failed response");
        bOk = false;
    }
    else if (XLLM_IS("error"))
    {
        xstrview tMessage = xllm__json_text(pRoot, "message");
        xstrview tCode = xllm__json_text(pRoot, "code");
        if (tMessage.Data)
            xllm__copy_view(pCall->tError.sProviderMessage, sizeof(pCall->tError.sProviderMessage),
                            tMessage);
        if (tCode.Data)
            xllm__copy_view(pCall->tError.sProviderCode, sizeof(pCall->tError.sProviderCode),
                            tCode);
        xllm__error_set(&pCall->tError, XLLM_ERROR_UPSTREAM, "provider returned a stream error");
        bOk = false;
    }
#undef XLLM_IS
    xrtValueRelease(pRoot);
    return bOk;
}

static bool xllm__responses_decode_json(xllm_call *pCall, xstrview tBody)
{
    xvalue *pRoot;
    xvalue *pOutput;
    xllm_response *pResponse;
    xllm_usage tUsage;
    bool bOk = true;
    if (!pCall || !tBody.Data || !tBody.Size)
    {
        return false;
    }
    if (!xrtJsonValid(tBody))
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_PARSE, "invalid JSON provider response");
        return false;
    }
    pRoot = xrtJsonParse(tBody);
    if (!pRoot)
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_PARSE, "invalid JSON provider response");
        return false;
    }
    if (xllm__json_get(pRoot, "error"))
    {
        xvalue *pError = xllm__json_get(pRoot, "error");
        xstrview tMessage = xllm__json_text(pError, "message");
        if (tMessage.Data)
            xllm__copy_view(pCall->tError.sProviderMessage, sizeof(pCall->tError.sProviderMessage),
                            tMessage);
        xllm__error_set(&pCall->tError, XLLM_ERROR_UPSTREAM, "provider returned an error");
        xrtValueRelease(pRoot);
        return false;
    }
    pResponse = xllm__assemble_ensure(pCall);
    if (!pResponse)
    {
        xrtValueRelease(pRoot);
        return false;
    }
    if (!xllm__assemble_metadata(pCall, xllm__json_text(pRoot, "id"),
                                 xllm__json_text(pRoot, "model")))
    {
        xrtValueRelease(pRoot);
        return false;
    }
    pOutput = xllm__json_get(pRoot, "output");
    if (bOk) bOk = xllm__responses_capture(pCall, pOutput);
    if (pOutput && xrtValueType(pOutput) == XVALUE_ARRAY)
    {
        size_t uCount = xrtValueCount(pOutput);
        size_t i;
        for (i = 0u; i < uCount && bOk; ++i)
        {
            xvalue *pItem = xrtValueArrayGet(pOutput, i);
            xstrview tType = xllm__json_text(pItem, "type");
            if (tType.Size == 7u && memcmp(tType.Data, "message", 7u) == 0)
            {
                xvalue *pContent = xllm__json_get(pItem, "content");
                if (pContent && xrtValueType(pContent) == XVALUE_ARRAY)
                {
                    size_t uBlocks = xrtValueCount(pContent);
                    size_t j;
                    for (j = 0u; j < uBlocks && bOk; ++j)
                    {
                        xvalue *pBlock = xrtValueArrayGet(pContent, j);
                        xstrview tBlockType = xllm__json_text(pBlock, "type");
                        if (tBlockType.Size == 11u &&
                            memcmp(tBlockType.Data, "output_text", 11u) == 0)
                        {
                            if (!xllm__assemble_text(pCall, XLLM_BLOCK_TEXT,
                                                     xllm__json_text(pBlock, "text"), NULL))
                            {
                                bOk = false;
                            }
                        }
                    }
                }
            }
            else if (tType.Size == 13u && memcmp(tType.Data, "function_call", 13u) == 0)
            {
                if (!xllm__assemble_tool(
                        pCall, pResponse->iToolCallCount, xllm__json_text(pItem, "call_id"),
                        xllm__json_text(pItem, "name"), xllm__json_text(pItem, "arguments")))
                {
                    bOk = false;
                }
                else if (!xllm__assemble_block_mark_tool(pCall, pResponse->iToolCallCount - 1u))
                {
                    bOk = false;
                }
            }
            else if (tType.Size == 9u && memcmp(tType.Data, "reasoning", 9u) == 0)
            {
                xvalue *pSummary = xllm__json_get(pItem, "summary");
                if (pSummary && xrtValueType(pSummary) == XVALUE_ARRAY)
                {
                    size_t uBlocks = xrtValueCount(pSummary);
                    size_t j;
                    for (j = 0u; j < uBlocks && bOk; ++j)
                    {
                        xvalue *pBlock = xrtValueArrayGet(pSummary, j);
                        if (!xllm__assemble_text(pCall, XLLM_BLOCK_REASONING,
                                                 xllm__json_text(pBlock, "text"), NULL))
                        {
                            bOk = false;
                        }
                    }
                }
            }
        }
    }
    if (bOk)
    {
        xstrview tStatus = xllm__json_text(pRoot, "status");
        /* Match response.incomplete in the streaming decoder. Preserve
         * the reason before the generic status hides length or filtering. */
        if (tStatus.Size == 10u && memcmp(tStatus.Data, "incomplete", 10u) == 0)
        {
            xvalue *pDetails = xllm__json_get(pRoot, "incomplete_details");
            xstrview tReason = xllm__json_text(pDetails, "reason");
            tStatus = tReason.Size ? tReason : (xstrview){"max_output_tokens", 17u};
        }
        if (tStatus.Data && !xllm__assemble_finish(pCall, tStatus))
        {
            bOk = false;
        }
        memset(&tUsage, 0, sizeof(tUsage));
        xllm__responses_fill_usage(&tUsage, xllm__json_get(pRoot, "usage"));
        if (!xllm__assemble_usage(pCall, &tUsage))
        {
            bOk = false;
        }
    }
    if (bOk)
    {
        pCall->bSawEvent = true;
    }
    xrtValueRelease(pRoot);
    return bOk;
}

static void xllm__responses_fill_error(xllm_call *pCall, xstrview tBody)
{
    xvalue *pRoot;
    if (!pCall || !tBody.Data || !tBody.Size)
    {
        return;
    }
    if (!xrtJsonValid(tBody))
    {
        xllm__copy_view(pCall->tError.sProviderMessage, sizeof(pCall->tError.sProviderMessage),
                        tBody);
        return;
    }
    pRoot = xrtJsonParse(tBody);
    if (!pRoot)
    {
        xllm__copy_view(pCall->tError.sProviderMessage, sizeof(pCall->tError.sProviderMessage),
                        tBody);
        return;
    }
    {
        xvalue *pError = xllm__json_get(pRoot, "error");
        xstrview tMessage = xllm__json_text(pError, "message");
        xstrview tCode = xllm__json_text(pError, "code");
        xstrview tType = xllm__json_text(pError, "type");
        if (!tMessage.Data)
            tMessage = xllm__json_text(pRoot, "message");
        if (tMessage.Data)
            xllm__copy_view(pCall->tError.sProviderMessage, sizeof(pCall->tError.sProviderMessage),
                            tMessage);
        if (tCode.Data)
            xllm__copy_view(pCall->tError.sProviderCode, sizeof(pCall->tError.sProviderCode),
                            tCode);
        if (tType.Data)
            xllm__copy_view(pCall->tError.sProviderType, sizeof(pCall->tError.sProviderType),
                            tType);
        if (!pCall->tError.sMessage[0])
        {
            xllm__error_set(&pCall->tError, XLLM_ERROR_UPSTREAM, "provider returned an error");
        }
    }
    xrtValueRelease(pRoot);
}

static const xllm_dialect_ops XLLM_RESPONSES_DIALECT = {"responses",
                                                        "/responses",
                                                        xllm__responses_build_auth,
                                                        xllm__responses_build_request,
                                                        NULL,
                                                        xllm__responses_decode_sse,
                                                        xllm__responses_decode_json,
                                                        xllm__responses_fill_error,
                                                        NULL};

const xllm_dialect_ops *xllm__dialect_responses(void) { return &XLLM_RESPONSES_DIALECT; }
