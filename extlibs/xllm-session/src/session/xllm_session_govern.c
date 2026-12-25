#include "../internal/xllm_session_internal.h"

static uint64_t xllm_session__govern_sat_add(uint64_t a, uint64_t b)
{
    return a > UINT64_MAX - b ? UINT64_MAX : a + b;
}

static uint64_t xllm_session__govern_ratio(uint64_t uValue, double fRatio)
{
    long double fProduct;
    if (fRatio <= 0.0)
    {
        return 0u;
    }
    if (fRatio >= 1.0)
    {
        return uValue;
    }
    fProduct = (long double)uValue * (long double)fRatio;
    return fProduct >= (long double)UINT64_MAX ? UINT64_MAX : (uint64_t)fProduct;
}

/* ------------------------------------------------------------------ */
/* Exact-feedback governance (design §4)                                */
/* ------------------------------------------------------------------ */

/* A valid observation covers an immutable prefix. Only the suffix can
 * grow. Pinned insertions, rewind, profile changes and compaction invalidate
 * the observation before a request can use it again. */
uint64_t xllm_session__usage_growth(const xllm_session *pSession)
{
    uint64_t growth = 0;
    for (size_t i = pSession->iEntryCount; i > 0; --i)
    {
        const xllm_session_entry *entry = &pSession->pEntries[i - 1];
        if (entry->uSequence <= pSession->uFillSequence) break;
        growth = xllm_session__govern_sat_add(growth, entry->uEstimatedTokens);
    }
    return growth;
}

uint64_t xllm_session__profile_fingerprint(const xllm_model_profile *pProfile)
{
    uint64_t uHash = 1469598103934665603ull;
    const char *psText[2] = {pProfile->sId, pProfile->sModel};
    size_t i;
    for (i = 0u; i < 2u; ++i)
    {
        const unsigned char *p = (const unsigned char *)(psText[i] ? psText[i] : "");
        while (*p)
        {
            uHash = (uHash ^ *p++) * 1099511628211ull;
        }
        uHash = (uHash ^ 0xffu) * 1099511628211ull;
    }
    uHash = (uHash ^ (uint64_t)pProfile->eProvider) * 1099511628211ull;
    return (uHash & INT64_MAX) | 1u; /* persistence's nonnegative integer range */
}

bool xllm_session__restore_usage(xllm_session *pSession, xvalue *pUsage)
{
    uint64_t uFill, uGeneration, uSequence, uCached, uProfile;
    if (!pUsage)
        return true; /* no usable observation yet */
    if (!xrtValueIs(pUsage, XVALUE_OBJECT))
        return false;
    if (!xllm_session__json_uint(pUsage, "fill_tokens", &uFill) || !uFill ||
        !xllm_session__json_uint(pUsage, "window_generation", &uGeneration) ||
        uGeneration != pSession->uRenderGeneration ||
        !xllm_session__json_uint(pUsage, "through_sequence", &uSequence) ||
        uSequence < pSession->uCompactedThrough || uSequence >= pSession->uNextSequence ||
        !xllm_session__json_uint(pUsage, "profile_fingerprint", &uProfile) ||
        uProfile != pSession->uProfileFingerprint) return false;
    uCached = 0u;
    pSession->bCacheReadReported = xrtValueObjectHas(pUsage, XRT_STR_LITERAL("cached_input_tokens"));
    if (pSession->bCacheReadReported &&
        !xllm_session__json_uint(pUsage, "cached_input_tokens", &uCached)) return false;
    if (xrtValueCount(pUsage) != (pSession->bCacheReadReported ? 5u : 4u) || uCached > uFill) return false;
    pSession->bFillSeen = true;
    pSession->uRetainedDiscount = 0;
    pSession->bFillExactValid = true;
    pSession->uFillExact = uFill;
    pSession->uFillSequence = uSequence;
    pSession->uCachedInputTokens = uCached;
    pSession->bStatsDirty = true;
    return true;
}

xllm_session_pressure xllm_session__pressure_exact(const xllm_session *pSession)
{
    uint64_t uBudget;
    uint64_t uSoft;
    uint64_t uLoad;
    if (!pSession || !pSession->bFillExactValid)
    {
        return XLLM_SESSION_PRESSURE_NONE;
    }
    uBudget = xllm_session__input_budget(pSession);
    uSoft = xllm_session__govern_ratio(uBudget, pSession->tConfig.fCompactTrigger);
    /* Next-call input approximates this call's prompt+output plus the bounded
     * increment, so the fill used here is prompt+output, not prompt alone. */
    uLoad =
        xllm_session__govern_sat_add(pSession->uFillExact, xllm_session__usage_growth(pSession));
    if (uLoad > uBudget)
    {
        return XLLM_SESSION_PRESSURE_OVERFLOW;
    }
    if (uLoad >= uSoft)
    {
        return XLLM_SESSION_PRESSURE_COMPACT;
    }
    return XLLM_SESSION_PRESSURE_NONE;
}

uint64_t xllm_session__usage_fill(const xllm_usage *usage)
{
    const uint32_t required = XLLM_USAGE_INPUT | XLLM_USAGE_OUTPUT;
    if (!usage || !usage->uInputTokens || (usage->uReported & required) != required) return 0;
    return xllm_session__govern_sat_add(usage->uInputTokens, usage->uOutputTokens);
}

bool xllm_session__usage_cached(const xllm_usage *usage)
{
    return (usage->uReported & XLLM_USAGE_CACHE_READ) &&
           usage->uCachedInputTokens <= usage->uInputTokens;
}

void xllm_session__apply_usage(xllm_session *pSession, const xllm_usage *pUsage)
{
    pSession->bFillSeen = true;
    pSession->uRetainedDiscount = 0;
    pSession->bFillExactValid = true;
    pSession->uFillExact = xllm_session__usage_fill(pUsage);
    pSession->uFillSequence = xllmSessionLastSequence(pSession);
    pSession->bCacheReadReported = xllm_session__usage_cached(pUsage);
    pSession->uCachedInputTokens = pSession->bCacheReadReported ? pUsage->uCachedInputTokens : 0u;
    pSession->uIncrementMax = 0u;
    pSession->bStatsDirty = true;
    xllm_session__event(pSession, XLLM_SESSION_EVENT_FILL_UPDATED, 0u, pSession->uFillExact, NULL);
    xllm_session__pressure_event(pSession);
}

void xllm_session__invalidate_fill(xllm_session *pSession)
{
    if (!pSession || pSession->bFillExactValid == false)
    {
        return;
    }
    pSession->bFillExactValid = false;
    pSession->bCacheReadReported = false;
    pSession->uCachedInputTokens = 0u;
    pSession->bStatsDirty = true;
    xllm_session__pressure_event(pSession);
}

bool xllmSessionRecordUsage(xllm_session *pSession, const xllm_usage *pUsage)
{
    if (!pSession || !pUsage || pSession->bInHook)
    {
        return false;
    }
    if (pSession->eState == XLLM_SESSION_STATE_CORRUPT ||
        pSession->eState == XLLM_SESSION_STATE_RECOVERY_REQUIRED ||
        pSession->pActiveCompaction) return false;
    if (!xllm_session__usage_fill(pUsage)) return true;
    if (!xllm_session__journal_append_usage(pSession, pUsage)) return false;
    xllm_session__apply_usage(pSession, pUsage);
    return true;
}

/* ------------------------------------------------------------------ */
/* Event stream (design §9.4)                                           */
/* ------------------------------------------------------------------ */

void xllm_session__event(xllm_session *pSession, xllm_session_event_type eType, uint64_t uSeqFrom,
                         uint64_t uSeqTo, const char *sText)
{
    xllm_session_event tEvent;
    xllm_session_stats tStats;
    if (!pSession || !pSession->pHooks || !pSession->pHooks->pOnEvent)
    {
        return;
    }
    memset(&tEvent, 0, sizeof(tEvent));
    tEvent.eType = eType;
    tEvent.uTurn = pSession->uCurrentTurn;
    tEvent.uSeqFrom = uSeqFrom;
    tEvent.uSeqTo = uSeqTo;
    tEvent.sText = sText;
    tEvent.pStats = xllmSessionGetStats(pSession, &tStats) ? &tStats : NULL;
    if (xllm_session__hook_enter(pSession, NULL, "event"))
    {
        pSession->pHooks->pOnEvent(pSession, &tEvent, pSession->pHooks->pUserData);
        xllm_session__hook_leave(pSession);
    }
}

void xllm_session__pressure_event(xllm_session *pSession)
{
    xllm_session_stats tStats;
    xllm_session_pressure ePressure;
    if (!pSession)
    {
        return;
    }
    if (!xllmSessionGetStats(pSession, &tStats))
    {
        return;
    }
    ePressure = tStats.ePressure;
    if (ePressure == pSession->eLastPressure)
    {
        return;
    }
    pSession->eLastPressure = ePressure;
    xllm_session__event(pSession, XLLM_SESSION_EVENT_PRESSURE_CHANGED, (uint64_t)ePressure, 0u,
                        NULL);
}

/* ------------------------------------------------------------------ */
/* Hook re-entrancy guard (design §9.1)                                 */
/* ------------------------------------------------------------------ */

bool xllm_session__hook_enter(xllm_session *pSession, xllm_error *pError, const char *sStage)
{
    char sMessage[96];
    if (pError)
    {
        xllmErrorInit(pError);
    }
    if (!pSession)
    {
        return false;
    }
    if (pSession->bInHook)
    {
        (void)snprintf(sMessage, sizeof(sMessage),
                       "session hook re-entered a mutating API at stage '%s'",
                       sStage ? sStage : "?");
        xllm_session__error(pError, XLLM_ERROR_HOOK, sMessage);
        return false;
    }
    pSession->bInHook = true;
    return true;
}

void xllm_session__hook_leave(xllm_session *pSession)
{
    if (pSession)
    {
        pSession->bInHook = false;
    }
}
