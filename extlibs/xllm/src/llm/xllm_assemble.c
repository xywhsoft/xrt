#include "../internal/xllm_internal.h"

/* Response assembly: dialect decoders push normalized deltas and complete
 * values into the response under construction. Appends are length-tracked
 * (no tail rescans), blocks record arrival order, and finalize joins the
 * convenience text fields in one pass. */

static xllm_finish xllm__finish_from_reason(const char *sRaw, bool bHasToolCalls);

xvalue *xllm__json_get(xvalue *pObject, const char *sKey)
{
    xvalue *pValue = (pObject && xrtValueType(pObject) == XVALUE_OBJECT)
                         ? xrtValueObjectGet(pObject, (xstrview){sKey, strlen(sKey)})
                         : NULL;
    return (pValue && xrtValueType(pValue) != XVALUE_NULL) ? pValue : NULL;
}

xstrview xllm__json_text(xvalue *pObject, const char *sKey)
{
    xvalue *pValue = xllm__json_get(pObject, sKey);
    xstrview tText = {0};
    if (pValue)
        (void)xrtValueGetString(pValue, &tText);
    return tText;
}

uint64_t xllm__json_u64(xvalue *pObject, const char *sKey)
{
    xvalue *pValue = xllm__json_get(pObject, sKey);
    int64 iValue = 0;
    if (!pValue || !xrtValueGetInt(pValue, &iValue) || iValue < 0)
        return 0u;
    return (uint64_t)iValue;
}

uint64_t xllm__usage_read(xllm_usage *usage, xllm_usage_field field,
                          xvalue *object, const char *key)
{
    int64 value;
    xvalue *item = xllm__json_get(object, key);
    if (!item || xrtValueType(item) != XVALUE_INT || !xrtValueGetInt(item, &value) || value < 0)
        return 0u;
    usage->uReported |= (uint32_t)field;
    return (uint64_t)value;
}

static bool xllm__nonblank_delta(const char *bytes, size_t len)
{
    for (size_t i = 0; bytes && i < len; ++i)
        if ((unsigned char)bytes[i] > 32u) return true;
    return false;
}

static bool xllm__stream_progress(const xllm_event *event)
{
    if (event->eKind == XLLM_EVENT_TEXT_DELTA || event->eKind == XLLM_EVENT_REASONING_DELTA)
        return xllm__nonblank_delta(event->as.tText.sData, event->as.tText.iLen);
    if (event->eKind != XLLM_EVENT_TOOL_CALL_DELTA) return false;
    const char *name = event->as.tToolCall.sNameDelta;
    const char *args = event->as.tToolCall.sArgumentsDelta;
    return (name && xllm__nonblank_delta(name, strlen(name))) ||
           (args && xllm__nonblank_delta(args, strlen(args)));
}

bool xllm__emit(xllm_call *pCall, const xllm_event *pEvent)
{
    if (!pCall || !pEvent) return true;
    /* Renew independently of observers. SSE framing, pings, empty deltas and
     * usage cannot keep a stalled stream alive or resurrect a timed-out call. */
    if (pCall->bSse && !pCall->bDeferParse && pCall->pClient &&
        xllm__stream_progress(pEvent))
    {
        uint64_t now = xllmClockUs();
        uint64_t old = xrtAtomic64Load(&pCall->ProgressDeadline, XMEMORY_ACQUIRE);
        if (now < old) {
            pCall->uLastProgressMs = now / UINT64_C(1000);
            pCall->eLastProgress = pEvent->eKind == XLLM_EVENT_TEXT_DELTA ? XLLM_PROGRESS_TEXT :
                pEvent->eKind == XLLM_EVENT_REASONING_DELTA ? XLLM_PROGRESS_REASONING : XLLM_PROGRESS_TOOL;
        }
        if (pCall->pClient->uTimeoutMs && now < old && old < pCall->uScopeDeadline)
        {
            uint64_t window = (uint64_t)pCall->pClient->uTimeoutMs * UINT64_C(1000);
            uint64_t next = window < pCall->uScopeDeadline - now ? now + window : pCall->uScopeDeadline;
            if (next > old) xrtAtomic64Store(&pCall->ProgressDeadline, next, XMEMORY_RELEASE);
        }
    }
    if (!pCall->tCallbacks.OnEvent)
    {
        return true;
    }
    if (pCall->tCallbacks.OnEvent(pCall->tCallbacks.pUserData, pEvent))
    {
        return true;
    }
    pCall->bCallbackCancelled = true;
    xllm__error_set(&pCall->tError, XLLM_ERROR_CANCELLED,
                    "stream callback cancelled the model call");
    return false;
}

/* Append provider-native metadata (e.g. an Anthropic thinking signature)
 * to the most recent block of the given kind. */
bool xllm__assemble_native(xllm_call *pCall, xllm_block_kind eKind, xstrview tNative)
{
    xllm_response *pResponse = xllm__assemble_ensure(pCall);
    size_t i;
    size_t iLen;
    char *pNew;
    if (!pResponse || !tNative.Data || !tNative.Size)
    {
        return true;
    }
    for (i = pResponse->iBlockCount; i > 0u; --i)
    {
        if (pResponse->pBlocks[i - 1u].eKind == eKind)
        {
            break;
        }
    }
    if (!i)
    {
        return true;
    }
    --i;
    iLen = pResponse->pBlocks[i].sNative ? strlen(pResponse->pBlocks[i].sNative) : 0u;
    if (iLen == SIZE_MAX || tNative.Size > SIZE_MAX - iLen - 1u)
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                        "failed to append block metadata");
        return false;
    }
    pNew = (char *)xllm__realloc(pResponse->pBlocks[i].sNative, iLen + tNative.Size + 1u);
    if (!pNew)
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                        "failed to append block metadata");
        return false;
    }
    memcpy(pNew + iLen, tNative.Data, tNative.Size);
    pNew[iLen + tNative.Size] = 0;
    pResponse->pBlocks[i].sNative = pNew;
    return true;
}

void xllm__assemble_first_token(xllm_call *pCall)
{
    if (pCall && !pCall->tHttpDiagnostics.uFirstTokenMs)
    {
        pCall->tHttpDiagnostics.uFirstTokenMs = xllmClockUs() / UINT64_C(1000);
    }
}

/* Record a TOOL_CALL block in arrival order; finalize leaves these alone. */
bool xllm__assemble_block_mark_tool(xllm_call *pCall, size_t iToolIndex)
{
    xllm_response *pResponse = xllm__assemble_ensure(pCall);
    xllm_block *pNew;
    xllm_block_state *pStateNew;
    xllm_event tEvent;
    if (!pResponse)
    {
        return false;
    }
    if (pResponse->iBlockCount == SIZE_MAX ||
        pResponse->iBlockCount + 1u > SIZE_MAX / sizeof(*pNew) ||
        pResponse->iBlockCount + 1u > SIZE_MAX / sizeof(*pStateNew))
    {
        goto oom;
    }
    pNew = (xllm_block *)xllm__realloc(pResponse->pBlocks,
                                       sizeof(*pNew) * (pResponse->iBlockCount + 1u));
    if (!pNew)
    {
        goto oom;
    }
    pResponse->pBlocks = pNew;
    pStateNew = (xllm_block_state *)xllm__realloc(
        pCall->pBlockState, sizeof(*pStateNew) * (pResponse->iBlockCount + 1u));
    if (!pStateNew)
    {
        goto oom;
    }
    pCall->pBlockState = pStateNew;
    memset(&pResponse->pBlocks[pResponse->iBlockCount], 0, sizeof(xllm_block));
    pCall->pBlockState[pResponse->iBlockCount].iTextLen = 0u;
    pResponse->pBlocks[pResponse->iBlockCount].eKind = XLLM_BLOCK_TOOL_CALL;
    pResponse->pBlocks[pResponse->iBlockCount].iToolIndex = iToolIndex;
    ++pResponse->iBlockCount;
    memset(&tEvent, 0, sizeof(tEvent));
    tEvent.eKind = XLLM_EVENT_BLOCK_META;
    tEvent.as.tBlockMeta.iBlock = pResponse->iBlockCount - 1u;
    tEvent.as.tBlockMeta.eKind = XLLM_BLOCK_TOOL_CALL;
    tEvent.as.tBlockMeta.bEnd = false;
    return xllm__emit(pCall, &tEvent);
oom:
    xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "failed to append response block");
    return false;
}

/* Wire block index -> tool index mapping (value is tool index + 1). */
static bool xllm__block_map_reserve(xllm_call *pCall, size_t iWireIndex)
{
    size_t *pNew;
    size_t iCap;
    if (iWireIndex >= pCall->iBlockMapCap)
    {
        iCap = pCall->iBlockMapCap ? pCall->iBlockMapCap : 8u;
        while (iCap <= iWireIndex)
        {
            if (iCap > SIZE_MAX / 2u)
            {
                goto oom;
            }
            iCap *= 2u;
        }
        if (iCap > SIZE_MAX / sizeof(*pNew))
        {
            goto oom;
        }
        pNew = (size_t *)xllm__realloc(pCall->pBlockMap, sizeof(*pNew) * iCap);
        if (!pNew)
        {
            goto oom;
        }
        memset(pNew + pCall->iBlockMapCap, 0, sizeof(*pNew) * (iCap - pCall->iBlockMapCap));
        pCall->pBlockMap = pNew;
        pCall->iBlockMapCap = iCap;
    }
    return true;
oom:
    xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "failed to grow provider block map");
    return false;
}

size_t xllm__assemble_map_block_tool(xllm_call *pCall, size_t iWireIndex)
{
    if (!pCall || iWireIndex >= pCall->iBlockMapCap)
    {
        return 0u;
    }
    return pCall->pBlockMap[iWireIndex];
}

bool xllm__assemble_set_block_tool(xllm_call *pCall, size_t iWireIndex, size_t iToolIndex)
{
    if (!pCall)
    {
        return false;
    }
    if (iToolIndex == SIZE_MAX)
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                        "provider tool index exceeds addressable capacity");
        return false;
    }
    if (!xllm__block_map_reserve(pCall, iWireIndex))
    {
        return false;
    }
    pCall->pBlockMap[iWireIndex] = iToolIndex + 1u;
    return true;
}

size_t xllm__assemble_find_item_tool(xllm_call *pCall, const char *sItemId)
{
    size_t i;
    if (!pCall || !sItemId)
    {
        return (size_t)-1;
    }
    for (i = 0u; i < pCall->iItemCount; ++i)
    {
        if (strcmp(pCall->pItemMap[i].sId, sItemId) == 0)
        {
            return pCall->pItemMap[i].iTool;
        }
    }
    return (size_t)-1;
}

size_t xllm__assemble_add_item_tool(xllm_call *pCall, const char *sItemId, xstrview tId,
                                    xstrview tName)
{
    xllm_response *pResponse = xllm__assemble_ensure(pCall);
    struct xllm_item_map *pNew;
    size_t iCap;
    size_t iTool;
    if (!pResponse)
    {
        return (size_t)-1;
    }
    if (!sItemId || strlen(sItemId) >= sizeof(pCall->pItemMap[0].sId))
    {
        return (size_t)-1;
    }
    if (pCall->iItemCount == pCall->iItemCap)
    {
        if (pCall->iItemCap > SIZE_MAX / 2u)
        {
            goto oom;
        }
        iCap = pCall->iItemCap ? pCall->iItemCap * 2u : 8u;
        if (iCap > SIZE_MAX / sizeof(*pNew))
        {
            goto oom;
        }
        pNew = (struct xllm_item_map *)xllm__realloc(pCall->pItemMap, sizeof(*pNew) * iCap);
        if (!pNew)
        {
            goto oom;
        }
        pCall->pItemMap = pNew;
        pCall->iItemCap = iCap;
    }
    iTool = pResponse->iToolCallCount;
    if (!xllm__assemble_tool(pCall, iTool, tId, tName, (xstrview){0}))
    {
        return (size_t)-1;
    }
    strcpy(pCall->pItemMap[pCall->iItemCount].sId, sItemId);
    pCall->pItemMap[pCall->iItemCount].iTool = iTool;
    ++pCall->iItemCount;
    return iTool;
oom:
    xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "failed to grow provider item map");
    return (size_t)-1;
}

xllm_response *xllm__assemble_ensure(xllm_call *pCall)
{
    if (!pCall)
    {
        return NULL;
    }
    if (!pCall->pResponse)
    {
        pCall->pResponse = (xllm_response *)xllm__calloc(1u, sizeof(*pCall->pResponse));
        if (!pCall->pResponse)
        {
            xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                            "failed to allocate model response");
            return NULL;
        }
        pCall->pResponse->uHttpStatus = pCall->uHttpStatus;
        if (pCall->sRequestId[0])
        {
            pCall->pResponse->sRequestId = xllm__strdup(pCall->sRequestId);
            if (!pCall->pResponse->sRequestId)
            {
                xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                                "failed to allocate request id");
                return NULL;
            }
        }
    }
    return pCall->pResponse;
}

bool xllm__assemble_metadata(xllm_call *pCall, xstrview tId, xstrview tModel)
{
    xllm_response *pResponse = xllm__assemble_ensure(pCall);
    char *sId = NULL;
    char *sModel = NULL;
    if (!pResponse)
    {
        return false;
    }
    if (tId.Data && !pResponse->sId)
    {
        if (tId.Size == SIZE_MAX)
        {
            goto oom;
        }
        sId = (char *)xllm__malloc(tId.Size + 1u);
        if (!sId)
        {
            goto oom;
        }
        memcpy(sId, tId.Data, tId.Size);
        sId[tId.Size] = 0;
    }
    if (tModel.Data && !pResponse->sModel)
    {
        if (tModel.Size == SIZE_MAX)
        {
            goto oom;
        }
        sModel = (char *)xllm__malloc(tModel.Size + 1u);
        if (!sModel)
        {
            goto oom;
        }
        memcpy(sModel, tModel.Data, tModel.Size);
        sModel[tModel.Size] = 0;
    }
    if (sId)
    {
        pResponse->sId = sId;
    }
    if (sModel)
    {
        pResponse->sModel = sModel;
    }
    return true;
oom:
    xllm__free(sId);
    xllm__free(sModel);
    xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                    "failed to copy provider response metadata");
    return false;
}

bool xllm__assemble_block_open(xllm_call *pCall, xllm_block_kind eKind, size_t *piBlock)
{
    xllm_response *pResponse = xllm__assemble_ensure(pCall);
    xllm_block *pNew;
    xllm_block_state *pStateNew;
    xllm_event tEvent;
    if (!pResponse)
    {
        return false;
    }
    if (pResponse->iBlockCount == SIZE_MAX ||
        pResponse->iBlockCount + 1u > SIZE_MAX / sizeof(*pNew) ||
        pResponse->iBlockCount + 1u > SIZE_MAX / sizeof(*pStateNew))
    {
        goto oom;
    }
    pNew = (xllm_block *)xllm__realloc(pResponse->pBlocks,
                                       sizeof(*pNew) * (pResponse->iBlockCount + 1u));
    if (!pNew)
        goto oom;
    pResponse->pBlocks = pNew;
    pStateNew = (xllm_block_state *)xllm__realloc(
        pCall->pBlockState, sizeof(*pStateNew) * (pResponse->iBlockCount + 1u));
    if (!pStateNew)
        goto oom;
    pCall->pBlockState = pStateNew;
    memset(&pResponse->pBlocks[pResponse->iBlockCount], 0, sizeof(xllm_block));
    pCall->pBlockState[pResponse->iBlockCount].iTextLen = 0u;
    *piBlock = pResponse->iBlockCount;
    pResponse->pBlocks[*piBlock].eKind = eKind;
    ++pResponse->iBlockCount;
    memset(&tEvent, 0, sizeof(tEvent));
    tEvent.eKind = XLLM_EVENT_BLOCK_META;
    tEvent.as.tBlockMeta.iBlock = *piBlock;
    tEvent.as.tBlockMeta.eKind = eKind;
    tEvent.as.tBlockMeta.bEnd = false;
    return xllm__emit(pCall, &tEvent);
oom:
    xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "failed to append response block");
    return false;
}

bool xllm__assemble_text(xllm_call *pCall, xllm_block_kind eKind, xstrview tText, char *sNative)
{
    xllm_response *pResponse;
    xllm_block *pBlock;
    xllm_block_state *pState;
    xllm_event tEvent;
    size_t iBlock;
    size_t iBefore;
    if (!pCall || (!tText.Data && !sNative))
    {
        return true;
    }
    if (!tText.Data || !tText.Size)
    {
        if (sNative)
        {
            xllm__free(sNative);
        }
        return true;
    }
    pResponse = xllm__assemble_ensure(pCall);
    if (!pResponse)
    {
        xllm__free(sNative);
        return false;
    }
    if (pResponse->iBlockCount && pResponse->pBlocks[pResponse->iBlockCount - 1u].eKind == eKind)
    {
        iBlock = pResponse->iBlockCount - 1u;
    }
    else if (!xllm__assemble_block_open(pCall, eKind, &iBlock))
    {
        xllm__free(sNative);
        return false;
    }
    pBlock = &pResponse->pBlocks[iBlock];
    pState = &pCall->pBlockState[iBlock];
    if (sNative && !pBlock->sNative)
    {
        pBlock->sNative = sNative;
    }
    else if (sNative)
    {
        xllm__free(sNative);
    }
    iBefore = pState->iTextLen;
    if (!xllm__append_tracked(&pBlock->sText, &pState->iTextLen, tText.Data, tText.Size))
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                        "failed to append model stream delta");
        return false;
    }
    xllm__assemble_first_token(pCall);
    memset(&tEvent, 0, sizeof(tEvent));
    tEvent.eKind = eKind == XLLM_BLOCK_TEXT ? XLLM_EVENT_TEXT_DELTA : XLLM_EVENT_REASONING_DELTA;
    tEvent.as.tText.iBlock = iBlock;
    tEvent.as.tText.sData = pBlock->sText + iBefore;
    tEvent.as.tText.iLen = tText.Size;
    return xllm__emit(pCall, &tEvent);
}

static bool xllm__assemble_ensure_tool(xllm_call *pCall, size_t iIndex)
{
    xllm_response *pResponse = xllm__assemble_ensure(pCall);
    xllm_tool_call *pNew;
    xllm_tool_state *pStateNew;
    size_t iCap;
    if (!pResponse)
    {
        return false;
    }
    if (iIndex < pResponse->iToolCallCount)
    {
        return true;
    }
    if (iIndex >= pResponse->iToolCallCap)
    {
        iCap = pResponse->iToolCallCap ? pResponse->iToolCallCap : 4u;
        while (iCap <= iIndex)
        {
            if (iCap > SIZE_MAX / 2u)
            {
                goto oom;
            }
            iCap *= 2u;
        }
        if (iCap > SIZE_MAX / sizeof(*pNew) || iCap > SIZE_MAX / sizeof(*pStateNew))
        {
            goto oom;
        }
        pNew = (xllm_tool_call *)xllm__realloc(pResponse->pToolCalls, sizeof(*pNew) * iCap);
        if (!pNew)
            goto oom;
        pResponse->pToolCalls = pNew;
        pStateNew = (xllm_tool_state *)xllm__realloc(pCall->pToolState, sizeof(*pStateNew) * iCap);
        if (!pStateNew)
            goto oom;
        pCall->pToolState = pStateNew;
        memset(pResponse->pToolCalls + pResponse->iToolCallCap, 0,
               sizeof(*pNew) * (iCap - pResponse->iToolCallCap));
        memset(pCall->pToolState + pResponse->iToolCallCap, 0,
               sizeof(*pStateNew) * (iCap - pResponse->iToolCallCap));
        pResponse->iToolCallCap = iCap;
    }
    pResponse->iToolCallCount = iIndex + 1u;
    return true;
oom:
    xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "failed to append tool-call slot");
    return false;
}

bool xllm__assemble_tool(xllm_call *pCall, size_t iIndex, xstrview tId, xstrview tName,
                         xstrview tArguments)
{
    xllm_response *pResponse;
    xllm_tool_call *pCallOut;
    xllm_tool_state *pState;
    xllm_event tEvent;
    const char *sIdDelta = NULL;
    const char *sNameDelta = NULL;
    const char *sArgsDelta = NULL;
    if (!pCall || !xllm__assemble_ensure_tool(pCall, iIndex))
    {
        return false;
    }
    pResponse = pCall->pResponse;
    pCallOut = &pResponse->pToolCalls[iIndex];
    pState = &pCall->pToolState[iIndex];
    if (tId.Size)
    {
        if (!xllm__append_tracked(&pCallOut->sId, &pState->iIdLen, tId.Data, tId.Size))
            goto oom;
        sIdDelta = pCallOut->sId + pState->iIdLen - tId.Size;
    }
    if (tName.Size)
    {
        if (!xllm__append_tracked(&pCallOut->sName, &pState->iNameLen, tName.Data, tName.Size))
            goto oom;
        sNameDelta = pCallOut->sName + pState->iNameLen - tName.Size;
    }
    if (tArguments.Size)
    {
        if (!xllm__append_tracked(&pCallOut->sArgumentsJson, &pState->iArgsLen, tArguments.Data,
                                  tArguments.Size))
            goto oom;
        sArgsDelta = pCallOut->sArgumentsJson + pState->iArgsLen - tArguments.Size;
    }
    xllm__assemble_first_token(pCall);
    memset(&tEvent, 0, sizeof(tEvent));
    tEvent.eKind = XLLM_EVENT_TOOL_CALL_DELTA;
    tEvent.as.tToolCall.iIndex = iIndex;
    tEvent.as.tToolCall.iBlock = pResponse->iBlockCount;
    tEvent.as.tToolCall.sIdDelta = sIdDelta;
    tEvent.as.tToolCall.sNameDelta = sNameDelta;
    tEvent.as.tToolCall.sArgumentsDelta = sArgsDelta;
    return xllm__emit(pCall, &tEvent);
oom:
    xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "failed to append tool-call delta");
    return false;
}

bool xllm__assemble_usage(xllm_call *pCall, const xllm_usage *pUsage)
{
    xllm_response *pResponse;
    xllm_event tEvent;
    if (!pUsage)
    {
        return true;
    }
    pResponse = xllm__assemble_ensure(pCall);
    if (!pResponse)
    {
        return false;
    }
    /* SSE updates can carry only the counters that changed. A reported
     * zero replaces an earlier value. Omission preserves it. */
    xllm_usage merged = pResponse->tUsage;
    if (!pUsage->uReported)
        return true;
    if (pUsage->uReported & XLLM_USAGE_INPUT) merged.uInputTokens = pUsage->uInputTokens;
    if (pUsage->uReported & XLLM_USAGE_OUTPUT) merged.uOutputTokens = pUsage->uOutputTokens;
    if (pUsage->uReported & XLLM_USAGE_CACHE_READ) merged.uCachedInputTokens = pUsage->uCachedInputTokens;
    if (pUsage->uReported & XLLM_USAGE_CACHE_WRITE) merged.uCacheWriteTokens = pUsage->uCacheWriteTokens;
    if (pUsage->uReported & XLLM_USAGE_REASONING) merged.uReasoningTokens = pUsage->uReasoningTokens;
    if (pUsage->uReported & XLLM_USAGE_TOTAL) merged.uTotalTokens = pUsage->uTotalTokens;
    merged.uReported |= pUsage->uReported;
    if (!(merged.uReported & XLLM_USAGE_TOTAL) &&
        (merged.uReported & XLLM_USAGE_INPUT) && (merged.uReported & XLLM_USAGE_OUTPUT))
    {
        if (merged.uInputTokens > UINT64_MAX - merged.uOutputTokens)
        {
            xllm__error_set(&pCall->tError, XLLM_ERROR_PROTOCOL, "token usage overflows");
            return false;
        }
        merged.uTotalTokens = merged.uInputTokens + merged.uOutputTokens;
    }
    pResponse->tUsage = merged;
    memset(&tEvent, 0, sizeof(tEvent));
    tEvent.eKind = XLLM_EVENT_USAGE;
    tEvent.as.tUsage = merged;
    return xllm__emit(pCall, &tEvent);
}

bool xllm__assemble_finish(xllm_call *pCall, xstrview tRaw)
{
    xllm_response *pResponse = xllm__assemble_ensure(pCall);
    char *sRaw = NULL;
    if (!pResponse)
    {
        return false;
    }
    if (tRaw.Data && tRaw.Size)
    {
        if (tRaw.Size == SIZE_MAX)
        {
            xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                            "failed to record provider finish reason");
            return false;
        }
        sRaw = (char *)xllm__malloc(tRaw.Size + 1u);
        if (!sRaw)
        {
            xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                            "failed to record provider finish reason");
            return false;
        }
        memcpy(sRaw, tRaw.Data, tRaw.Size);
        sRaw[tRaw.Size] = 0;
    }
    xllm__free(pResponse->sFinishReason);
    pResponse->sFinishReason = sRaw;
    pResponse->eFinish = xllm__finish_from_reason(sRaw, pResponse->iToolCallCount != 0u);
    return true;
}

bool xllm__assemble_refusal(xllm_call *pCall, xstrview text)
{
    xllm_response *r = xllm__assemble_ensure(pCall);
    size_t n;
    if (!r) return false;
    if (!text.Size) return true;
    n = r->sRefusal ? strlen(r->sRefusal) : 0;
    if (!xllm__append_tracked(&r->sRefusal, &n, text.Data, text.Size))
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "failed to record provider refusal");
        return false;
    }
    r->eFinish = XLLM_FINISH_REFUSAL;
    return true;
}

/* The compact library excludes graph APIs. Compare only parsed JSON trees,
 * with object key order and insignificant whitespace ignored. */
bool xllm__json_same(xvalue *a, xvalue *b)
{
    xstrview x, y;
    size_t i;
    int64 m, n;
    uint64 u, v;
    bool p, q;
    double f, g;
    if (!a || !b || xrtValueType(a) != xrtValueType(b)) return false;
    switch (xrtValueType(a))
    {
    case XVALUE_NULL: return true;
    case XVALUE_STRING:
        return xrtValueGetString(a, &x) && xrtValueGetString(b, &y) &&
               x.Size == y.Size && (!x.Size || !memcmp(x.Data, y.Data, x.Size));
    case XVALUE_BOOL: return xrtValueGetBool(a, &p) && xrtValueGetBool(b, &q) && p == q;
    case XVALUE_INT: return xrtValueGetInt(a, &m) && xrtValueGetInt(b, &n) && m == n;
    case XVALUE_UINT: return xrtValueGetUInt(a, &u) && xrtValueGetUInt(b, &v) && u == v;
    case XVALUE_FLOAT: return xrtValueGetFloat(a, &f) && xrtValueGetFloat(b, &g) && f == g;
    case XVALUE_OBJECT:
        if (xrtValueCount(a) != xrtValueCount(b)) return false;
        for (i = 0; i < xrtValueCount(a); ++i)
        {
            xvalue *child = xrtValueObjectAt(a, i, &x);
            if (!xllm__json_same(child, xrtValueObjectGet(b, x))) return false;
        }
        return true;
    case XVALUE_ARRAY:
        if (xrtValueCount(a) != xrtValueCount(b)) return false;
        for (i = 0; i < xrtValueCount(a); ++i)
            if (!xllm__json_same(xrtValueArrayGet(a, i), xrtValueArrayGet(b, i))) return false;
        return true;
    default: return false;
    }
}

/* A complete item may supply missing deltas, but must not silently change
 * the meaning of an already complete call. No hooks have run at this point. */
bool xllm__confirm_arguments(xllm_call *call, size_t index, xstrview final)
{
    xllm_tool_call *tool = &call->pResponse->pToolCalls[index];
    size_t n = call->pToolState[index].iArgsLen;
    const char *old = tool->sArgumentsJson;
    if (!final.Size) return true;
    if (n == final.Size && !memcmp(old, final.Data, n)) return true;
    if (!n || (n < final.Size && !memcmp(old, final.Data, n) &&
               !xrtJsonValid((xstrview){old, n})))
        return xllm__assemble_tool(call, index, (xstrview){0}, (xstrview){0},
                                   (xstrview){final.Data + n, final.Size - n});
    {
        xvalue *a = xrtJsonParse((xstrview){old,n});
        xvalue *b = xrtJsonParse(final);
        bool same = a && b && xllm__json_same(a,b);
        xrtValueRelease(a);
        xrtValueRelease(b);
        if (same) return true;
    }
    xllm__error_set(&call->tError, XLLM_ERROR_PROTOCOL, "conflicting provider tool arguments");
    xllm__copy_text(call->tError.sProviderCode, sizeof(call->tError.sProviderCode), "tool_arguments_conflict");
    return false;
}

static xllm_finish xllm__finish_from_reason(const char *sRaw, bool bHasToolCalls)
{
    if (!sRaw)
    {
        return bHasToolCalls ? XLLM_FINISH_TOOL_CALLS : XLLM_FINISH_STOP;
    }
    if (strcmp(sRaw, "stop") == 0 || strcmp(sRaw, "end_turn") == 0 ||
        strcmp(sRaw, "stop_sequence") == 0 || strcmp(sRaw, "completed") == 0)
    {
        return XLLM_FINISH_STOP;
    }
    if (strcmp(sRaw, "length") == 0 || strcmp(sRaw, "max_tokens") == 0 ||
        strcmp(sRaw, "max_output_tokens") == 0)
    {
        return XLLM_FINISH_LENGTH;
    }
    if (strcmp(sRaw, "tool_calls") == 0 || strcmp(sRaw, "function_call") == 0 ||
        strcmp(sRaw, "tool_use") == 0)
    {
        return XLLM_FINISH_TOOL_CALLS;
    }
    if (!strcmp(sRaw, "refusal")) return XLLM_FINISH_REFUSAL;
    if (!strcmp(sRaw, "model_context_window_exceeded")) return XLLM_FINISH_CONTEXT_LIMIT;
    if (strcmp(sRaw, "content_filter") == 0)
    {
        return XLLM_FINISH_CONTENT_FILTER;
    }
    return XLLM_FINISH_OTHER;
}

static bool xllm__join_blocks(xllm_call *pCall, xllm_block_kind eKind, char **ppOut,
                              size_t *pOutLen)
{
    xllm_response *pResponse = pCall->pResponse;
    size_t i;
    size_t iTotal = 0u;
    char *sOut;
    if (!pResponse)
    {
        return true;
    }
    for (i = 0u; i < pResponse->iBlockCount; ++i)
    {
        if (pResponse->pBlocks[i].eKind == eKind)
        {
            const char *sText = pResponse->pBlocks[i].sText;
            size_t iLen = sText ? strlen(sText) : 0u;
            if (iLen > SIZE_MAX - iTotal)
            {
                xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                                "response block text exceeds addressable capacity");
                return false;
            }
            iTotal += iLen;
        }
    }
    if (!iTotal)
    {
        *ppOut = NULL;
        if (pOutLen)
        {
            *pOutLen = 0u;
        }
        return true;
    }
    if (iTotal == SIZE_MAX)
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY,
                        "response block text exceeds addressable capacity");
        return false;
    }
    sOut = (char *)xllm__malloc(iTotal + 1u);
    if (!sOut)
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "failed to join response blocks");
        return false;
    }
    iTotal = 0u;
    for (i = 0u; i < pResponse->iBlockCount; ++i)
    {
        if (pResponse->pBlocks[i].eKind == eKind)
        {
            const char *sText = pResponse->pBlocks[i].sText;
            if (sText)
            {
                size_t iLen = strlen(sText);
                memcpy(sOut + iTotal, sText, iLen);
                iTotal += iLen;
            }
        }
    }
    sOut[iTotal] = 0;
    *ppOut = sOut;
    if (pOutLen)
    {
        *pOutLen = iTotal;
    }
    return true;
}

bool xllm__assemble_finalize(xllm_call *pCall)
{
    xllm_response *pResponse = xllm__assemble_ensure(pCall);
    xllm_event tEvent;
    size_t i;
    char sGeneratedId[64];
    if (!pResponse)
    {
        return false;
    }
    pResponse->uHttpStatus = pCall->uHttpStatus;
    /* A token cap may leave even syntactically complete early tool calls in
     * an unfinished generation. Do not invoke hooks or return executable
     * tools from that draft. Text-only LENGTH responses remain available to
     * applications that support continuing partial prose. */
    if ((pResponse->eFinish == XLLM_FINISH_LENGTH || pResponse->eFinish == XLLM_FINISH_CONTEXT_LIMIT) &&
        pResponse->iToolCallCount)
    {
        /* Reissuing the same request cannot free a saturated context.
         * Keep this separate from recoverable output-budget truncation. */
        if (pResponse->eFinish == XLLM_FINISH_CONTEXT_LIMIT)
        {
            xllm__error_set(&pCall->tError, XLLM_ERROR_PROTOCOL,
                            "model context window interrupted tool-call generation");
            xllm__copy_text(pCall->tError.sProviderCode, sizeof(pCall->tError.sProviderCode),
                            pResponse->sFinishReason);
        }
        else
            xllm__error_set(&pCall->tError, XLLM_ERROR_OUTPUT_LIMIT,
                            "model output limit interrupted tool-call generation");
        return false;
    }
    if (pResponse->iToolCallCount &&
        ((!pResponse->sFinishReason &&
          (pCall->pDialect == xllm__dialect_completions() || pCall->pDialect == xllm__dialect_anthropic())) ||
         pResponse->sRefusal || pResponse->eFinish == XLLM_FINISH_REFUSAL ||
         pResponse->eFinish == XLLM_FINISH_CONTENT_FILTER || pResponse->eFinish == XLLM_FINISH_OTHER))
    {
        xllm__error_set(&pCall->tError, XLLM_ERROR_PROTOCOL, "provider did not finish the tool call");
        xllm__copy_text(pCall->tError.sProviderCode, sizeof(pCall->tError.sProviderCode),
                        pResponse->sRefusal || pResponse->eFinish == XLLM_FINISH_REFUSAL ||
                        pResponse->eFinish == XLLM_FINISH_CONTENT_FILTER ? "content_filter" : "unfinished_tool_call");
        return false;
    }
    if (!pResponse->sRequestId && pCall->sRequestId[0])
    {
        pResponse->sRequestId = xllm__strdup(pCall->sRequestId);
        if (!pResponse->sRequestId)
            goto oom;
    }
    if (!pResponse->sModel && pCall->sSelectedModel)
    {
        pResponse->sModel = xllm__strdup(pCall->sSelectedModel);
        if (!pResponse->sModel)
            goto oom;
    }
    for (i = 0u; i < pResponse->iToolCallCount; ++i)
    {
        xllm_tool_call *pTool = &pResponse->pToolCalls[i];
        if (!pTool->sId || !pTool->sId[0])
        {
            (void)snprintf(sGeneratedId, sizeof(sGeneratedId), "call_%u", (unsigned)i);
            if (!xllm__replace(&pTool->sId, sGeneratedId))
                goto oom;
        }
        if (!pTool->sName || !pTool->sName[0])
        {
            xllm__error_set(&pCall->tError, XLLM_ERROR_PROTOCOL,
                            "provider returned a tool call without a function name");
            return false;
        }
        if (!pTool->sArgumentsJson || !pTool->sArgumentsJson[0])
        {
            if (pCall->pDialect == xllm__dialect_responses())
            {
                xllm__error_set(&pCall->tError, XLLM_ERROR_PROTOCOL, "provider omitted tool arguments");
                xllm__copy_text(pCall->tError.sProviderCode, sizeof(pCall->tError.sProviderCode),
                                "unfinished_tool_call");
                return false;
            }
            if (!xllm__replace(&pTool->sArgumentsJson, "{}"))
                goto oom;
        }
    }
    /* Check structural completeness first, then all argument strings. Only
     * this pre-hook failure is safe for a new, corrected model generation. */
    for (i = 0u; i < pResponse->iToolCallCount; ++i)
    {
        if (!xrtJsonValid(xrtStrView(pResponse->pToolCalls[i].sArgumentsJson)))
        {
            xllm__error_set(&pCall->tError, XLLM_ERROR_TOOL_ARGUMENTS,
                            "provider returned invalid tool-call arguments JSON");
            return false;
        }
    }
    for (i = 0u; i < pResponse->iToolCallCount; ++i)
    {
        xllm_block *pToolBlock;
        xllm_tool_call *pTool = &pResponse->pToolCalls[i];
        bool bHasBlock = false;
        size_t j;
        if (pCall->bHasHooks && pCall->tHooks.pOnToolCall)
        {
            if (!pCall->tHooks.pOnToolCall(pCall->pClient, pTool, (uint32_t)i,
                                           pCall->tHooks.pUserData))
            {
                pCall->tHttpDiagnostics.bToolCallDropped = true;
                xllm__free(pTool->sId);
                xllm__free(pTool->sName);
                xllm__free(pTool->sArgumentsJson);
                memset(pTool, 0, sizeof(*pTool));
                continue; /* dropped: no block, compacted below */
            }
            if (!pTool->sArgumentsJson || !xrtJsonValid(xrtStrView(pTool->sArgumentsJson)))
            {
                xllm__error_set(&pCall->tError, XLLM_ERROR_HOOK,
                                "tool hook produced invalid arguments JSON");
                return false;
            }
        }
        for (j = 0u; j < pResponse->iBlockCount; ++j)
        {
            if (pResponse->pBlocks[j].eKind == XLLM_BLOCK_TOOL_CALL &&
                pResponse->pBlocks[j].iToolIndex == i)
            {
                bHasBlock = true;
                break;
            }
        }
        if (bHasBlock)
        {
            continue;
        }
        if (pResponse->iBlockCount == SIZE_MAX ||
            pResponse->iBlockCount + 1u > SIZE_MAX / sizeof(*pToolBlock))
        {
            goto oom;
        }
        pToolBlock = (xllm_block *)xllm__realloc(
            pResponse->pBlocks, sizeof(*pToolBlock) * (pResponse->iBlockCount + 1u));
        if (!pToolBlock)
            goto oom;
        pResponse->pBlocks = pToolBlock;
        memset(&pResponse->pBlocks[pResponse->iBlockCount], 0, sizeof(xllm_block));
        pResponse->pBlocks[pResponse->iBlockCount].eKind = XLLM_BLOCK_TOOL_CALL;
        pResponse->pBlocks[pResponse->iBlockCount].iToolIndex = i;
        ++pResponse->iBlockCount;
    }
    /* Bind signatures to complete accepted IDs before hook compaction
     * renumbers tool slots. */
    if ((pCall->pReasoningDetails || pCall->pGoogleSignatures ||
         (pCall->pClient && pCall->pClient->pDialect == xllm__dialect_completions() &&
          (pCall->pClient->tModelProfile.uCapabilities & XLLM_CAP_REASONING_REPLAY) &&
          pResponse->iBlockCount)) && !xllm__completions_capture(pCall)) goto oom;
    { /* compaction pass: hooks may have dropped tool calls (sName NULL).
       * Block staleness consults the ORIGINAL tool array before any move;
       * prefix sums remap surviving TOOL_CALL block indexes. */
        size_t iKept = 0u;
        size_t iBlockKept = 0u;
        size_t j;
        for (j = 0u; j < pResponse->iBlockCount; ++j)
        {
            xllm_block *pBlock = &pResponse->pBlocks[j];
            size_t iBefore = 0u;
            bool bStale = false;
            if (pBlock->eKind == XLLM_BLOCK_TOOL_CALL)
            {
                if (!pResponse->pToolCalls[pBlock->iToolIndex].sName)
                {
                    bStale = true;
                }
                else
                {
                    for (i = 0u; i < pBlock->iToolIndex; ++i)
                    {
                        if (pResponse->pToolCalls[i].sName)
                        {
                            ++iBefore;
                        }
                    }
                }
            }
            if (bStale)
            {
                xllm__free(pBlock->sText);
                xllm__free(pBlock->sNative);
                continue;
            }
            if (pBlock->eKind == XLLM_BLOCK_TOOL_CALL)
            {
                pBlock->iToolIndex = iBefore;
            }
            if (iBlockKept != j)
            {
                pResponse->pBlocks[iBlockKept] = *pBlock;
            }
            ++iBlockKept;
        }
        pResponse->iBlockCount = iBlockKept;
        for (i = 0u; i < pResponse->iToolCallCount; ++i)
        {
            xllm_tool_call *pTool = &pResponse->pToolCalls[i];
            if (!pTool->sName)
            {
                continue;
            }
            if (iKept != i)
            {
                pResponse->pToolCalls[iKept] = *pTool;
            }
            ++iKept;
        }
        pResponse->iToolCallCount = iKept;
    }
    if (pCall->pDialect == xllm__dialect_anthropic() &&
        !xllm__anthropic_capture(pCall)) goto oom;
    if (pResponse->sRefusal && pResponse->sRefusal[0])
    {
        pResponse->eFinish = XLLM_FINISH_REFUSAL;
    }
    else if (!pResponse->sFinishReason)
    {
        pResponse->eFinish = pResponse->iToolCallCount ? XLLM_FINISH_TOOL_CALLS : XLLM_FINISH_STOP;
    }
    else
    {
        pResponse->eFinish =
            xllm__finish_from_reason(pResponse->sFinishReason, pResponse->iToolCallCount != 0u);
    }
    if (!pResponse->sContent &&
        !xllm__join_blocks(pCall, XLLM_BLOCK_TEXT, &pResponse->sContent, NULL))
    {
        return false;
    }
    if (!pResponse->sContent)
    {
        pResponse->sContent = xllm__strdup("");
        if (!pResponse->sContent)
            goto oom;
    }
    if (!pResponse->sReasoningContent &&
        !xllm__join_blocks(pCall, XLLM_BLOCK_REASONING, &pResponse->sReasoningContent, NULL))
    {
        return false;
    }
    memset(&tEvent, 0, sizeof(tEvent));
    tEvent.eKind = XLLM_EVENT_RESPONSE_DONE;
    tEvent.as.tResponse.uHttpStatus = pCall->uHttpStatus;
    tEvent.as.tResponse.sRequestId = pCall->sRequestId;
    return xllm__emit(pCall, &tEvent);
oom:
    xllm__error_set(&pCall->tError, XLLM_ERROR_OUT_OF_MEMORY, "failed to finalize model response");
    return false;
}
