#include "../internal/xllm_internal.h"

/* Chat Completions dialect, including the GLM tweak set. Serialization
 * flags are resolved once per request from the provider and the active
 * model profile; the decoders map wire chunks into the unified events. */

typedef struct xllm_completions_dialect
{
    bool bScoped;
    bool bReasoningContentField;  /* assistant history carries reasoning_content */
    bool bThinkingObject;         /* reasoning control serializes as a thinking object */
    bool bToolStreamField;        /* tool_stream hint belongs to the wire contract */
    bool bStrictSchemaField;      /* tool schemas accept strict:true */
    bool bParallelToolCallsField; /* parallel_tool_calls belongs to the wire contract */
    bool bStreamOptionsUsage;     /* stream_options.include_usage is honored */
    bool bMaxCompletionTokens;    /* max_completion_tokens replaces max_tokens */
    bool bDeveloperRole;          /* system instructions map to the developer role */
} xllm_completions_dialect;

static xllm_completions_dialect xllm__completions_flags(const xllm_client *pClient)
{
    xllm_completions_dialect tFlags;
    memset(&tFlags, 0, sizeof(tFlags));
    tFlags.bScoped = pClient && (pClient->tModelProfile.uCapabilities & XLLM_CAP_SCOPED_HISTORY);
    if (pClient && pClient->eProvider == XLLM_PROVIDER_GLM)
    {
        tFlags.bReasoningContentField = true;
        tFlags.bThinkingObject = true;
        tFlags.bToolStreamField = true;
    }
    else
    {
        tFlags.bStrictSchemaField = true;
        tFlags.bParallelToolCallsField = true;
        tFlags.bStreamOptionsUsage = true;
        if (pClient && pClient->bHasModelProfile)
        {
            tFlags.bMaxCompletionTokens =
                (pClient->tModelProfile.uCapabilities & XLLM_CAP_MAX_COMPLETION_TOKENS) != 0u;
            tFlags.bDeveloperRole =
                (pClient->tModelProfile.uCapabilities & XLLM_CAP_DEVELOPER_ROLE) != 0u;
        }
    }
    if (pClient && (pClient->tModelProfile.uCapabilities & XLLM_CAP_REASONING_REPLAY))
        tFlags.bReasoningContentField = true;
    return tFlags;
}

/* ------------------------------------------------------------------ */
/* Request serialization                                               */
/* ------------------------------------------------------------------ */

static const char *xllm__role_name(xllm_role eRole, const xllm_completions_dialect *pFlags)
{
    switch (eRole)
    {
    case XLLM_ROLE_SYSTEM:
        return pFlags->bDeveloperRole ? "developer" : "system";
    case XLLM_ROLE_USER:
        return "user";
    case XLLM_ROLE_ASSISTANT:
        return "assistant";
    case XLLM_ROLE_TOOL:
        return "tool";
    default:
        return NULL;
    }
}

static bool xllm__json_u32(xllm_buf *pBuf, uint32_t uValue)
{
    char sValue[32];
    (void)snprintf(sValue, sizeof(sValue), "%u", (unsigned)uValue);
    return xllm__buf_append_cstr(pBuf, sValue);
}

static bool xllm__json_double(xllm_buf *pBuf, double fValue)
{
    char sValue[64];
    (void)snprintf(sValue, sizeof(sValue), "%.17g", fValue);
    return xllm__buf_append_cstr(pBuf, sValue);
}

static bool xllm__append_data_url(xllm_buf *pBuf, const xllm_part *pPart)
{
    str sEncoded = xrtBase64EncodeNew(pPart->pData, pPart->iDataSize, NULL);
    bool bOk;
    if (!sEncoded)
    {
        return false;
    }
    bOk = xllm__buf_append_cstr(pBuf, "data:") &&
          xllm__buf_append_cstr(pBuf, pPart->sMediaType ? pPart->sMediaType
                                                        : "application/octet-stream") &&
          xllm__buf_append_cstr(pBuf, ";base64,") && xllm__buf_append_cstr(pBuf, sEncoded);
    xrtFree(sEncoded);
    return bOk;
}

static const char *xllm__media_subtype(const char *sMediaType)
{
    const char *sSlash = sMediaType ? strchr(sMediaType, '/') : NULL;
    return sSlash ? sSlash + 1 : NULL;
}

/* Serialize one content part as a completions content-array element. */
static bool xllm__append_part_object(xllm_buf *pBuf, const xllm_part *pPart, xllm_error *pError)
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
            if (!xllm__buf_append_cstr(pBuf, "{\"type\":\"image_url\",\"image_url\":{\"url\":") ||
                !xllm__json_string(pBuf, pPart->sSourceUrl))
            {
                return false;
            }
        }
        else if (pPart->pData && pPart->iDataSize)
        {
            xllm_buf tUrl = {0};
            bool bUrl;
            if (!xllm__append_data_url(&tUrl, pPart))
            {
                xllm__buf_reset(&tUrl);
                return false;
            }
            bUrl = xllm__buf_append_cstr(pBuf, "{\"type\":\"image_url\",\"image_url\":{\"url\":") &&
                   xllm__json_string(pBuf, tUrl.pData ? tUrl.pData : "");
            xllm__buf_reset(&tUrl);
            if (!bUrl)
            {
                return false;
            }
        }
        else
        {
            xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "image part has neither bytes nor URL");
            return false;
        }
        if (pPart->sDetail && pPart->sDetail[0])
        {
            if (!xllm__buf_append_cstr(pBuf, ",\"detail\":") ||
                !xllm__json_string(pBuf, pPart->sDetail))
            {
                return false;
            }
        }
        return xllm__buf_append_cstr(pBuf, "}}");
    case XLLM_PART_AUDIO:
        if (!pPart->pData || !pPart->iDataSize || !pPart->sMediaType)
        {
            xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "audio part requires bytes and a media type");
            return false;
        }
        if (!xllm__buf_append_cstr(pBuf, "{\"type\":\"input_audio\",\"input_audio\":{\"data\":"))
        {
            return false;
        }
        {
            str sEncoded = xrtBase64EncodeNew(pPart->pData, pPart->iDataSize, NULL);
            bool bOk;
            if (!sEncoded)
            {
                return false;
            }
            bOk = xllm__json_string(pBuf, sEncoded);
            xrtFree(sEncoded);
            if (!bOk)
            {
                return false;
            }
        }
        if (!xllm__buf_append_cstr(pBuf, ",\"format\":") ||
            !xllm__json_string(pBuf, xllm__media_subtype(pPart->sMediaType)))
        {
            return false;
        }
        return xllm__buf_append_cstr(pBuf, "}}");
    case XLLM_PART_FILE:
        if (!pPart->pData || !pPart->iDataSize || !pPart->sMediaType)
        {
            xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "file part requires bytes and a media type");
            return false;
        }
        {
            xllm_buf tUrl = {0};
            bool bUrl;
            if (!xllm__append_data_url(&tUrl, pPart))
            {
                xllm__buf_reset(&tUrl);
                return false;
            }
            bUrl = xllm__buf_append_cstr(pBuf, "{\"type\":\"file\",\"file\":{\"filename\":") &&
                   xllm__json_string(pBuf, pPart->sMediaType) &&
                   xllm__buf_append_cstr(pBuf, ",\"file_data\":") &&
                   xllm__json_string(pBuf, tUrl.pData ? tUrl.pData : "");
            xllm__buf_reset(&tUrl);
            if (!bUrl)
            {
                return false;
            }
        }
        return xllm__buf_append_cstr(pBuf, "}}");
    case XLLM_PART_NATIVE:
        /* Spliced verbatim; callers guarantee valid JSON. */
        return xllm__buf_append_cstr(pBuf, pPart->sText ? pPart->sText : "{}");
    default:
        xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                        "message part has an unsupported kind");
        return false;
    }
}

static bool xllm__append_parts(xllm_buf *pBuf, const xllm_message *pMessage, xllm_error *pError)
{
    size_t i;
    size_t iUsable = 0u;
    bool bArray = false;
    for (i = 0u; i < pMessage->iPartCount; ++i)
    {
        xllm_part_kind eKind = pMessage->pParts[i].eKind;
        /* Reasoning uses the dialect's separate reasoning_content field. An
         * Anthropic signature is metadata, never raw JSON or visible text. */
        if (eKind == XLLM_PART_REASONING || xllm__part_is_thinking_signature(&pMessage->pParts[i]))
            continue;
        ++iUsable;
        if (eKind != XLLM_PART_TEXT && eKind != XLLM_PART_REASONING)
        {
            bArray = true;
        }
    }
    if (!iUsable)
    {
        /* Every part was dialect-irrelevant; fall back to empty text. */
        return xllm__buf_append_cstr(pBuf, "\"\"");
    }
    if (!bArray)
    {
        /* Pure text: keep the compact string shape. */
        if (!xllm__buf_append_char(pBuf, '"'))
        {
            return false;
        }
        for (i = 0u; i < pMessage->iPartCount; ++i)
        {
            const char *sText = pMessage->pParts[i].sText;
            if (pMessage->pParts[i].eKind == XLLM_PART_REASONING ||
                xllm__part_is_thinking_signature(&pMessage->pParts[i]))
                continue;
            if (!xllm__json_string_content(pBuf, sText))
                return false;
        }
        return xllm__buf_append_char(pBuf, '"');
    }
    if (!xllm__buf_append_char(pBuf, '['))
    {
        return false;
    }
    {
        bool bFirst = true;
        for (i = 0u; i < pMessage->iPartCount; ++i)
        {
            if (pMessage->pParts[i].eKind == XLLM_PART_REASONING ||
                xllm__part_is_thinking_signature(&pMessage->pParts[i]))
                continue;
            if (!bFirst && !xllm__buf_append_char(pBuf, ','))
            {
                return false;
            }
            if (!xllm__append_part_object(pBuf, &pMessage->pParts[i], pError))
            {
                return false;
            }
            bFirst = false;
        }
    }
    return xllm__buf_append_char(pBuf, ']');
}

static bool xllm__completions_calls_match(const xllm_message *msg, xvalue *calls)
{
    size_t i;
    if (!calls || xrtValueType(calls) != XVALUE_ARRAY ||
        xrtValueCount(calls) != msg->iToolCallCount) return false;
    for (i = 0; i < msg->iToolCallCount; ++i)
        if (!msg->pToolCalls[i].sId ||
            !xllm__view_is(xllm__json_text(xrtValueArrayGet(calls, i), "id"), msg->pToolCalls[i].sId))
            return false;
    return true;
}

static bool xllm__append_message(xllm_buf *pBuf, const xllm_message *pMessage,
                                 const xllm_completions_dialect *pFlags, xvalue *replay, xllm_error *pError)
{
    xvalue *calls = xllm__json_get(replay, "calls");
    const char *sRole = xllm__role_name(pMessage->eRole, pFlags);
    size_t i;
    if (!sRole)
    {
        xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT, "message has an invalid role");
        return false;
    }
    if (!xllm__buf_append_cstr(pBuf, "{\"role\":") || !xllm__json_string(pBuf, sRole))
        return false;

    if (pMessage->eRole == XLLM_ROLE_TOOL)
    {
        if (!pMessage->sToolCallId || !pMessage->sToolCallId[0])
        {
            xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "tool message is missing tool_call_id");
            return false;
        }
        if (!xllm__buf_append_cstr(pBuf, ",\"tool_call_id\":") ||
            !xllm__json_string(pBuf, pMessage->sToolCallId))
            return false;
    }

    if (calls && xllm__completions_calls_match(pMessage, calls))
    {
        xvalue *details = xllm__json_get(replay, "reasoning_details");
        if (details && xrtValueType(details) == XVALUE_ARRAY &&
            (!xllm__buf_append_cstr(pBuf, ",\"reasoning_details\":") ||
             !xllm__write_value(pBuf, details))) return false;
    }
    else calls = NULL;

    if (pFlags->bReasoningContentField && (calls || (!pFlags->bScoped && !pMessage->sNative)) &&
        pMessage->eRole == XLLM_ROLE_ASSISTANT &&
        pMessage->sReasoningContent && pMessage->sReasoningContent[0])
    {
        if (!xllm__buf_append_cstr(pBuf, ",\"reasoning_content\":") ||
            !xllm__json_string(pBuf, pMessage->sReasoningContent))
            return false;
    }

    if (pMessage->eRole == XLLM_ROLE_ASSISTANT && pMessage->iToolCallCount > 0u)
    {
        if (!xllm__buf_append_cstr(pBuf, ",\"tool_calls\":["))
            return false;
        for (i = 0u; i < pMessage->iToolCallCount; ++i)
        {
            const xllm_tool_call *pCall = &pMessage->pToolCalls[i];
            xvalue *sig = calls ? xllm__json_get(xrtValueArrayGet(calls, i), "signature") : NULL;
            if (!pCall->sName || !pCall->sName[0])
            {
                xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                                "assistant tool call is missing its function name");
                return false;
            }
            if (i && !xllm__buf_append_char(pBuf, ','))
                return false;
            if (!xllm__buf_append_cstr(pBuf, "{\"id\":") ||
                !xllm__json_string(pBuf, pCall->sId ? pCall->sId : "") ||
                !xllm__buf_append_cstr(pBuf, ",\"type\":\"function\",\"function\":{\"name\":") ||
                !xllm__json_string(pBuf, pCall->sName) ||
                !xllm__buf_append_cstr(pBuf, ",\"arguments\":") ||
                !xllm__json_string(pBuf, pCall->sArgumentsJson ? pCall->sArgumentsJson : "{}") ||
                !xllm__buf_append_char(pBuf, '}'))
                return false;
            if (sig && xrtValueType(sig) == XVALUE_STRING &&
                (!xllm__buf_append_cstr(pBuf, ",\"extra_content\":{\"google\":{\"thought_signature\":") ||
                 !xllm__write_value(pBuf, sig) || !xllm__buf_append_cstr(pBuf, "}}"))) return false;
            if (!xllm__buf_append_char(pBuf, '}')) return false;
        }
        if (!xllm__buf_append_char(pBuf, ']'))
            return false;
    }

    if (pMessage->iPartCount > 0u)
    {
        if (!xllm__buf_append_cstr(pBuf, ",\"content\":") ||
            !xllm__append_parts(pBuf, pMessage, pError))
            return false;
    }
    else if (pMessage->sContent || pMessage->eRole != XLLM_ROLE_ASSISTANT ||
             pMessage->iToolCallCount == 0u)
    {
        if (!xllm__buf_append_cstr(pBuf, ",\"content\":") ||
            !xllm__json_string(pBuf, pMessage->sContent ? pMessage->sContent : ""))
            return false;
    }
    else if (!xllm__buf_append_cstr(pBuf, ",\"content\":null"))
    {
        return false;
    }
    return xllm__buf_append_char(pBuf, '}');
}

static bool xllm__append_tools(xllm_buf *pBuf, const xllm_completions_dialect *pFlags,
                               const xllm_request *pRequest, xllm_error *pError)
{
    size_t i;
    if (!xllm__buf_append_cstr(pBuf, ",\"tools\":["))
        return false;
    for (i = 0u; i < pRequest->iToolCount; ++i)
    {
        const xllm_tool *pTool = &pRequest->pTools[i];
        const char *sSchema = pTool->sParametersJson ? pTool->sParametersJson
                                                     : "{\"type\":\"object\",\"properties\":{}}";
        bool strict;
        if (!xllm__tool_mode(pTool, sSchema, pFlags->bStrictSchemaField,
                             pRequest->bRequireStrictTools, &strict, pError))
            return false;
        if (i && !xllm__buf_append_char(pBuf, ','))
            return false;
        if (!xllm__buf_append_cstr(pBuf, "{\"type\":\"function\",\"function\":{\"name\":") ||
            !xllm__json_string(pBuf, pTool->sName) ||
            !xllm__buf_append_cstr(pBuf, ",\"description\":") ||
            !xllm__json_string(pBuf, pTool->sDescription ? pTool->sDescription : "") ||
            !xllm__buf_append_cstr(pBuf, ",\"parameters\":") ||
            !xllm__buf_append_cstr(pBuf, sSchema))
            return false;
        if (pTool->bStrict && pFlags->bStrictSchemaField &&
            !xllm__buf_append_cstr(pBuf, strict ? ",\"strict\":true" : ",\"strict\":false"))
            return false;
        if (!xllm__buf_append_cstr(pBuf, "}}"))
            return false;
    }
    if (!xllm__buf_append_char(pBuf, ']'))
        return false;

    if (!xllm__buf_append_cstr(pBuf, ",\"tool_choice\":"))
        return false;
    switch (pRequest->eToolChoice)
    {
    case XLLM_TOOL_CHOICE_AUTO:
        if (!xllm__json_string(pBuf, "auto"))
            return false;
        break;
    case XLLM_TOOL_CHOICE_NONE:
        if (!xllm__json_string(pBuf, "none"))
            return false;
        break;
    case XLLM_TOOL_CHOICE_REQUIRED:
        if (!xllm__json_string(pBuf, "required"))
            return false;
        break;
    case XLLM_TOOL_CHOICE_NAMED:
        if (!pRequest->sNamedTool || !pRequest->sNamedTool[0])
        {
            xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "named tool choice is missing a tool name");
            return false;
        }
        if (!xllm__buf_append_cstr(pBuf, "{\"type\":\"function\",\"function\":{\"name\":") ||
            !xllm__json_string(pBuf, pRequest->sNamedTool) || !xllm__buf_append_cstr(pBuf, "}}"))
            return false;
        break;
    default:
        xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT, "invalid tool choice");
        return false;
    }
    if (pFlags->bToolStreamField)
    {
        return xllm__buf_append_cstr(pBuf, ",\"tool_stream\":true");
    }
    if (!pFlags->bParallelToolCallsField)
    {
        return true;
    }
    return xllm__buf_append_cstr(pBuf, pRequest->bParallelToolCalls
                                           ? ",\"parallel_tool_calls\":true"
                                           : ",\"parallel_tool_calls\":false");
}

static char *xllm__completions_build_request_cached(xllm_client *pClient,
                                                    const xllm_request *pRequest, xllm_buf *pInner,
                                                    size_t iPrefixCount, xllm_error *pError);

static char *xllm__completions_build_request(xllm_client *pClient, const xllm_request *pRequest,
                                             xllm_error *pError)
{
    xllm_buf tInner = {0};
    char *sResult = xllm__completions_build_request_cached(pClient, pRequest, &tInner, 0u, pError);
    xllm__free(tInner.pData); /* the classic path does not keep the accumulator */
    return sResult;
}

/* Incremental core: appends messages [iPrefixCount..N) into pInner (which
 * already holds the cached prefix bytes for earlier messages) and assembles
 * the full body around it. Per-message serialization here is stateless, so
 * any message boundary is a valid prefix cut. */
static char *xllm__completions_build_request_cached(xllm_client *pClient,
                                                    const xllm_request *pRequest, xllm_buf *pInner,
                                                    size_t iPrefixCount, xllm_error *pError)
{
    xllm_buf tBody = {0};
    xllm_completions_dialect tFlags;
    char scope[65] = {0};
    const char *sModel;
    const char *sEffort;
    const char *sMaxTokensField;
    uint32_t uMaxTokens;
    size_t i;
    char *sResult = NULL;
    tFlags = xllm__completions_flags(pClient);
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
    if (iPrefixCount > pRequest->iMessageCount)
    {
        xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                        "prefix count exceeds the message count");
        return NULL;
    }
    if (pRequest->sExtraBodyJson && pRequest->sExtraBodyJson[0] &&
        !xrtJsonValid((xstrview){pRequest->sExtraBodyJson, strlen(pRequest->sExtraBodyJson)}))
    {
        xllm__error_set(pError, XLLM_ERROR_INVALID_ARGUMENT,
                        "extra body JSON is not a valid JSON object");
        return NULL;
    }
    /* 1. Serialize the delta into the accumulator (prefix bytes ride along). */
    for (i = iPrefixCount; i < pRequest->iMessageCount; ++i)
    {
        if (pInner->iLen && !xllm__buf_append_char(pInner, ','))
            goto oom;
        const xllm_message *msg = &pRequest->pMessages[i];
        xvalue *replay = NULL;
        bool ok;
        if (msg->sNative && !scope[0]) (void)xllm__replay_scope(pClient, sModel, pRequest->sReplayIdentity, scope);
        ok = xllm__replay_read(msg, XLLM_COMPLETIONS_REPLAY_PREFIX, scope, &replay) &&
             xllm__append_message(pInner, msg, &tFlags, replay, pError);
        xrtValueRelease(replay);
        if (!ok) goto fail;
    }
    /* 2. Assemble the body: header + accumulator + footer. */
    if (!xllm__buf_append_cstr(&tBody, "{\"model\":") || !xllm__json_string(&tBody, sModel) ||
        !xllm__buf_append_cstr(&tBody, ",\"messages\":[") ||
        !xllm__buf_append(&tBody, pInner->pData, pInner->iLen) ||
        !xllm__buf_append_char(&tBody, ']'))
        goto oom;
    /* Wire alignment (pi behavior): never persist this exchange server-side.
     * store governs data retention, not prompt caching. A caller-provided
     * extraBody "store" key wins to avoid duplicate keys in the merge. */
    if (!pRequest->sExtraBodyJson || strstr(pRequest->sExtraBodyJson, "\"store\"") == NULL)
    {
        if (!xllm__buf_append_cstr(&tBody, ",\"store\":false"))
            goto oom;
    }

    uMaxTokens =
        pRequest->bOmitOutputLimit ? 0u :
        (pRequest->uMaxOutputTokens ? pRequest->uMaxOutputTokens : pClient->uMaxOutputTokens);
    sMaxTokensField =
        tFlags.bMaxCompletionTokens ? ",\"max_completion_tokens\":" : ",\"max_tokens\":";
    if (uMaxTokens &&
        (!xllm__buf_append_cstr(&tBody, sMaxTokensField) || !xllm__json_u32(&tBody, uMaxTokens)))
        goto oom;
    if (pRequest->bHasTemperature)
    {
        if (!xllm__buf_append_cstr(&tBody, ",\"temperature\":") ||
            !xllm__json_double(&tBody, pRequest->fTemperature))
            goto oom;
    }
    if (pRequest->bHasTopP)
    {
        if (!xllm__buf_append_cstr(&tBody, ",\"top_p\":") ||
            !xllm__json_double(&tBody, pRequest->fTopP))
            goto oom;
    }
    if (pRequest->sStop && pRequest->sStop[0])
    {
        if (!xllm__buf_append_cstr(&tBody, ",\"stop\":") ||
            !xllm__json_string(&tBody, pRequest->sStop))
            goto oom;
    }
    if (pRequest->eJsonMode == XLLM_JSON_OBJECT)
    {
        if (!xllm__buf_append_cstr(&tBody, ",\"response_format\":{\"type\":\"json_object\"}"))
            goto oom;
    }

    sEffort = xllm__effort(pClient, pRequest);
    if (sEffort)
    {
        if (tFlags.bThinkingObject)
        {
            if (!xllm__buf_append_cstr(
                    &tBody, !strcmp(sEffort, "none") ? ",\"thinking\":{\"type\":\"disabled\"}"
                        : ",\"thinking\":{\"type\":\"enabled\",\"clear_thinking\":false}"))
                goto oom;
            if ((pClient->tModelProfile.uCapabilities & XLLM_CAP_GLM_REASONING_EFFORT) &&
                strcmp(sEffort, "none") &&
                (!xllm__buf_append_cstr(&tBody, ",\"reasoning_effort\":") ||
                 !xllm__json_string(&tBody, sEffort)))
                goto oom;
        }
        else
        {
            if (!xllm__buf_append_cstr(&tBody, ",\"reasoning_effort\":") ||
                !xllm__json_string(&tBody, sEffort))
                goto oom;
        }
    }
    if (pRequest->iToolCount > 0u && !xllm__append_tools(&tBody, &tFlags, pRequest, pError))
        goto fail;
    if (pRequest->sExtraBodyJson && pRequest->sExtraBodyJson[0])
    {
        /* Shallow-merge a caller-supplied JSON object before closing. */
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
    if (!pRequest->bStream)
    {
        if (!xllm__buf_append_char(&tBody, '}'))
            goto oom;
    }
    else if (!tFlags.bStreamOptionsUsage)
    {
        if (!xllm__buf_append_cstr(&tBody, ",\"stream\":true}"))
            goto oom;
    }
    else if (!xllm__buf_append_cstr(
                 &tBody, ",\"stream\":true,\"stream_options\":{\"include_usage\":true}}"))
    {
        goto oom;
    }
    sResult = xllm__buf_detach(&tBody);
    if (!sResult)
        goto oom;
    return sResult;

oom:
    xllm__error_set(pError, XLLM_ERROR_OUT_OF_MEMORY, "failed to build request JSON");
fail:
    if ( pError && pError->eCode == XLLM_ERROR_NONE ) {
        xllm__error_set(pError, XLLM_ERROR_OUT_OF_MEMORY, "failed to build request JSON");
    }
    xllm__buf_reset(&tBody);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Response decoding                                                   */
/* ------------------------------------------------------------------ */

static size_t xllm__completions_build_auth(const xllm_client *pClient, xllm_auth_header *pOut,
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

static void xllm__completions_fill_usage(xllm_usage *pUsage, xvalue *pUsageObject)
{
    xvalue *pPromptDetails;
    xvalue *pCompletionDetails;
    if (!pUsageObject || xrtValueType(pUsageObject) != XVALUE_OBJECT)
    {
        return;
    }
    pUsage->uInputTokens = xllm__usage_read(pUsage, XLLM_USAGE_INPUT, pUsageObject, "prompt_tokens");
    pUsage->uOutputTokens = xllm__usage_read(pUsage, XLLM_USAGE_OUTPUT, pUsageObject, "completion_tokens");
    pUsage->uTotalTokens = xllm__usage_read(pUsage, XLLM_USAGE_TOTAL, pUsageObject, "total_tokens");
    pPromptDetails = xllm__json_get(pUsageObject, "prompt_tokens_details");
    pCompletionDetails = xllm__json_get(pUsageObject, "completion_tokens_details");
    pUsage->uCachedInputTokens = xllm__usage_read(pUsage, XLLM_USAGE_CACHE_READ, pPromptDetails, "cached_tokens");
    if (!(pUsage->uReported & XLLM_USAGE_CACHE_READ))
        pUsage->uCachedInputTokens = xllm__usage_read(pUsage, XLLM_USAGE_CACHE_READ, pUsageObject, "prompt_cache_hit_tokens");
    pUsage->uReasoningTokens = xllm__usage_read(pUsage, XLLM_USAGE_REASONING, pCompletionDetails, "reasoning_tokens");
    if (!(pUsage->uReported & XLLM_USAGE_REASONING))
        pUsage->uReasoningTokens = xllm__usage_read(pUsage, XLLM_USAGE_REASONING, pUsageObject, "reasoning_tokens");
}

static void xllm__completions_fill_provider_error(xllm_call *pCall, xvalue *pRoot)
{
    xvalue *pError = xllm__json_get(pRoot, "error");
    xvalue *pCode = xllm__json_get(pError, "code");
    xstrview tMessage = xllm__json_text(pError, "message");
    xstrview tCode = xllm__json_text(pError, "code");
    xstrview tType = xllm__json_text(pError, "type");
    int64 iCode = 0;
    if (!tMessage.Data)
        tMessage = xllm__json_text(pRoot, "message");
    if (!tCode.Data)
    {
        if (!pCode)
            pCode = xllm__json_get(pRoot, "code");
        tCode = xllm__json_text(pRoot, "code");
    }
    if (!tType.Data)
        tType = xllm__json_text(pRoot, "type");
    if (tMessage.Data)
        xllm__copy_view(pCall->tError.sProviderMessage, sizeof(pCall->tError.sProviderMessage),
                        tMessage);
    if (tType.Data)
        xllm__copy_view(pCall->tError.sProviderType, sizeof(pCall->tError.sProviderType), tType);
    if (tCode.Data)
    {
        xllm__copy_view(pCall->tError.sProviderCode, sizeof(pCall->tError.sProviderCode), tCode);
    }
    else if (pCode && xrtValueGetInt(pCode, &iCode))
    {
        (void)snprintf(pCall->tError.sProviderCode, sizeof(pCall->tError.sProviderCode), "%lld",
                       (long long)iCode);
    }
    if (!pCall->tError.sMessage[0])
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_UPSTREAM, "provider returned an error");
    }
}

static void xllm__completions_fill_error_body(xllm_call *pCall, xstrview tBody)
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
    xllm__completions_fill_provider_error(pCall, pRoot);
    xrtValueRelease(pRoot);
}

/* A tool signature can arrive after the function arguments or before the ID
 * is complete. Collect it by stream slot, then bind it to the accepted ID. */
static bool xllm__google_signature(xllm_call *call, size_t index, xvalue *tool)
{
    xvalue *google = xllm__json_get(xllm__json_get(tool, "extra_content"), "google");
    xstrview sig = xllm__json_text(google, "thought_signature");
    xstrview prev;
    char key[32];
    if (!sig.Size) return true;
    if (!call->pGoogleSignatures && !(call->pGoogleSignatures = xrtValueObject())) return false;
    snprintf(key, sizeof(key), "%llu", (unsigned long long)index);
    prev = xllm__json_text(call->pGoogleSignatures, key);
    if (prev.Size == sig.Size && !memcmp(prev.Data, sig.Data, sig.Size)) return true;
    if (!prev.Size) return xrtValueObjectSet(call->pGoogleSignatures, xrtStrView(key),
                                             xllm__json_get(google, "thought_signature"));
    return xrtValueObjectSetNew(call->pGoogleSignatures, xrtStrView(key),
                                xrtValueStringConcat(prev, sig));
}

/* An index identifies a stream block, not its array position. Keep first-seen
 * order, unindexed blocks and unknown fields intact. Never coalesce a complete
 * non-streaming list, even if a gateway repeats indexes. */
static bool xllm__same_detail(xvalue *a, xvalue *b)
{
    int64 left, right;
    xstrview ida = xllm__json_text(a, "id"), idb = xllm__json_text(b, "id");
    xstrview ta = xllm__json_text(a, "type"), tb = xllm__json_text(b, "type");
    if (ta.Size && tb.Size && (ta.Size != tb.Size || memcmp(ta.Data, tb.Data, ta.Size))) return false;
    if (ida.Size && idb.Size && (ida.Size != idb.Size || memcmp(ida.Data, idb.Data, ida.Size))) return false;
    if (xrtValueGetInt(xllm__json_get(a, "index"), &left) &&
        xrtValueGetInt(xllm__json_get(b, "index"), &right)) return left == right;
    return ida.Size && idb.Size;
}

/* Do not recopy all previous reasoning text on every token. The first
 * fragment stays in its object until a second one arrives. */
static bool xllm__detail_append(xllm_call *call, size_t index, const char *field,
                                xstrview first, xstrview next)
{
    xllm_detail_buffer *buf = call->pDetailBuffers;
    while (buf && (buf->iDetail != index || buf->sField != field)) buf = buf->pNext;
    if (!buf)
    {
        buf = (xllm_detail_buffer *)xllm__calloc(1u, sizeof(*buf));
        if (!buf) return false;
        buf->pNext = call->pDetailBuffers;
        call->pDetailBuffers = buf;
        buf->iDetail = index;
        buf->sField = field;
        if (!xllm__buf_append(&buf->tBytes, first.Data, first.Size)) return false;
    }
    if (!strcmp(field, "signature") && buf->tBytes.iLen == next.Size &&
        (!next.Size || !memcmp(buf->tBytes.pData, next.Data, next.Size))) return true;
    return xllm__buf_append(&buf->tBytes, next.Data, next.Size);
}

static bool xllm__merge_detail(xllm_call *call, size_t index, xvalue *src)
{
    static const char *const fields[] = {"text", "summary", "data", "signature", NULL};
    xvalue *dst = xrtValueArrayEdit(call->pReasoningDetails, index);
    size_t i;
    if (!dst) return false;
    for (i = 0; i < xrtValueCount(src); ++i)
    {
        xstrview key, prev, next;
        xvalue *value = xrtValueObjectAt(src, i, &key);
        xvalue *old = xrtValueObjectGet(dst, key);
        size_t j = 0;
        if (old && xrtValueType(value) == XVALUE_NULL) continue;
        while (fields[j] && !xllm__view_is(key, fields[j])) ++j;
        if (fields[j] && old && xrtValueGetString(old, &prev) && xrtValueGetString(value, &next))
        {
            if (!xllm__detail_append(call, index, fields[j], prev, next)) return false;
        }
        else if (!xrtValueObjectSet(dst, key, value)) return false;
    }
    return true;
}

static bool xllm__reasoning_details(xllm_call *call, xvalue *details, bool stream)
{
    size_t i;
    if (!details || xrtValueType(details) != XVALUE_ARRAY || !xrtValueCount(details)) return true;
    if (!call->pReasoningDetails && !(call->pReasoningDetails = xrtValueArray())) return false;
    for (i = 0; i < xrtValueCount(details); ++i)
    {
        xvalue *item = xrtValueArrayGet(details, i);
        size_t j = xrtValueCount(call->pReasoningDetails);
        if (!item || xrtValueType(item) != XVALUE_OBJECT) continue;
        if (stream)
            while (j && !xllm__same_detail(xrtValueArrayGet(call->pReasoningDetails, j - 1), item)) --j;
        if (stream && j)
        {
            if (!xllm__merge_detail(call, j - 1, item)) return false;
        }
        else if (!xrtValueArrayAppend(call->pReasoningDetails, item)) return false;
    }
    return true;
}

bool xllm__completions_capture(xllm_call *call)
{
    xllm_response *r = call->pResponse;
    xllm_buf buf = {0};
    char scope[65];
    size_t i, kept = 0;
    xllm_detail_buffer *detail;
    if (!call->pReasoningDetails && !call->pGoogleSignatures)
    {
        for (i = 0; i < r->iBlockCount; ++i)
            if (r->pBlocks[i].eKind == XLLM_BLOCK_REASONING) break;
        if (i == r->iBlockCount) return true;
    }
    if (!xllm__replay_scope(call->pClient, call->sSelectedModel, call->sReplayIdentity, scope)) return true;
    for (detail = call->pDetailBuffers; detail; detail = detail->pNext)
    {
        xvalue *item = xrtValueArrayEdit(call->pReasoningDetails, detail->iDetail);
        xstrview text = {detail->tBytes.pData, detail->tBytes.iLen};
        if (!item || !xrtValueObjectSetNew(item, xrtStrView(detail->sField), xrtValueString(text)))
            return false;
    }
    if (!xllm__buf_append_cstr(&buf, XLLM_COMPLETIONS_REPLAY_PREFIX) ||
        !xllm__buf_append_cstr(&buf, scope) || !xllm__buf_append_cstr(&buf, "\",\"calls\":[")) goto fail;
    for (i = 0; i < r->iToolCallCount; ++i)
    {
        char key[32];
        xvalue *sig;
        if (!r->pToolCalls[i].sName) continue;
        snprintf(key, sizeof(key), "%llu", (unsigned long long)i);
        sig = xllm__json_get(call->pGoogleSignatures, key);
        if ((kept++ && !xllm__buf_append_char(&buf, ',')) ||
            !xllm__buf_append_cstr(&buf, "{\"id\":") ||
            !xllm__json_string(&buf, r->pToolCalls[i].sId)) goto fail;
        if (sig && (!xllm__buf_append_cstr(&buf, ",\"signature\":") ||
                    !xllm__write_value(&buf, sig))) goto fail;
        if (!xllm__buf_append_char(&buf, '}')) goto fail;
    }
    if (!xllm__buf_append_char(&buf, ']')) goto fail;
    if (call->pReasoningDetails &&
        (!xllm__buf_append_cstr(&buf, ",\"reasoning_details\":") ||
         !xllm__write_value(&buf, call->pReasoningDetails))) goto fail;
    if (!xllm__buf_append_char(&buf, '}')) goto fail;
    xllm__free(r->sResponsesReplay);
    r->sResponsesReplay = xllm__buf_detach(&buf);
    return r->sResponsesReplay != NULL;
fail:
    xllm__buf_reset(&buf);
    return false;
}

static bool xllm__completions_apply_choice(xllm_call *pCall, xvalue *pChoice)
{
    xvalue *pDelta = xllm__json_get(pChoice, "delta");
    bool stream = pDelta && xrtValueType(pDelta) == XVALUE_OBJECT;
    xvalue *pToolCalls;
    xstrview tContent;
    xstrview tReasoning;
    xstrview tRefusal;
    xllm_response *pResponse = xllm__assemble_ensure(pCall);
    uint32_t i;
    if (!pResponse)
    {
        return false;
    }
    if (!stream)
    {
        /* Non-streaming messages carry the same fields one level up. */
        pDelta = xllm__json_get(pChoice, "message");
    }
    if (!xllm__reasoning_details(pCall, xllm__json_get(pDelta, "reasoning_details"), stream))
        goto oom;
    tContent = xllm__json_text(pDelta, "content");
    tReasoning = xllm__json_text(pDelta, "reasoning_content");
    if (!tReasoning.Data)
        tReasoning = xllm__json_text(pDelta, "reasoning");
    if (!tReasoning.Data)
        tReasoning = xllm__json_text(pDelta, "thinking");
    tRefusal = xllm__json_text(pDelta, "refusal");
    if (tRefusal.Data && !xllm__assemble_refusal(pCall, tRefusal))
    {
        return false;
    }
    if (tContent.Size)
    {
        if (!xllm__assemble_text(pCall, XLLM_BLOCK_TEXT, tContent, NULL))
        {
            return false;
        }
    }
    if (tReasoning.Size)
    {
        if (!xllm__assemble_text(pCall, XLLM_BLOCK_REASONING, tReasoning, NULL))
        {
            return false;
        }
    }
    pToolCalls = xllm__json_get(pDelta, "tool_calls");
    if (pToolCalls && xrtValueType(pToolCalls) == XVALUE_ARRAY)
    {
        size_t uCount = xrtValueCount(pToolCalls);
        for (i = 0u; i < uCount; ++i)
        {
            xvalue *pToolCall = xrtValueArrayGet(pToolCalls, i);
            xvalue *pFunction = xllm__json_get(pToolCall, "function");
            xvalue *pIndex = xllm__json_get(pToolCall, "index");
            int64 iValue = (int64)i;
            size_t iIndex;
            if (pIndex)
                (void)xrtValueGetInt(pIndex, &iValue);
            iIndex = iValue >= 0 ? (size_t)iValue : (size_t)i;
            if (!xllm__google_signature(pCall, iIndex, pToolCall)) goto oom;
            if (!xllm__assemble_tool(pCall, iIndex, xllm__json_text(pToolCall, "id"),
                                     xllm__json_text(pFunction, "name"),
                                     xllm__json_text(pFunction, "arguments")))
            {
                return false;
            }
        }
    }
    {
        xstrview tFinish = xllm__json_text(pChoice, "finish_reason");
        if (tFinish.Data && !xllm__assemble_finish(pCall, tFinish))
        {
            return false;
        }
    }
    return true;
oom:
    xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "cannot keep reasoning metadata");
    return false;
}

static bool xllm__completions_decode_root(xllm_call *pCall, xvalue *pRoot)
{
    xvalue *pChoices;
    xstrview tId;
    xstrview tModel;
    xllm_usage tUsage;
    if (xllm__json_get(pRoot, "error"))
    {
        xllm__completions_fill_provider_error(pCall, pRoot);
        return false;
    }
    tId = xllm__json_text(pRoot, "id");
    tModel = xllm__json_text(pRoot, "model");
    if (!xllm__assemble_metadata(pCall, tId, tModel))
    {
        return false;
    }
    pChoices = xllm__json_get(pRoot, "choices");
    if (pChoices && xrtValueType(pChoices) == XVALUE_ARRAY)
    {
        size_t uCount = xrtValueCount(pChoices);
        uint32_t i;
        for (i = 0u; i < uCount; ++i)
        {
            xvalue *pChoice = xrtValueArrayGet(pChoices, i);
            xvalue *pIndex = xllm__json_get(pChoice, "index");
            int64 iIndex = 0;
            if (pIndex && xrtValueGetInt(pIndex, &iIndex) && iIndex != 0)
                continue;
            if (!xllm__completions_apply_choice(pCall, pChoice))
            {
                return false;
            }
            break;
        }
    }
    memset(&tUsage, 0, sizeof(tUsage));
    xllm__completions_fill_usage(&tUsage, xllm__json_get(pRoot, "usage"));
    if (tUsage.uReported)
    {
        if (!xllm__assemble_usage(pCall, &tUsage))
        {
            return false;
        }
    }
    pCall->bSawEvent = true;
    return true;
}

static bool xllm__completions_decode_sse(xllm_call *pCall, const xllm_sse_fields *pFields)
{
    xvalue *pRoot;
    bool bOk;
    if (!pCall || !pFields)
    {
        return false;
    }
    if (pFields->tData.Size == 6u && memcmp(pFields->tData.Data, "[DONE]", 6u) == 0)
    {
        pCall->bDone = true;
        return true;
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
    if (xllm__json_get(pRoot, "error") || xllm__view_is(pFields->tEvent, "error"))
    {
        xllm__sse_provider_error(pCall, pRoot, false, "provider returned an error");
        bOk = false;
    }
    else
        bOk = xllm__completions_decode_root(pCall, pRoot);
    xrtValueRelease(pRoot);
    return bOk;
}

static bool xllm__completions_decode_json(xllm_call *pCall, xstrview tBody)
{
    xvalue *pRoot;
    bool bOk;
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
    bOk = xllm__completions_decode_root(pCall, pRoot);
    xrtValueRelease(pRoot);
    return bOk;
}

static const xllm_dialect_ops XLLM_COMPLETIONS_DIALECT = {"completions",
                                                          "/chat/completions",
                                                          xllm__completions_build_auth,
                                                          xllm__completions_build_request,
                                                          xllm__completions_build_request_cached,
                                                          xllm__completions_decode_sse,
                                                          xllm__completions_decode_json,
                                                          xllm__completions_fill_error_body};

const xllm_dialect_ops *xllm__dialect_completions(void) { return &XLLM_COMPLETIONS_DIALECT; }
