#include "../internal/xllm_internal.h"

/* Anthropic Messages dialect.
 *
 * Request: system messages lift to the top-level system field, tool results
 * ride user messages as tool_result blocks, assistant tool calls become
 * tool_use blocks, and max_tokens is always sent (the endpoint requires it).
 * Streaming: typed events (message_start / content_block_start / _delta /
 * _stop / message_delta / message_stop / error / ping) are decoded through
 * the framing layer's event-name field. Thinking signatures are captured
 * into the reasoning block's native blob and replayed as thinking blocks
 * when history carries a thinking_signature NATIVE part. */

static size_t xllm__anthropic_build_auth(const xllm_client *pClient, xllm_auth_header *pOut,
                                         size_t iCap)
{
    size_t iKeyLen;
    if (!pClient || !pOut || iCap < 2u)
    {
        return 0u;
    }
    memset(pOut, 0, sizeof(*pOut) * 2u);
    if (!pClient->sApiKey[0])
    {
        xllm__copy_text(pOut[0].sName, sizeof(pOut[0].sName), "anthropic-version");
        pOut[0].sValue = xllm__strdup("2023-06-01");
        return pOut[0].sValue ? 1u : 0u;
    }
    iKeyLen = strlen(pClient->sApiKey);
    pOut[0].sValue = (char *)xllm__malloc(iKeyLen + 1u);
    pOut[1].sValue = (char *)xllm__malloc(16u);
    if (!pOut[0].sValue || !pOut[1].sValue)
    {
        xllm__free(pOut[0].sValue);
        xllm__free(pOut[1].sValue);
        pOut[0].sValue = NULL;
        pOut[1].sValue = NULL;
        return 0u;
    }
    memcpy(pOut[0].sValue, pClient->sApiKey, iKeyLen + 1u);
    memcpy(pOut[1].sValue, "2023-06-01", 11u);
    xllm__copy_text(pOut[0].sName, sizeof(pOut[0].sName), "x-api-key");
    xllm__copy_text(pOut[1].sName, sizeof(pOut[1].sName), "anthropic-version");
    return 2u;
}

static bool xllm__anthropic_append_source_b64(xllm_buf *pBuf, const xllm_part *pPart)
{
    str sEncoded = xrtBase64EncodeNew(pPart->pData, pPart->iDataSize, NULL);
    bool bOk;
    if (!sEncoded)
    {
        return false;
    }
    bOk = xllm__buf_append_cstr(pBuf, "{\"type\":\"base64\",\"media_type\":") &&
          xllm__json_string(pBuf,
                            pPart->sMediaType ? pPart->sMediaType : "application/octet-stream") &&
          xllm__buf_append_cstr(pBuf, ",\"data\":") && xllm__json_string(pBuf, sEncoded) &&
          xllm__buf_append_char(pBuf, '}');
    xrtFree(sEncoded);
    return bOk;
}

static bool xllm__anthropic_append_part(xllm_buf *pBuf, const xllm_part *pPart, xllm_error *pError)
{
    switch (pPart->eKind)
    {
    case XLLM_PART_TEXT:
        if (!xllm__buf_append_cstr(pBuf, "{\"type\":\"text\",\"text\":") ||
            !xllm__json_string(pBuf, pPart->sText ? pPart->sText : "") ||
            !xllm__buf_append_char(pBuf, '}'))
        {
            return false;
        }
        return true;
    case XLLM_PART_IMAGE:
        if (pPart->sSourceUrl && pPart->sSourceUrl[0])
        {
            if (!xllm__buf_append_cstr(
                    pBuf, "{\"type\":\"image\",\"source\":{\"type\":\"url\",\"url\":") ||
                !xllm__json_string(pBuf, pPart->sSourceUrl) || !xllm__buf_append_cstr(pBuf, "}}"))
            {
                return false;
            }
            return true;
        }
        if (!pPart->pData || !pPart->iDataSize)
        {
            xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "image part has neither bytes nor URL");
            return false;
        }
        if (!xllm__buf_append_cstr(pBuf, "{\"type\":\"image\",\"source\":") ||
            !xllm__anthropic_append_source_b64(pBuf, pPart) || !xllm__buf_append_char(pBuf, '}'))
        {
            return false;
        }
        return true;
    case XLLM_PART_AUDIO:
        if (!pPart->pData || !pPart->iDataSize)
        {
            xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT, "audio part requires bytes");
            return false;
        }
        if (!xllm__buf_append_cstr(pBuf, "{\"type\":\"audio\",\"source\":") ||
            !xllm__anthropic_append_source_b64(pBuf, pPart) || !xllm__buf_append_char(pBuf, '}'))
        {
            return false;
        }
        return true;
    case XLLM_PART_FILE:
        if (!pPart->pData || !pPart->iDataSize)
        {
            xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT, "file part requires bytes");
            return false;
        }
        if (!xllm__buf_append_cstr(pBuf, "{\"type\":\"document\",\"source\":") ||
            !xllm__anthropic_append_source_b64(pBuf, pPart) || !xllm__buf_append_char(pBuf, '}'))
        {
            return false;
        }
        return true;
    case XLLM_PART_NATIVE:
        return xllm__buf_append_cstr(pBuf, pPart->sText ? pPart->sText : "{}");
    default:
        xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                        "message part has an unsupported kind");
        return false;
    }
}

/* Message content: plain string for a single text part, block array else. */
static bool xllm__anthropic_append_content(xllm_buf *pBuf, const xllm_message *pMessage,
                                           bool bToolResult, xllm_error *pError)
{
    size_t i;
    size_t iBlocks = 0u;
    if (pMessage->iPartCount == 0u)
    {
        return xllm__json_string(pBuf, pMessage->sContent ? pMessage->sContent : "");
    }
    if (pMessage->iPartCount == 1u && pMessage->pParts[0].eKind == XLLM_PART_TEXT && !bToolResult)
    {
        return xllm__json_string(pBuf, pMessage->pParts[0].sText ? pMessage->pParts[0].sText : "");
    }
    for (i = 0u; i < pMessage->iPartCount; ++i)
    {
        if (pMessage->pParts[i].eKind == XLLM_PART_REASONING)
        {
            continue;
        }
        ++iBlocks;
    }
    if (!iBlocks)
    {
        return xllm__json_string(pBuf, "");
    }
    if (!xllm__buf_append_char(pBuf, '['))
    {
        return false;
    }
    {
        bool bFirst = true;
        for (i = 0u; i < pMessage->iPartCount; ++i)
        {
            if (pMessage->pParts[i].eKind == XLLM_PART_REASONING)
            {
                continue;
            }
            if (!bFirst && !xllm__buf_append_char(pBuf, ','))
            {
                return false;
            }
            if (!xllm__anthropic_append_part(pBuf, &pMessage->pParts[i], pError))
            {
                return false;
            }
            bFirst = false;
        }
    }
    return xllm__buf_append_char(pBuf, ']');
}

typedef struct xllm__anthropic_writer
{
    xllm_buf *pBody;
    bool bAnyMessage;
    bool bPendingToolUser;
    bool bScoped;
    xllm_error *pError;
} xllm__anthropic_writer;

static bool xllm__anthropic_message_open(xllm__anthropic_writer *pWriter, const char *sRole)
{
    if (pWriter->bAnyMessage && !xllm__buf_append_char(pWriter->pBody, ','))
    {
        return false;
    }
    if (!xllm__buf_append_cstr(pWriter->pBody, "{\"role\":") ||
        !xllm__json_string(pWriter->pBody, sRole) ||
        !xllm__buf_append_cstr(pWriter->pBody, ",\"content\":"))
    {
        return false;
    }
    pWriter->bAnyMessage = true;
    return true;
}

/* Message parts already hold text and (thinking, signature) pairs. Store
 * only the blocks to insert between those parts. Never save tool arguments. */
bool xllm__anthropic_capture(xllm_call *pCall)
{
    xllm_response *r = pCall->pResponse;
    xllm_buf buf = {0};
    char scope[65];
    size_t i, parts = 0, count = 0;
    for (i = 0; i < r->iBlockCount; ++i)
        if (r->pBlocks[i].sNative) break;
    if (i == r->iBlockCount || !xllm__replay_scope(pCall->pClient, pCall->sSelectedModel, pCall->sReplayIdentity, scope))
        return true;
    if (!xllm__buf_append_cstr(&buf, XLLM_ANTHROPIC_REPLAY_PREFIX) ||
        !xllm__buf_append_cstr(&buf, scope) || !xllm__buf_append_cstr(&buf, "\",\"insert\":[")) goto fail;
    for (i = 0; i < r->iBlockCount; ++i)
    {
        const xllm_block *b = &r->pBlocks[i];
        char number[48];
        if (b->eKind == XLLM_BLOCK_TEXT || b->eKind == XLLM_BLOCK_REASONING)
        {
            parts += (b->eKind == XLLM_BLOCK_REASONING && b->sNative) ? 2u : 1u;
            continue;
        }
        snprintf(number, sizeof(number), "%s{\"at\":%llu,", count++ ? "," : "", (unsigned long long)parts);
        if (!xllm__buf_append_cstr(&buf, number)) goto fail;
        if (b->eKind == XLLM_BLOCK_REDACTED_THINKING)
        {
            if (!xllm__buf_append_cstr(&buf, "\"block\":") ||
                !xllm__buf_append_cstr(&buf, b->sNative)) goto fail;
        }
        else if (!xllm__buf_append_cstr(&buf, "\"id\":") ||
                 !xllm__json_string(&buf, r->pToolCalls[b->iToolIndex].sId)) goto fail;
        if (!xllm__buf_append_char(&buf, '}')) goto fail;
    }
    if (!xllm__buf_append_cstr(&buf, "]}")) goto fail;
    xllm__free(r->sResponsesReplay);
    r->sResponsesReplay = xllm__buf_detach(&buf);
    return r->sResponsesReplay != NULL;
fail:
    xllm__buf_reset(&buf);
    return false;
}

static bool xllm__anthropic_inserts_valid(xvalue *items, const xllm_message *msg)
{
    size_t i, tool = 0;
    int64 at = 0;
    if (!items || xrtValueType(items) != XVALUE_ARRAY) return false;
    for (i = 0; i < xrtValueCount(items); ++i)
    {
        xvalue *item = xrtValueArrayGet(items, i);
        xvalue *block = xllm__json_get(item, "block");
        int64 prev = at;
        if (!xrtValueGetInt(xllm__json_get(item, "at"), &at) || at < prev ||
            (uint64)at > msg->iPartCount) return false;
        if (block)
        {
            if (!xllm__view_is(xllm__json_text(block, "type"), "redacted_thinking") ||
                !xllm__json_text(block, "data").Size) return false;
        }
        else if (tool >= msg->iToolCallCount || !msg->pToolCalls[tool].sId ||
                 !xllm__view_is(xllm__json_text(item, "id"), msg->pToolCalls[tool++].sId))
            return false;
    }
    return tool == msg->iToolCallCount;
}

static bool xllm__anthropic_write_tool(xllm_buf *body, const xllm_tool_call *tool)
{
    return xllm__buf_append_cstr(body, "{\"type\":\"tool_use\",\"id\":") &&
           xllm__json_string(body, tool->sId ? tool->sId : "") &&
           xllm__buf_append_cstr(body, ",\"name\":") &&
           xllm__json_string(body, tool->sName ? tool->sName : "") &&
           xllm__buf_append_cstr(body, ",\"input\":") &&
           xllm__buf_append_cstr(body, tool->sArgumentsJson ? tool->sArgumentsJson : "{}") &&
           xllm__buf_append_char(body, '}');
}

static bool xllm__anthropic_append_message(xllm__anthropic_writer *pWriter,
                                           const xllm_message *pMessage, xvalue *replay)
{
    xllm_buf *pBody = pWriter->pBody;
    size_t i;
    if (pMessage->eRole == XLLM_ROLE_TOOL)
    {
        /* xwork stores the outcome in the tool-result envelope. Do not
         * infer failure from arbitrary error-like words inside tool output. */
        const char *receipt = pMessage->sContent;
        bool failed;
        if (!receipt && pMessage->iPartCount && pMessage->pParts[0].eKind == XLLM_PART_TEXT)
            receipt = pMessage->pParts[0].sText;
        failed = receipt && !strncmp(receipt, "status: error\ntool: ", sizeof("status: error\ntool: ") - 1u);
        /* Tool results accumulate into a shared user message. */
        if (!pWriter->bPendingToolUser)
        {
            if (!xllm__anthropic_message_open(pWriter, "user") ||
                !xllm__buf_append_char(pBody, '['))
            {
                return false;
            }
            pWriter->bPendingToolUser = true;
        }
        else if (!xllm__buf_append_char(pBody, ','))
        {
            return false;
        }
        if (!xllm__buf_append_cstr(pBody, "{\"type\":\"tool_result\",\"tool_use_id\":") ||
            !xllm__json_string(pBody, pMessage->sToolCallId ? pMessage->sToolCallId : "") ||
            (failed && !xllm__buf_append_cstr(pBody, ",\"is_error\":true")) ||
            !xllm__buf_append_cstr(pBody, ",\"content\":"))
        {
            return false;
        }
        if (pMessage->iPartCount > 1u ||
            (pMessage->iPartCount == 1u && pMessage->pParts[0].eKind != XLLM_PART_TEXT))
        {
            if (!xllm__anthropic_append_content(pBody, pMessage, true, pWriter->pError) ||
                !xllm__buf_append_char(pBody, '}'))
            {
                return false;
            }
        }
        else if (!xllm__json_string(pBody, pMessage->sContent ? pMessage->sContent : "") ||
                 !xllm__buf_append_char(pBody, '}'))
        {
            return false;
        }
        return true;
    }
    if (pWriter->bPendingToolUser)
    {
        if (!xllm__buf_append_char(pBody, ']') || !xllm__buf_append_char(pBody, '}'))
        {
            return false;
        }
        pWriter->bPendingToolUser = false;
    }
    if (!xllm__anthropic_message_open(pWriter, pMessage->eRole == XLLM_ROLE_ASSISTANT ? "assistant"
                                                                                      : "user"))
    {
        return false;
    }
    if (pMessage->eRole != XLLM_ROLE_ASSISTANT)
    {
        if (!xllm__anthropic_append_content(pBody, pMessage, false, pWriter->pError) ||
            !xllm__buf_append_char(pBody, '}'))
        {
            return false;
        }
        return true;
    }
    /* Assistant: text and tool_use blocks ride one content array. */
    if (!xllm__buf_append_char(pBody, '['))
    {
        return false;
    }
    {
        bool bFirst = true;
        xvalue *items = xllm__json_get(replay, "insert");
        size_t cursor = 0, tool = 0;
        bool scoped = pMessage->sNative && !strncmp(pMessage->sNative, XLLM_ANTHROPIC_REPLAY_PREFIX,
                                                    sizeof(XLLM_ANTHROPIC_REPLAY_PREFIX) - 1u);
        if (!xllm__anthropic_inserts_valid(items, pMessage)) items = NULL;
        for (i = 0; ; ++i)
        {
            const xllm_part *part;
            while (items && cursor < xrtValueCount(items))
            {
                xvalue *item = xrtValueArrayGet(items, cursor);
                xvalue *block = xllm__json_get(item, "block");
                if (xllm__json_u64(item, "at") != i) break;
                if (!bFirst && !xllm__buf_append_char(pBody, ',')) return false;
                if (block ? !xllm__write_value(pBody, block) :
                    !xllm__anthropic_write_tool(pBody, &pMessage->pToolCalls[tool++])) return false;
                ++cursor;
                bFirst = false;
            }
            if (i == pMessage->iPartCount) break;
            part = &pMessage->pParts[i];
            if (part->eKind == XLLM_PART_REASONING) continue;
            if (xllm__part_is_thinking_signature(part))
            {
                const char *thinking = pMessage->sReasoningContent;
                if ((pWriter->bScoped || scoped) && !items) continue;
                if (i && pMessage->pParts[i - 1u].eKind == XLLM_PART_REASONING)
                    thinking = pMessage->pParts[i - 1u].sText;
                if ((!bFirst && !xllm__buf_append_char(pBody, ',')) ||
                    !xllm__buf_append_cstr(pBody, "{\"type\":\"thinking\",\"thinking\":") ||
                    !xllm__json_string(pBody, thinking ? thinking : "") ||
                    !xllm__buf_append_cstr(pBody, ",\"signature\":") ||
                    !xllm__json_string(pBody, part->sText ? part->sText : "") ||
                    !xllm__buf_append_char(pBody, '}')) return false;
            }
            else if ((!bFirst && !xllm__buf_append_char(pBody, ',')) ||
                     !xllm__anthropic_append_part(pBody, part, pWriter->pError)) return false;
            bFirst = false;
        }
        if (pMessage->sContent && pMessage->sContent[0])
        {
            if ((!bFirst && !xllm__buf_append_char(pBody, ',')) ||
                !xllm__buf_append_cstr(pBody, "{\"type\":\"text\",\"text\":") ||
                !xllm__json_string(pBody, pMessage->sContent) || !xllm__buf_append_char(pBody, '}'))
                return false;
            bFirst = false;
        }
        for (; tool < pMessage->iToolCallCount; ++tool)
        {
            if ((!bFirst && !xllm__buf_append_char(pBody, ',')) ||
                !xllm__anthropic_write_tool(pBody, &pMessage->pToolCalls[tool])) return false;
            bFirst = false;
        }
        if (bFirst && !xllm__buf_append_cstr(pBody, "{\"type\":\"text\",\"text\":\"\"}"))
        {
            return false;
        }
    }
    if (!xllm__buf_append_char(pBody, ']') || !xllm__buf_append_char(pBody, '}'))
    {
        return false;
    }
    return true;
}

static char *xllm__anthropic_build_request(xllm_client *pClient, const xllm_request *pRequest,
                                           xllm_error *pError)
{
    xllm_buf tBody = {0};
    xllm_buf tSystem = {0};
    xllm__anthropic_writer tWriter;
    char scope[65] = {0};
    const char *sModel;
    uint32_t uMaxTokens;
    size_t i;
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
    uMaxTokens =
        pRequest->uMaxOutputTokens ? pRequest->uMaxOutputTokens : pClient->uMaxOutputTokens;
    if (!uMaxTokens)
    {
        uMaxTokens = 4096u;
    }
    {
        char sValue[32];
        (void)snprintf(sValue, sizeof(sValue), "%u", (unsigned)uMaxTokens);
        if (!xllm__buf_append_cstr(&tBody, ",\"max_tokens\":") ||
            !xllm__buf_append_cstr(&tBody, sValue))
            goto oom;
    }
    if (tSystem.iLen && (!xllm__buf_append_cstr(&tBody, ",\"system\":") ||
                         !xllm__json_string(&tBody, tSystem.pData ? tSystem.pData : "")))
        goto oom;
    if (!xllm__buf_append_cstr(&tBody, ",\"messages\":["))
        goto oom;
    tWriter.pBody = &tBody;
    tWriter.bScoped = (pClient->tModelProfile.uCapabilities & XLLM_CAP_SCOPED_HISTORY) != 0;
    tWriter.bAnyMessage = false;
    tWriter.bPendingToolUser = false;
    tWriter.pError = pError;
    for (i = 0u; i < pRequest->iMessageCount; ++i)
    {
        const xllm_message *pMessage = &pRequest->pMessages[i];
        if (pMessage->eRole == XLLM_ROLE_SYSTEM)
        {
            continue;
        }
        xvalue *replay = NULL;
        bool ok;
        if (pMessage->sNative && !scope[0]) (void)xllm__replay_scope(pClient, sModel, pRequest->sReplayIdentity, scope);
        ok = xllm__replay_read(pMessage, XLLM_ANTHROPIC_REPLAY_PREFIX, scope, &replay) &&
             xllm__anthropic_append_message(&tWriter, pMessage, replay);
        xrtValueRelease(replay);
        if (!ok)
        {
            if (pError && pError->eCode == XLLM_ERROR_NONE)
            {
                xllm__error_set(pError, XLLM_ERROR_OUT_OF_MEMORY, "failed to build request JSON");
            }
            goto fail;
        }
    }
    if (tWriter.bPendingToolUser)
    {
        if (!xllm__buf_append_char(&tBody, ']') || !xllm__buf_append_char(&tBody, '}'))
            goto oom;
    }
    if (!xllm__buf_append_char(&tBody, ']'))
        goto oom;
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
            if (!xllm__buf_append_cstr(&tBody, "{\"name\":") ||
                !xllm__json_string(&tBody, pTool->sName) ||
                !xllm__buf_append_cstr(&tBody, ",\"description\":") ||
                !xllm__json_string(&tBody, pTool->sDescription ? pTool->sDescription : "") ||
                !xllm__buf_append_cstr(&tBody, ",\"input_schema\":") ||
                !xllm__buf_append_cstr(&tBody, sSchema) || !xllm__buf_append_char(&tBody, '}'))
                goto oom;
        }
        if (!xllm__buf_append_char(&tBody, ']') ||
            !xllm__buf_append_cstr(&tBody, ",\"tool_choice\":"))
            goto oom;
        switch (pRequest->eToolChoice)
        {
        case XLLM_TOOL_CHOICE_AUTO:
            if (!xllm__buf_append_cstr(&tBody, "{\"type\":\"auto\""))
                goto oom;
            break;
        case XLLM_TOOL_CHOICE_NONE:
            if (!xllm__buf_append_cstr(&tBody, "{\"type\":\"none\""))
                goto oom;
            break;
        case XLLM_TOOL_CHOICE_REQUIRED:
            if (!xllm__buf_append_cstr(&tBody, "{\"type\":\"any\""))
                goto oom;
            break;
        case XLLM_TOOL_CHOICE_NAMED:
            if (!pRequest->sNamedTool || !pRequest->sNamedTool[0])
            {
                xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                                "named tool choice is missing a tool name");
                goto fail;
            }
            if (!xllm__buf_append_cstr(&tBody, "{\"type\":\"tool\",\"name\":") ||
                !xllm__json_string(&tBody, pRequest->sNamedTool))
                goto oom;
            break;
        default:
            xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT, "invalid tool choice");
            goto fail;
        }
        if (!pRequest->bParallelToolCalls && pRequest->eToolChoice != XLLM_TOOL_CHOICE_NONE &&
            !xllm__buf_append_cstr(&tBody, ",\"disable_parallel_tool_use\":true")) goto oom;
        if (!xllm__buf_append_char(&tBody, '}')) goto oom;
    }
    if (pRequest->bHasTemperature)
    {
        char sValue[64];
        (void)snprintf(sValue, sizeof(sValue), "%.17g", pRequest->fTemperature);
        if (!xllm__buf_append_cstr(&tBody, ",\"temperature\":") ||
            !xllm__buf_append_cstr(&tBody, sValue))
            goto oom;
    }
    if (pRequest->bHasTopP)
    {
        char sValue[64];
        (void)snprintf(sValue, sizeof(sValue), "%.17g", pRequest->fTopP);
        if (!xllm__buf_append_cstr(&tBody, ",\"top_p\":") || !xllm__buf_append_cstr(&tBody, sValue))
            goto oom;
    }
    if (pRequest->sStop && pRequest->sStop[0])
    {
        if (!xllm__buf_append_cstr(&tBody, ",\"stop_sequences\":[") ||
            !xllm__json_string(&tBody, pRequest->sStop) || !xllm__buf_append_char(&tBody, ']'))
            goto oom;
    }
    /* A provider-specific extra_body takes precedence. Preserve the
     * explicit budget API for manual thinking on older Messages models. */
    const char *effort = pRequest->sReasoningEffort && pRequest->sReasoningEffort[0]
                           ? pRequest->sReasoningEffort :
                         (pClient->tModelProfile.uCapabilities & XLLM_CAP_REASONING_CONTROL)
                           ? pClient->sReasoningEffort : NULL;
    bool hasThinking = false, hasOutput = false;
    uint32_t budget = pRequest->uReasoningBudgetTokens;
    if (pRequest->sExtraBodyJson && pRequest->sExtraBodyJson[0])
    {
        xvalue *extra = xrtJsonParse(xrtStrView(pRequest->sExtraBodyJson));
        if (!extra) goto oom;
        hasThinking = xllm__json_get(extra, "thinking") != NULL;
        hasOutput = xllm__json_get(extra, "output_config") != NULL;
        xrtValueRelease(extra);
    }
    if (!hasThinking && !budget && effort && *effort && strcmp(effort, "default"))
    {
        if (!strcmp(effort, "off") || !strcmp(effort, "none"))
        {
            if (!xllm__buf_append_cstr(&tBody, ",\"thinking\":{\"type\":\"disabled\"}")) goto oom;
        }
        else if (strstr(sModel, "claude-3-7") || strstr(sModel, "claude-3.7") ||
                 strstr(sModel, "claude-sonnet-4-2025") || strstr(sModel, "claude-opus-4-2025") ||
                 strstr(sModel, "claude-opus-4-1") || strstr(sModel, "claude-haiku-4-5") ||
                 strstr(sModel, "claude-sonnet-4-5") || strstr(sModel, "claude-opus-4-5") ||
                 strstr(sModel, "claude-sonnet-4.5") || strstr(sModel, "claude-opus-4.5"))
        {
            budget = !strcmp(effort, "low") ? 1024u : !strcmp(effort, "medium") ? 4096u : 8192u;
            if (uMaxTokens <= 1024u)
            {
                xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT, "manual thinking needs max_tokens above 1024");
                goto fail;
            }
            if (budget >= uMaxTokens) budget = uMaxTokens - 1u;
        }
        else
        {
            if (!xllm__buf_append_cstr(&tBody, ",\"thinking\":{\"type\":\"adaptive\"}")) goto oom;
            if (!hasOutput && (!xllm__buf_append_cstr(&tBody, ",\"output_config\":{\"effort\":") ||
                !xllm__json_string(&tBody, !strcmp(effort, "minimal") ? "low" : effort) ||
                !xllm__buf_append_char(&tBody, '}'))) goto oom;
        }
    }
    if (!hasThinking && budget)
    {
        char sValue[32];
        (void)snprintf(sValue, sizeof(sValue), "%u", (unsigned)budget);
        if (!xllm__buf_append_cstr(&tBody,
                                   ",\"thinking\":{\"type\":\"enabled\",\"budget_tokens\":") ||
            !xllm__buf_append_cstr(&tBody, sValue) || !xllm__buf_append_char(&tBody, '}'))
            goto oom;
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
/* Streaming decode                                                    */
/* ------------------------------------------------------------------ */

static bool xllm__anthropic_usage_in(xllm_call *pCall, xvalue *pUsage)
{
    xllm_response *pResponse = xllm__assemble_ensure(pCall);
    xllm_usage tUsage;
    if (!pResponse)
    {
        return false;
    }
    if (!pUsage)
    {
        return true;
    }
    tUsage = pResponse->tUsage;
    /* Public input usage includes cached tokens on every dialect. Anthropic
     * reports disjoint categories; streaming updates are cumulative snapshots,
     * so recover the uncached component before merging, never add twice. */
    if (tUsage.uCachedInputTokens > tUsage.uInputTokens ||
        tUsage.uCacheWriteTokens > tUsage.uInputTokens - tUsage.uCachedInputTokens)
        goto overflow;
    uint64_t uUncached = tUsage.uInputTokens - tUsage.uCachedInputTokens - tUsage.uCacheWriteTokens;
    uint64_t uValue = xllm__json_u64(pUsage, "input_tokens");
    if (uValue > uUncached) uUncached = uValue;
    uValue = xllm__json_u64(pUsage, "cache_read_input_tokens");
    if (uValue > tUsage.uCachedInputTokens) tUsage.uCachedInputTokens = uValue;
    uValue = xllm__json_u64(pUsage, "cache_creation_input_tokens");
    if (uValue > tUsage.uCacheWriteTokens) tUsage.uCacheWriteTokens = uValue;
    uValue = xllm__json_u64(pUsage, "output_tokens");
    if (uValue > tUsage.uOutputTokens) tUsage.uOutputTokens = uValue;
    if (uUncached > UINT64_MAX - tUsage.uCachedInputTokens ||
        uUncached + tUsage.uCachedInputTokens > UINT64_MAX - tUsage.uCacheWriteTokens)
        goto overflow;
    tUsage.uInputTokens = uUncached + tUsage.uCachedInputTokens + tUsage.uCacheWriteTokens;
    if (tUsage.uInputTokens > UINT64_MAX - tUsage.uOutputTokens) goto overflow;
    tUsage.uTotalTokens = tUsage.uInputTokens + tUsage.uOutputTokens;
    return xllm__assemble_usage(pCall, &tUsage);
overflow:
    xllm__error_set(&pCall->tError, XLLM_ERROR_PROTOCOL, "Anthropic token usage overflows");
    return false;
}

/* Open a distinct block even for empty thinking. In omitted-display mode
 * Claude may send just a signature, including after another thinking block. */
static bool xllm__anthropic_begin_block(xllm_call *pCall, xvalue *pBlock, xstrview type)
{
    size_t i;
    if (xllm__view_is(type, "redacted_thinking"))
    {
        xllm_buf buf = {0};
        if (!xllm__json_text(pBlock, "data").Size) return true;
        if (!xllm__assemble_block_open(pCall, XLLM_BLOCK_REDACTED_THINKING, &i)) return false;
        if (xllm__write_value(&buf, pBlock))
        {
            pCall->pResponse->pBlocks[i].sNative = xllm__buf_detach(&buf);
            return true;
        }
        xllm__buf_reset(&buf);
        xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "cannot keep redacted thinking");
        return false;
    }
    if (xllm__view_is(type, "thinking"))
        return xllm__assemble_block_open(pCall, XLLM_BLOCK_REASONING, &i) &&
               xllm__assemble_text(pCall, XLLM_BLOCK_REASONING, xllm__json_text(pBlock, "thinking"), NULL) &&
               xllm__assemble_native(pCall, XLLM_BLOCK_REASONING, xllm__json_text(pBlock, "signature"));
    if (xllm__view_is(type, "text"))
        return xllm__assemble_block_open(pCall, XLLM_BLOCK_TEXT, &i) &&
               xllm__assemble_text(pCall, XLLM_BLOCK_TEXT, xllm__json_text(pBlock, "text"), NULL);
    return true;
}

static bool xllm__anthropic_decode_sse(xllm_call *pCall, const xllm_sse_fields *pFields)
{
    xvalue *pRoot;
    bool bOk = true;
    xstrview tType = {0};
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
    tType = pFields->tEvent.Size ? pFields->tEvent : xllm__json_text(pRoot, "type");
#define XLLM_IS(name)                                                                              \
    (tType.Size == sizeof(name) - 1u && memcmp(tType.Data, name, sizeof(name) - 1u) == 0)
    if (XLLM_IS("ping") || XLLM_IS("content_block_stop"))
    {
        goto done;
    }
    if (XLLM_IS("message_stop"))
    {
        pCall->bDone = true;
        goto done;
    }
    if (XLLM_IS("error"))
        goto error;
    if (XLLM_IS("message_start"))
    {
        xvalue *pMessage = xllm__json_get(pRoot, "message");
        if (!xllm__anthropic_usage_in(pCall, xllm__json_get(pMessage, "usage")))
        {
            bOk = false;
        }
        goto done;
    }
    if (XLLM_IS("content_block_start"))
    {
        xvalue *pBlock = xllm__json_get(pRoot, "content_block");
        xstrview tBlockType = xllm__json_text(pBlock, "type");
        uint64_t uIndex = xllm__json_u64(pRoot, "index");
        if (tBlockType.Size == 8u && memcmp(tBlockType.Data, "tool_use", 8u) == 0)
        {
            size_t iTool = pCall->pResponse ? pCall->pResponse->iToolCallCount : 0u;
            if (!xllm__assemble_tool(pCall, iTool, xllm__json_text(pBlock, "id"),
                                     xllm__json_text(pBlock, "name"), (xstrview){0}))
            {
                bOk = false;
                goto done;
            }
            /* Native SSE starts with an empty object. Some bridges instead
             * deliver a complete, nonempty input in this first frame. */
            xvalue *input = xllm__json_get(pBlock, "input");
            if (input && xrtValueType(input) == XVALUE_OBJECT && xrtValueCount(input))
            {
                size_t bytes = 0;
                char *json = xrtJsonStringify(input, false, &bytes);
                if (!json)
                {
                    xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "cannot retain tool input");
                    bOk = false;
                    goto done;
                }
                bOk = xllm__assemble_tool(pCall, iTool, (xstrview){0}, (xstrview){0},
                                           (xstrview){json, bytes});
                xrtFree(json);
                if (!bOk) goto done;
            }
            if (!xllm__assemble_block_mark_tool(pCall, iTool) ||
                !xllm__assemble_set_block_tool(pCall, (size_t)uIndex, iTool))
            {
                bOk = false;
                goto done;
            }
        }
        else bOk = xllm__anthropic_begin_block(pCall, pBlock, tBlockType);
        goto done;
    }
    if (XLLM_IS("content_block_delta"))
    {
        xvalue *pDelta = xllm__json_get(pRoot, "delta");
        xstrview tDeltaType = xllm__json_text(pDelta, "type");
        uint64_t uIndex = xllm__json_u64(pRoot, "index");
        if (tDeltaType.Size == 10u && memcmp(tDeltaType.Data, "text_delta", 10u) == 0)
        {
            if (!xllm__assemble_text(pCall, XLLM_BLOCK_TEXT, xllm__json_text(pDelta, "text"), NULL))
            {
                bOk = false;
                goto done;
            }
        }
        else if (tDeltaType.Size == 14u && memcmp(tDeltaType.Data, "thinking_delta", 14u) == 0)
        {
            if (!xllm__assemble_text(pCall, XLLM_BLOCK_REASONING,
                                     xllm__json_text(pDelta, "thinking"), NULL))
            {
                bOk = false;
                goto done;
            }
        }
        else if (tDeltaType.Size == 15u && memcmp(tDeltaType.Data, "signature_delta", 15u) == 0)
        {
            if (!xllm__assemble_native(pCall, XLLM_BLOCK_REASONING,
                                       xllm__json_text(pDelta, "signature")))
            {
                bOk = false;
                goto done;
            }
        }
        else if (tDeltaType.Size == 16u && memcmp(tDeltaType.Data, "input_json_delta", 16u) == 0)
        {
            size_t iTool = xllm__assemble_map_block_tool(pCall, (size_t)uIndex);
            if (iTool)
            {
                if (!xllm__assemble_tool(pCall, iTool - 1u, (xstrview){0}, (xstrview){0},
                                         xllm__json_text(pDelta, "partial_json")))
                {
                    bOk = false;
                    goto done;
                }
            }
        }
        goto done;
    }
    if (XLLM_IS("message_delta"))
    {
        xvalue *pDelta = xllm__json_get(pRoot, "delta");
        xvalue *pUsage = xllm__json_get(pRoot, "usage");
        xllm_response *pResponse = xllm__assemble_ensure(pCall);
        xstrview tStop = xllm__json_text(pDelta, "stop_reason");
        if (!pResponse)
        {
            bOk = false;
            goto done;
        }
        if (tStop.Data && !xllm__assemble_finish(pCall, tStop))
        {
            bOk = false;
            goto done;
        }
        if (pUsage)
        {
            if (!xllm__anthropic_usage_in(pCall, pUsage))
            {
                bOk = false;
                goto done;
            }
        }
        goto done;
    }
#undef XLLM_IS
    goto done;
error:
    {
        xvalue *pError = xllm__json_get(pRoot, "error");
        xstrview tMessage = xllm__json_text(pError, "message");
        xstrview tErrorType = xllm__json_text(pError, "type");
        if (tMessage.Data)
            xllm__copy_view(pCall->tError.sProviderMessage, sizeof(pCall->tError.sProviderMessage),
                            tMessage);
        if (tErrorType.Data)
            xllm__copy_view(pCall->tError.sProviderType, sizeof(pCall->tError.sProviderType),
                            tErrorType);
        xllm__error_set(&pCall->tError, XLLM_ERROR_UPSTREAM, "provider returned a stream error");
        bOk = false;
    }
done:
    xrtValueRelease(pRoot);
    return bOk;
}

static bool xllm__anthropic_decode_json(xllm_call *pCall, xstrview tBody)
{
    xvalue *pRoot;
    xvalue *pContent;
    xllm_response *pResponse;
    size_t i;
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
    if (xllm__json_get(pRoot, "type"))
    {
        xstrview tType = xllm__json_text(pRoot, "type");
        if (tType.Size == 5u && memcmp(tType.Data, "error", 5u) == 0)
        {
            xvalue *pError = xllm__json_get(pRoot, "error");
            xstrview tMessage = xllm__json_text(pError, "message");
            xstrview tType2 = xllm__json_text(pError, "type");
            if (tMessage.Data)
                xllm__copy_view(pCall->tError.sProviderMessage,
                                sizeof(pCall->tError.sProviderMessage), tMessage);
            if (tType2.Data)
                xllm__copy_view(pCall->tError.sProviderType, sizeof(pCall->tError.sProviderType),
                                tType2);
            xllm__error_set(&pCall->tError, XLLM_ERROR_UPSTREAM, "provider returned an error");
            xrtValueRelease(pRoot);
            return false;
        }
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
    pContent = xllm__json_get(pRoot, "content");
    if (pContent && xrtValueType(pContent) == XVALUE_ARRAY)
    {
        size_t uCount = xrtValueCount(pContent);
        for (i = 0u; i < uCount; ++i)
        {
            xvalue *pBlock = xrtValueArrayGet(pContent, i);
            xstrview tType = xllm__json_text(pBlock, "type");
            if (!xllm__view_is(tType, "tool_use"))
            {
                if (!xllm__anthropic_begin_block(pCall, pBlock, tType))
                {
                    bOk = false;
                    break;
                }
            }
            else
            {
                xvalue *pInput = xllm__json_get(pBlock, "input");
                str sInput = NULL;
                xstrview tInput = {"{}", 2u};
                size_t iTool = pResponse->iToolCallCount;
                if (pInput)
                {
                    sInput = xrtJsonStringify(pInput, false, &tInput.Size);
                    if (!sInput)
                    {
                        xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                                        "failed to serialize Anthropic tool input");
                        bOk = false;
                        break;
                    }
                    tInput.Data = sInput;
                }
                if (!xllm__assemble_tool(pCall, iTool, xllm__json_text(pBlock, "id"),
                                         xllm__json_text(pBlock, "name"), tInput))
                {
                    xrtFree(sInput);
                    bOk = false;
                    break;
                }
                xrtFree(sInput);
                if (!xllm__assemble_block_mark_tool(pCall, iTool))
                {
                    bOk = false;
                    break;
                }
            }
        }
    }
    if (bOk)
    {
        xstrview tStop = xllm__json_text(pRoot, "stop_reason");
        if (tStop.Data && !xllm__assemble_finish(pCall, tStop))
        {
            bOk = false;
        }
        if (!xllm__anthropic_usage_in(pCall, xllm__json_get(pRoot, "usage")))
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

static void xllm__anthropic_fill_error(xllm_call *pCall, xstrview tBody)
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
        xstrview tType = xllm__json_text(pError, "type");
        if (!tMessage.Data)
            tMessage = xllm__json_text(pRoot, "message");
        if (tMessage.Data)
            xllm__copy_view(pCall->tError.sProviderMessage, sizeof(pCall->tError.sProviderMessage),
                            tMessage);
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

static bool xllm__anthropic_is_retryable(const xllm_error *pError)
{
    return pError && strcmp(pError->sProviderType, "overloaded_error") == 0;
}

static const xllm_dialect_ops XLLM_ANTHROPIC_DIALECT = {"anthropic",
                                                        "/v1/messages",
                                                        xllm__anthropic_build_auth,
                                                        xllm__anthropic_build_request,
                                                        NULL,
                                                        xllm__anthropic_decode_sse,
                                                        xllm__anthropic_decode_json,
                                                        xllm__anthropic_fill_error,
                                                        xllm__anthropic_is_retryable};

const xllm_dialect_ops *xllm__dialect_anthropic(void) { return &XLLM_ANTHROPIC_DIALECT; }
