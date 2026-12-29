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
static bool xllm__responses_copy_field(xllm_buf *pBuf, xvalue *pItem, const char *sKey)
{
    xvalue *pValue = xllm__json_get(pItem, sKey);
    return !pValue || xrtValueType(pValue) != XVALUE_STRING || (
        xllm__buf_append_char(pBuf, ',') && xllm__json_string(pBuf, sKey) &&
        xllm__buf_append_char(pBuf, ':') && xllm__write_value(pBuf, pValue));
}

/* Keep ciphertext out of text, tool output, events and other providers.
 * Only the opaque field is replayable, never arbitrary provider JSON. */
static bool xllm__responses_checkpoint(xllm_call *call, xvalue *items)
{
    xvalue *checkpoint = NULL;
    char scope[65];
    xllm_buf data = {0};
    xllm_response *response;
    for (size_t i=0;items && i<xrtValueCount(items);++i) {
        xvalue *item=xrtValueArrayGet(items,i);
        xstrview type=xllm__json_text(item,"type");
        if (xllm__view_is(type,"function_call")) goto invalid;
        if (!xllm__view_is(type,"compaction")) continue;
        if (checkpoint || !xllm__json_text(item,"encrypted_content").Size) goto invalid;
        xstrview status=xllm__json_text(item,"status");
        if (status.Size && !xllm__view_is(status,"completed")) goto invalid;
        checkpoint=item;
    }
    if (!checkpoint || !xllm__replay_scope(call->pClient,call->sSelectedModel,call->sReplayIdentity,scope)) goto invalid;
    response=xllm__assemble_ensure(call);
    if (!response || !xllm__buf_append_cstr(&data,XLLM_CHECKPOINT_PREFIX) ||
        !xllm__buf_append_cstr(&data,scope) ||
        !xllm__buf_append_cstr(&data,"\",\"encrypted_content\":") ||
        !xllm__write_value(&data,xllm__json_get(checkpoint,"encrypted_content")) ||
        !xllm__buf_append_char(&data,'}')) {
        xllm__buf_reset(&data);
        xllm__error_set(&call->tError,XLLM_ERROR_OUT_OF_MEMORY,"cannot retain checkpoint");
        return false;
    }
    xllm__free(response->sCheckpoint);
    response->sCheckpoint=xllm__buf_detach(&data);
    return response->sCheckpoint!=NULL;
invalid:
    xllm__error_set(&call->tError,XLLM_ERROR_PROTOCOL,"expected one complete Responses checkpoint");
    strcpy(call->tError.sProviderCode,"invalid_compaction");
    return false;
}

static bool xllm__responses_capture(xllm_call *pCall, xvalue *pOutput)
{
    xllm_buf tBuf = {0};
    char sScope[65];
    size_t i, n, count = 0;
    bool needed = false;
    xllm_response *pResponse;
    if (pCall->bCompactionTrigger) return xllm__responses_checkpoint(pCall,pOutput);
    if (!pOutput || xrtValueType(pOutput) != XVALUE_ARRAY) return true;
    n = xrtValueCount(pOutput);
    for (i = 0; i < n; ++i) {
        xvalue *item = xrtValueArrayGet(pOutput, i);
        if (xllm__view_is(xllm__json_text(item, "type"), "reasoning") ||
            xllm__json_text(item, "phase").Size || xllm__json_text(item, "encrypted_content").Size) {
            needed = true;
            break;
        }
    }
    if (!needed || !xllm__replay_scope(pCall->pClient, pCall->sSelectedModel, pCall->sReplayIdentity, sScope)) return true;
    pResponse = xllm__assemble_ensure(pCall);
    if (!pResponse || !xllm__buf_append_cstr(&tBuf, XLLM_RESPONSES_REPLAY_PREFIX) ||
        !xllm__buf_append_cstr(&tBuf, sScope) || !xllm__buf_append_cstr(&tBuf, "\",\"items\":[")) goto fail;
    for (i = 0; i < n; ++i) {
        xvalue *item = xrtValueArrayGet(pOutput, i);
        xstrview type = xllm__json_text(item, "type");
        bool reasoning = xllm__view_is(type, "reasoning");
        bool message = xllm__view_is(type, "message");
        if (!reasoning && !message && !xllm__view_is(type, "function_call")) continue;
        if (count++ && !xllm__buf_append_char(&tBuf, ',')) goto fail;
        if (reasoning) {
            if (!xllm__write_value(&tBuf, item)) goto fail;
            continue;
        }
        if (message) {
            xvalue *parts = xllm__json_get(item, "content");
            size_t j, bytes = 0;
            char number[32];
            for (j = 0; parts && j < xrtValueCount(parts); ++j) {
                xvalue *part = xrtValueArrayGet(parts, j);
                if (xllm__view_is(xllm__json_text(part, "type"), "output_text"))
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
    if (!xllm__view_is(xllm__json_text(root, "xllm_responses_v1"), sScope) ||
        !items || xrtValueType(items) != XVALUE_ARRAY || !xrtValueCount(items)) goto done;
    for (i = 0; i < xrtValueCount(items); ++i) {
        xvalue *item = xrtValueArrayGet(items, i);
        xstrview type = xllm__json_text(item, "type");
        if (i && !xllm__buf_append_char(pBuf, ',')) goto fail;
        if (xllm__view_is(type, "reasoning")) {
            if (xllm__json_get(item, "role")) goto done;
            if (!xllm__write_value(pBuf, item)) goto fail;
            continue;
        }
        if (xllm__view_is(type, "function_call")) {
            const xllm_tool_call *call;
            if (calls >= pMessage->iToolCallCount) goto done;
            call = &pMessage->pToolCalls[calls++];
            if (!call->sId || !xllm__view_is(xllm__json_text(item, "call_id"), call->sId)) goto done;
            if (!xllm__buf_append_cstr(pBuf, "{\"type\":\"function_call\",\"call_id\":") ||
                !xllm__json_string(pBuf, call->sId) || !xllm__buf_append_cstr(pBuf, ",\"name\":") ||
                !xllm__json_string(pBuf, call->sName) || !xllm__buf_append_cstr(pBuf, ",\"arguments\":") ||
                !xllm__json_string(pBuf, call->sArgumentsJson ? call->sArgumentsJson : "{}")) goto fail;
        } else if (xllm__view_is(type, "message")) {
            int64 bytes;
            xvalue *part;
            bool ok;
            if (!xrtValueGetInt(xllm__json_get(item, "bytes"), &bytes) || bytes < 0 ||
                (uint64)bytes > left ||
                ((uint64)bytes < left && ((unsigned char)text[bytes] & 0xc0) == 0x80)) goto done;
            part = xrtValueString((xstrview){text, (size_t)bytes});
            ok = part && xllm__buf_append_cstr(pBuf, "{\"type\":\"message\",\"role\":\"assistant\","
                       "\"content\":[{\"type\":\"output_text\",\"text\":") &&
                 xllm__write_value(pBuf, part) && xllm__buf_append_cstr(pBuf, "}]") &&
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
        if (pMessage->sNative && !strncmp(pMessage->sNative,XLLM_CHECKPOINT_PREFIX,sizeof(XLLM_CHECKPOINT_PREFIX)-1u)) {
            xvalue *checkpoint=NULL;
            if ((!scope[0] && !xllm__replay_scope(pClient,sModel,pRequest->sReplayIdentity,scope)) ||
                !xllm__replay_read(pMessage,XLLM_CHECKPOINT_PREFIX,scope,&checkpoint) ||
                !checkpoint || !xllm__json_text(checkpoint,"encrypted_content").Size) {
                xrtValueRelease(checkpoint);
                xllm__error_set(pError,XLLM_ERROR_INVALID_ARGUMENT,"invalid or foreign Responses checkpoint");
                return false;
            }
            bool ok=xllm__buf_append_cstr(pBuf,"{\"type\":\"compaction\",\"encrypted_content\":") &&
                xllm__write_value(pBuf,xllm__json_get(checkpoint,"encrypted_content")) &&
                xllm__buf_append_char(pBuf,'}');
            xrtValueRelease(checkpoint);
            if (!ok) return false;
            continue;
        }
        if (pMessage->eRole == XLLM_ROLE_ASSISTANT && !pMessage->iPartCount &&
            pMessage->sNative && !strncmp(pMessage->sNative, XLLM_RESPONSES_REPLAY_PREFIX,
                                           sizeof(XLLM_RESPONSES_REPLAY_PREFIX) - 1u)) {
            int result;
            if (!scope[0] && !xllm__replay_scope(pClient, sModel, pRequest->sReplayIdentity, scope)) return false;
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
    if (pRequest->bCompactionTrigger &&
        ((!bFirst && !xllm__buf_append_char(pBuf,',')) ||
         !xllm__buf_append_cstr(pBuf,"{\"type\":\"compaction_trigger\"}"))) return false;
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
        pRequest->bOmitOutputLimit ? 0u :
        (pRequest->uMaxOutputTokens ? pRequest->uMaxOutputTokens : pClient->uMaxOutputTokens);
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
    sEffort = xllm__effort(pClient, pRequest);
    if (sEffort)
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
            bool strict;
            if (!xllm__tool_mode(pTool, sSchema, true,
                                 pRequest->bRequireStrictTools, &strict, pError))
                goto fail;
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
                                       strict ? ",\"strict\":true" : ",\"strict\":false"))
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
    if (pRequest->iToolCount && !pRequest->bParallelToolCalls &&
        (!pRequest->sExtraBodyJson || !strstr(pRequest->sExtraBodyJson, "\"parallel_tool_calls\"")) &&
        !xllm__buf_append_cstr(&tBody, ",\"parallel_tool_calls\":false")) goto oom;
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
    pUsage->uInputTokens = xllm__usage_read(pUsage, XLLM_USAGE_INPUT, pUsageObject, "input_tokens");
    pUsage->uOutputTokens = xllm__usage_read(pUsage, XLLM_USAGE_OUTPUT, pUsageObject, "output_tokens");
    pUsage->uTotalTokens = xllm__usage_read(pUsage, XLLM_USAGE_TOTAL, pUsageObject, "total_tokens");
    {
        xvalue *pDetails = xllm__json_get(pUsageObject, "input_tokens_details");
        pUsage->uCachedInputTokens = xllm__usage_read(pUsage, XLLM_USAGE_CACHE_READ, pDetails, "cached_tokens");
    }
    {
        xvalue *pDetails = xllm__json_get(pUsageObject, "output_tokens_details");
        pUsage->uReasoningTokens = xllm__usage_read(pUsage, XLLM_USAGE_REASONING, pDetails, "reasoning_tokens");
    }
}

static bool xllm__responses_error(xllm_call *call, const char *why)
{
    xllm__error_set(&call->tError, XLLM_ERROR_PROTOCOL, why);
    xllm__copy_text(call->tError.sProviderCode, sizeof(call->tError.sProviderCode), "unfinished_provider_item");
    return false;
}

static bool xllm__responses_same_id(xvalue *a, xvalue *b)
{
    xstrview x = xllm__json_text(a, "id"), y = xllm__json_text(b, "id");
    if (!x.Size || !y.Size)
    {
        x = xllm__json_text(a, "call_id");
        y = xllm__json_text(b, "call_id");
    }
    return x.Size && x.Size == y.Size && !memcmp(x.Data, y.Data, x.Size);
}

/* completed.output may be only a subset of output_item.done. Its local
 * array offsets must not displace items already bound to wire indices. */
static bool xllm__responses_put(xllm_call *call, xvalue *item, size_t pos, bool indexed)
{
    xvalue *items, *old;
    size_t n, i;
    if (!item || xrtValueType(item) != XVALUE_OBJECT)
        return xllm__responses_error(call, "invalid provider output item");
    if (!call->pResponsesItems) call->pResponsesItems = xrtValueArray();
    items = call->pResponsesItems;
    if (!items) goto oom;
    n = xrtValueCount(items);
    for (i = 0; i < n; ++i)
    {
        if (!xllm__responses_same_id(xrtValueArrayGet(items, i), item)) continue;
        if (indexed && pos != i) return xllm__responses_error(call, "provider changed output index");
        pos = i;
        break;
    }
    if (call->bCompactionTrigger && !indexed && i == n && pos < n &&
        xllm__view_is(xllm__json_text(item,"type"),"compaction")) {
        old=xrtValueArrayGet(items,pos);
        /* Some services repeat an anonymous output_item.done at completion. */
        if (xllm__view_is(xllm__json_text(old,"type"),"compaction") &&
            !xllm__json_text(item,"id").Size && !xllm__json_text(old,"id").Size)
            i=pos;
    }
    if (!indexed && i == n && pos < n && xrtValueIs(xrtValueArrayGet(items, pos), XVALUE_OBJECT))
        pos = n;
    if (pos > n && !indexed) pos = n;
    if (pos >= 4096u) return xllm__responses_error(call, "provider output index exceeds limit");
    while (n < pos)
    {
        if (!xrtValueArrayAppendNew(items, xrtValueNull())) goto oom;
        ++n;
    }
    if (pos == n)
    {
        if (!xrtValueArrayAppend(items, item)) goto oom;
        return true;
    }
    old = xrtValueArrayGet(items, pos);
    if (!xrtValueIs(old, XVALUE_OBJECT))
    {
        if (!xrtValueArraySet(items, pos, item)) goto oom;
        return true;
    }
    if (call->bCompactionTrigger && xllm__view_is(xllm__json_text(item,"type"),"compaction") &&
        xllm__json_text(old,"encrypted_content").Size &&
        !xllm__json_same(xllm__json_get(old,"encrypted_content"),xllm__json_get(item,"encrypted_content")))
        return xllm__responses_error(call,"provider changed checkpoint content");
    if (xllm__json_text(old, "id").Size && xllm__json_text(item, "id").Size &&
        !xllm__responses_same_id(old, item))
        return xllm__responses_error(call, "conflicting provider output identifiers");
    old = xrtValueArrayEdit(items, pos);
    if (!old) goto oom;
    if (!xllm__json_get(item, "status") &&
        xllm__view_is(xllm__json_text(old, "status"), "in_progress") &&
        !xrtValueObjectRemove(old, xrtStrView("status"))) goto oom;
    for (i = 0; i < xrtValueCount(item); ++i)
    {
        xstrview key;
        xvalue *v = xrtValueObjectAt(item, i, &key);
        xvalue *before = xrtValueObjectGet(old, key);
        if (before && (xrtValueType(v) == XVALUE_NULL ||
            (xrtValueType(v) == XVALUE_ARRAY && !xrtValueCount(v) && xrtValueCount(before)))) continue;
        if (before && (xllm__view_is(key, "type") || xllm__view_is(key, "call_id") ||
                       xllm__view_is(key, "name")) && !xllm__json_same(before, v))
            return xllm__responses_error(call, "provider changed an output item identity");
        if (!xrtValueObjectSet(old, key, v)) goto oom;
    }
    return true;
oom:
    xllm__error_set(&call->tError, XLLM_ERROR_OUT_OF_MEMORY, "cannot retain provider output");
    return false;
}

static bool xllm__responses_tool(xllm_call *call, xvalue *item, bool added)
{
    xstrview id = xllm__json_text(item, "id"), cid = xllm__json_text(item, "call_id");
    xstrview name = xllm__json_text(item, "name");
    const xllm_tool_call *tool;
    size_t index;
    if (!id.Size) id = cid;
    if (!cid.Size) cid = id;
    if (!id.Size || !name.Size || id.Size >= sizeof(call->pItemMap[0].sId))
        return xllm__responses_error(call, "missing or invalid provider call identity");
    index = xllm__assemble_find_item_tool(call, id.Data);
    if (index == SIZE_MAX)
    {
        index = xllm__assemble_add_item_tool(call, id.Data, cid, name);
        if (index == SIZE_MAX || !xllm__assemble_block_mark_tool(call, index)) return false;
    }
    tool = &call->pResponse->pToolCalls[index];
    if (!xllm__view_is(cid, tool->sId) || !xllm__view_is(name, tool->sName))
        return xllm__responses_error(call, "conflicting provider tool identities");
    return added || xllm__confirm_arguments(call, index, xllm__json_text(item, "arguments"));
}

static bool xllm__responses_status(xllm_call *call, xvalue *item)
{
    xstrview status = xllm__json_text(item, "status");
    return !status.Size || xllm__view_is(status, "completed") ||
           xllm__responses_error(call, "provider output is not complete");
}

static bool xllm__responses_refusal(xllm_call *call, xstrview text)
{
    xllm_response *r = xllm__assemble_ensure(call);
    if (!r) return false;
    if (!r->sRefusal || !text.Size) return xllm__assemble_refusal(call, text);
    if (!xllm__view_is(text, r->sRefusal))
    {
        xllm__free(r->sRefusal);
        r->sRefusal = NULL;
        return xllm__assemble_refusal(call, text);
    }
    return true;
}

static bool xllm__responses_complete(xllm_call *call, xvalue *response)
{
    xvalue *output = xllm__json_get(response, "output");
    xllm_response *r = xllm__assemble_ensure(call);
    size_t i, j, sent = 0;
    xllm_buf text = {0};
    bool ok = false, prefix = true;
    if (!r || !xllm__responses_status(call, response) ||
        !xllm__assemble_metadata(call, xllm__json_text(response, "id"),
                                  xllm__json_text(response, "model"))) return false;
    if (call->bCompactionTrigger) {
        size_t count=0;
        for (i=0;output && i<xrtValueCount(output);++i)
            if (xllm__view_is(xllm__json_text(xrtValueArrayGet(output,i),"type"),"compaction") && ++count>1)
                return xllm__responses_checkpoint(call,output);
    }
    for (i = 0; output && i < xrtValueCount(output); ++i)
        if (!xllm__responses_put(call, xrtValueArrayGet(output, i), i, false)) return false;
    output = call->pResponsesItems;
    for (i = 0; output && i < xrtValueCount(output); ++i)
    {
        xvalue *item = xrtValueArrayGet(output, i);
        xstrview type = xllm__json_text(item, "type");
        if (xllm__view_is(type, "function_call"))
        {
            if (!xllm__responses_status(call, item) || !xllm__responses_tool(call, item, false)) goto done;
        }
        else if (xllm__view_is(type, "message"))
        {
            xvalue *parts = xllm__json_get(item, "content");
            for (j = 0; parts && j < xrtValueCount(parts); ++j)
            {
                xvalue *part = xrtValueArrayGet(parts, j);
                xstrview kind = xllm__json_text(part, "type");
                if (xllm__view_is(kind, "output_text"))
                {
                    xstrview partText = xllm__json_text(part, "text");
                    if (!xllm__buf_append(&text, partText.Data, partText.Size)) goto oom;
                }
                else if (xllm__view_is(kind, "refusal") &&
                         !xllm__responses_refusal(call, xllm__json_text(part, "refusal"))) goto done;
            }
        }
    }
    /* Emit only the missing suffix. A gateway can omit an earlier message's
     * deltas; in that case the ordered final view is authoritative for history. */
    if (text.iLen)
    {
        for (i = 0; i < r->iBlockCount; ++i)
        {
            const xllm_block *b = &r->pBlocks[i];
            size_t n;
            if (b->eKind != XLLM_BLOCK_TEXT || !b->sText) continue;
            n = strlen(b->sText);
            if (n > text.iLen - sent || memcmp(text.pData + sent, b->sText, n))
            {
                prefix = false;
                break;
            }
            sent += n;
        }
        if (!prefix)
        {
            xllm__free(r->sContent);
            r->sContent = xllm__buf_detach(&text);
        }
        else if (sent < text.iLen && !xllm__assemble_text(call, XLLM_BLOCK_TEXT,
                 (xstrview){text.pData + sent, text.iLen - sent}, NULL)) goto done;
    }
    ok = xllm__responses_capture(call, output);
    goto done;
oom:
    xllm__error_set(&call->tError, XLLM_ERROR_OUT_OF_MEMORY, "cannot assemble final message");
done:
    xllm__buf_reset(&text);
    return ok;
}

static bool xllm__responses_interruption_tag(xstrview tag)
{
    return !tag.Size || xllm__view_is(tag, "stream_error") ||
           xllm__view_is(tag, "stream_disconnected") || xllm__view_is(tag, "server_error") ||
           xllm__view_is(tag, "internal_server_error") || xllm__view_is(tag, "overloaded_error") ||
           xllm__view_is(tag, "service_unavailable");
}

static void xllm__responses_stream_error(xllm_call *call, xvalue *root, bool failed)
{
    /* Responses puts code/message at the top level of an error event. Some
     * bridges use an error object instead, including for permanent refusals. */
    xvalue *envelope = failed ? xllm__json_get(root, "response") : root;
    xvalue *nested = xllm__json_get(envelope, "error");
    xvalue *source = xllm__json_get(nested, "code") ? nested : envelope;
    xvalue *raw = xllm__json_get(source, "code");
    xstrview code = xllm__json_text(source, "code");
    xstrview type = xllm__json_text(nested, "type");
    xstrview message = xllm__json_text(nested, "message");
    xllm_error *error = &call->tError;
    int64 number;
    if (!message.Data) message = xllm__json_text(envelope, "message");
    if (code.Data) xllm__copy_view(error->sProviderCode, sizeof(error->sProviderCode), code);
    else if (raw && xrtValueGetInt(raw, &number))
        (void)snprintf(error->sProviderCode, sizeof(error->sProviderCode), "%lld", (long long)number);
    if (type.Data) xllm__copy_view(error->sProviderType, sizeof(error->sProviderType), type);
    if (message.Data) xllm__copy_view(error->sProviderMessage, sizeof(error->sProviderMessage), message);

    /* A generic stream break after an output item is an unfinished draft,
     * even before the first text delta. It cannot be replayed by xllm.
     * A failed response needs an explicit transient tag. Never infer a
     * transient cause from provider prose or discard a conflicting code. */
    bool incomplete = call->bSawEvent && !call->bDone &&
        call->uHttpStatus >= 200 && call->uHttpStatus < 300 &&
        !(call->pResponse && call->pResponse->sRefusal) &&
        (!nested || xrtValueType(nested) == XVALUE_OBJECT) &&
        (!raw || code.Data) && (!xllm__json_get(nested, "type") || type.Data) &&
        !(source == nested && xllm__json_get(envelope, "code")) &&
        (!failed || code.Size || type.Size) &&
        xllm__responses_interruption_tag(code) && xllm__responses_interruption_tag(type);
    xllm__error_set(error, incomplete ? XLLM_ERROR_INCOMPLETE_RESPONSE : XLLM_ERROR_UPSTREAM,
                    incomplete ? "provider interrupted an unfinished response stream" :
                    failed ? "provider reported a failed response" : "provider returned a stream error");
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
    tType = xllm__json_text(pRoot, "type");
#define XLLM_IS(name)                                                                              \
    (tType.Size == sizeof(name) - 1u && memcmp(tType.Data, name, sizeof(name) - 1u) == 0)
    if (!XLLM_IS("error") && !XLLM_IS("response.failed") &&
        !XLLM_IS("response.created") && !XLLM_IS("response.in_progress") &&
        !XLLM_IS("response.queued")) pCall->bSawEvent = true;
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
    else if (XLLM_IS("response.output_text.done"))
    {
        /* Some bridges send no text deltas or output_item.done. Retain
         * the completed part without displaying a second copy of it. */
        xvalue *parts, *part, *msg = xrtValueObject();
        xstrview id = xllm__json_text(pRoot, "item_id");
        int64 pos = 0;
        bool indexed = xrtValueGetInt(xllm__json_get(pRoot, "output_index"), &pos) && pos >= 0;
        uint64 content = xllm__json_u64(pRoot, "content_index");
        if (!indexed && !id.Size) pos = 0;
        bOk = msg && xrtValueObjectSetNew(msg, xrtStrView("type"), xrtValueString(xrtStrView("message"))) &&
              (!id.Size || xrtValueObjectSetNew(msg, xrtStrView("id"), xrtValueString(id))) &&
              xllm__responses_put(pCall, msg, indexed ? (size_t)pos : SIZE_MAX, indexed);
        if (bOk && !indexed)
        {
            pos = (int64)xrtValueCount(pCall->pResponsesItems) - 1;
            while (pos > 0 && id.Size && !xllm__responses_same_id(
                   xrtValueArrayGet(pCall->pResponsesItems, (size_t)pos), msg)) --pos;
        }
        xrtValueRelease(msg);
        msg = bOk ? xrtValueArrayEdit(pCall->pResponsesItems, (size_t)pos) : NULL;
        if (msg && !xllm__json_get(msg, "content"))
            bOk = xrtValueObjectSetNew(msg, xrtStrView("content"), xrtValueArray());
        parts = bOk && msg ? xrtValueObjectEdit(msg, xrtStrView("content")) : NULL;
        part = xrtValueObject();
        bOk = parts && part && content < 4096u &&
              xrtValueObjectSetNew(part, xrtStrView("type"), xrtValueString(xrtStrView("output_text"))) &&
              xrtValueObjectSetNew(part, xrtStrView("text"), xrtValueString(xllm__json_text(pRoot, "text")));
        while (bOk && xrtValueCount(parts) < content) bOk = xrtValueArrayAppendNew(parts, xrtValueNull());
        if (bOk) bOk = content == xrtValueCount(parts) ? xrtValueArrayAppend(parts, part)
                                                      : xrtValueArraySet(parts, (size_t)content, part);
        xrtValueRelease(part);
        if (!bOk && pCall->tError.eCode == XLLM_ERROR_NONE)
            xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "cannot retain final message part");
    }
    else if (XLLM_IS("response.refusal.delta"))
        bOk = xllm__assemble_refusal(pCall, xllm__json_text(pRoot, "delta"));
    else if (XLLM_IS("response.refusal.done"))
        bOk = xllm__responses_refusal(pCall, xllm__json_text(pRoot, "refusal"));
    else if (XLLM_IS("response.output_item.done") || XLLM_IS("response.output_item.added"))
    {
        xvalue *item = xllm__json_get(pRoot, "item");
        bool added = XLLM_IS("response.output_item.added");
        int64 pos = 0;
        bool indexed = xrtValueGetInt(xllm__json_get(pRoot, "output_index"), &pos) && pos >= 0;
        if (item)
        {
            bOk = xllm__responses_put(pCall, item, indexed ? (size_t)pos : SIZE_MAX, indexed);
            if (bOk && xllm__view_is(xllm__json_text(item, "type"), "function_call"))
                bOk = (added || xllm__responses_status(pCall, item)) &&
                      xllm__responses_tool(pCall, item, added);
        }
    }
    else if (XLLM_IS("response.function_call_arguments.delta") ||
             XLLM_IS("response.function_call_arguments.done"))
    {
        xstrview id = xllm__json_text(pRoot, "item_id");
        size_t iTool = xllm__assemble_find_item_tool(pCall, id.Data);
        if (iTool != SIZE_MAX)
        {
            if (XLLM_IS("response.function_call_arguments.done"))
                bOk = xllm__confirm_arguments(pCall, iTool, xllm__json_text(pRoot, "arguments"));
            else
                bOk = xllm__assemble_tool(pCall, iTool, (xstrview){0}, (xstrview){0},
                                           xllm__json_text(pRoot, "delta"));
        }
    }
    else if (XLLM_IS("response.completed"))
    {
        xvalue *pResponse = xllm__json_get(pRoot, "response");
        xllm_usage tUsage;
        bOk = xllm__responses_complete(pCall, pResponse);
        xrtValueRelease(pCall->pResponsesItems);
        pCall->pResponsesItems = NULL;
        memset(&tUsage, 0, sizeof(tUsage));
        xllm__responses_fill_usage(&tUsage, xllm__json_get(pResponse, "usage"));
        if (tUsage.uReported)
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
        if (tUsage.uReported)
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
    else if (XLLM_IS("response.failed") || XLLM_IS("error"))
    {
        xllm__responses_stream_error(pCall, pRoot, XLLM_IS("response.failed"));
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
    {
        xstrview status = xllm__json_text(pRoot, "status");
        if (!xllm__view_is(status, "incomplete") && !xllm__responses_status(pCall, pRoot))
        {
            xrtValueRelease(pRoot);
            return false;
        }
    }
    pOutput = xllm__json_get(pRoot, "output");
    if (bOk && !(pCall->bCompactionTrigger && xllm__view_is(xllm__json_text(pRoot, "status"), "incomplete")))
        bOk = xllm__responses_capture(pCall, pOutput);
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
                        if (xllm__view_is(tBlockType, "refusal"))
                            bOk = xllm__responses_refusal(pCall, xllm__json_text(pBlock, "refusal"));
                        else if (tBlockType.Size == 11u &&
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
                if (!xllm__responses_status(pCall, pItem) || !xllm__assemble_tool(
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
                                                        xllm__responses_fill_error};

const xllm_dialect_ops *xllm__dialect_responses(void) { return &XLLM_RESPONSES_DIALECT; }
