#include "../internal/xllm_session_internal.h"

/* ------------------------------------------------------------------ */
/* Summary styles: one table drives instruction text and the evaluator  */
/* ------------------------------------------------------------------ */

static const xllm_session_section xllm_session__sections_coding[] = {
    {XLLM_COMPACTION_SECTION_GOAL, "Goal"},
    {XLLM_COMPACTION_SECTION_PREFERENCES, "Constraints & Preferences"},
    {XLLM_COMPACTION_SECTION_PROGRESS, "Progress"},
    {XLLM_COMPACTION_SECTION_KEY_DECISIONS, "Key Decisions"},
    {XLLM_COMPACTION_SECTION_NEXT_STEPS, "Next Steps"},
    {XLLM_COMPACTION_SECTION_CRITICAL_CONTEXT, "Critical Context"}};

static const xllm_session_section xllm_session__sections_general[] = {
    {XLLM_COMPACTION_SECTION_GOAL, "Goal"},
    {XLLM_COMPACTION_SECTION_PREFERENCES, "Constraints"},
    {XLLM_COMPACTION_SECTION_PROGRESS, "Progress"},
    {XLLM_COMPACTION_SECTION_KEY_DECISIONS, "Key Decisions"},
    {XLLM_COMPACTION_SECTION_NEXT_STEPS, "Next Steps"},
    {XLLM_COMPACTION_SECTION_CRITICAL_CONTEXT, "Critical Context"}};

static const xllm_session_section xllm_session__sections_durable[] = {
    {XLLM_COMPACTION_SECTION_OBJECTIVE, "Objective"},
    {XLLM_COMPACTION_SECTION_CONSTRAINTS, "Constraints"},
    {XLLM_COMPACTION_SECTION_ARCHITECTURE, "Architecture and decisions"},
    {XLLM_COMPACTION_SECTION_COMPLETED, "Completed work"},
    {XLLM_COMPACTION_SECTION_REPOSITORY_STATE, "Current repository state"},
    {XLLM_COMPACTION_SECTION_VERIFICATION, "Verification evidence"},
    {XLLM_COMPACTION_SECTION_OPEN_ISSUES, "Open issues and risks"},
    {XLLM_COMPACTION_SECTION_NEXT_ACTIONS, "Exact next actions"}};

static const xllm_session_style xllm_session__style_coding = {
    "coding",
    "You are compacting the durable state of a long-running coding session.\n"
    "Produce a dense, factual continuation summary. Preserve the goal, constraints and "
    "preferences, progress (done / in progress / blocked), key decisions, exact next steps, and "
    "critical context including files read or modified and tool-call outcomes, not conversational "
    "filler. Do not claim unfinished work is complete.\n\n"
    "Use these Markdown headings:\n## Goal\n## Constraints & Preferences\n## Progress\n## Key "
    "Decisions\n## Next Steps\n## Critical Context\n\n",
    xllm_session__sections_coding, 6u};

static const xllm_session_style xllm_session__style_general = {
    "general",
    "You are compacting the durable state of a long-running conversation.\n"
    "Produce a dense, factual continuation summary covering the goal, user preferences and "
    "constraints, established facts, topics in progress, key decisions, and concrete follow-ups. "
    "Do not invent facts and do not claim unfinished work is complete.\n\n"
    "Use these Markdown headings:\n## Goal\n## Constraints\n## Progress\n## Key Decisions\n## Next "
    "Steps\n## Critical Context\n\n",
    xllm_session__sections_general, 6u};

static const xllm_session_style xllm_session__style_durable = {
    "durable",
    "You are compacting the durable state of a long-running code-agent session.\n"
    "Produce a dense, factual continuation summary. Preserve the objective, constraints, "
    "architecture decisions, files changed, commands and test evidence, unresolved failures, "
    "active hypotheses, exact next steps, and every identifier or path needed to continue. "
    "Preserve tool-call outcomes, not conversational filler. Do not claim unfinished work is "
    "complete.\n\n"
    "Use these headings: Objective; Constraints; Architecture and decisions; Completed work; "
    "Current repository state; Verification evidence; Open issues and risks; Exact next "
    "actions.\n\n",
    xllm_session__sections_durable, 8u};

const xllm_session_style *xllm_session__style(const xllm_session *pSession)
{
    const char *sStyle;
    if (!pSession)
    {
        return &xllm_session__style_coding;
    }
    sStyle = pSession->tConfig.sSummaryStyle;
    if (sStyle == NULL || sStyle[0] == '\0' || strcmp(sStyle, "coding") == 0)
    {
        return &xllm_session__style_coding;
    }
    if (strcmp(sStyle, "general") == 0)
    {
        return &xllm_session__style_general;
    }
    if (strcmp(sStyle, "durable") == 0)
    {
        return &xllm_session__style_durable;
    }
    return &xllm_session__style_coding;
}

/* ------------------------------------------------------------------ */
/* Turn safety and pair completeness                                    */
/* ------------------------------------------------------------------ */

static bool xllm_session__tool_resolved_range(const xllm_session *pSession, size_t iAssistantEntry,
                                              const char *sCallId)
{
    size_t i;
    uint64_t uTurn;
    if (!pSession || iAssistantEntry >= pSession->iEntryCount || !sCallId || !sCallId[0])
    {
        return false;
    }
    uTurn = pSession->pEntries[iAssistantEntry].uTurn;
    for (i = iAssistantEntry + 1u; i < pSession->iEntryCount; ++i)
    {
        const xllm_session_entry *pEntry = &pSession->pEntries[i];
        if (pEntry->uTurn != uTurn)
        {
            continue;
        }
        if (pEntry->tMessage.eRole == XLLM_ROLE_TOOL && pEntry->tMessage.sToolCallId &&
            strcmp(pEntry->tMessage.sToolCallId, sCallId) == 0)
            return true;
    }
    return false;
}

bool xllm_session__turn_is_safe(const xllm_session *pSession, uint64_t uTurn)
{
    size_t i;
    for (i = 0u; i < pSession->iEntryCount; ++i)
    {
        const xllm_session_entry *pEntry = &pSession->pEntries[i];
        size_t j;
        if (pEntry->uTurn != uTurn || pEntry->tMessage.eRole != XLLM_ROLE_ASSISTANT)
            continue;
        for (j = 0u; j < pEntry->tMessage.iToolCallCount; ++j)
        {
            if (!xllm_session__tool_resolved_range(pSession, i, pEntry->tMessage.pToolCalls[j].sId))
                return false;
        }
    }
    return true;
}

/* Build the safe boundaries for one pass. Entries have increasing sequence
 * numbers. A matched pair excludes [first,last), an unresolved call excludes
 * [first,end). A prefix maximum merges overlapping ranges, including batches
 * whose results arrive out of order. Never retain borrowed IDs across hooks. */
typedef struct xllm_session_pair_ref
{
    uint64_t uTurn;
    const char *sId;
    size_t iEntry;
    bool bResult;
} xllm_session_pair_ref;

static int xllm_session__pair_compare(const void *a, const void *b)
{
    const xllm_session_pair_ref *p = a, *q = b;
    if (p->uTurn != q->uTurn)
        return p->uTurn < q->uTurn ? -1 : 1;
    return strcmp(p->sId, q->sId);
}

static size_t *xllm_session__pair_limits(const xllm_session *pSession, bool keepSources)
{
    size_t n = pSession->iEntryCount, count = 0u;
    xllm_session_pair_ref *refs = NULL;
    size_t *limits = NULL;
    for (size_t i = 0u; i < n; ++i)
    {
        const xllm_session_entry *e = &pSession->pEntries[i];
        size_t add = e->tMessage.eRole == XLLM_ROLE_ASSISTANT ? e->tMessage.iToolCallCount :
                     (e->tMessage.eRole == XLLM_ROLE_TOOL && e->tMessage.sToolCallId &&
                      e->tMessage.sToolCallId[0] ? 1u : 0u);
        if ((i && e->uSequence <= pSession->pEntries[i-1u].uSequence) || add > SIZE_MAX-count)
            return NULL;
        count += add;
    }
    limits = (size_t *)xllm_session__calloc(n ? n : 1u, sizeof(*limits));
    if (!limits || !count)
        return limits;
    refs = (xllm_session_pair_ref *)xllm_session__calloc(count, sizeof(*refs));
    if (!refs)
        goto invalid;
    size_t pos = 0u;
    for (size_t i = 0u; i < n; ++i)
    {
        const xllm_session_entry *e = &pSession->pEntries[i];
        if (e->pResultRef && e->pResultRef->uBaseSequence)
        {
            size_t base = xllm_session__reference_index(pSession, e->pResultRef->uBaseSequence);
            if (base >= i)
                goto invalid;
            if (keepSources && limits[base] < i)
                limits[base] = i;
        }
        if (e->tMessage.eRole == XLLM_ROLE_ASSISTANT)
        {
            for (size_t j = 0u; j < e->tMessage.iToolCallCount; ++j)
            {
                const char *id = e->tMessage.pToolCalls[j].sId;
                if (!id || !id[0])
                    goto invalid;
                refs[pos++] = (xllm_session_pair_ref){e->uTurn, id, i, false};
            }
        }
        else if (e->tMessage.eRole == XLLM_ROLE_TOOL && e->tMessage.sToolCallId && e->tMessage.sToolCallId[0])
            refs[pos++] = (xllm_session_pair_ref){e->uTurn, e->tMessage.sToolCallId, i, true};
    }
    qsort(refs, count, sizeof(*refs), xllm_session__pair_compare);
    for (size_t i = 0u; i < count; )
    {
        size_t end = i, results = 0u, first = n, last = 0u;
        do
        {
            const xllm_session_pair_ref *r = &refs[end++];
            if (r->bResult) ++results;
            if (r->iEntry < first) first = r->iEntry;
            if (r->iEntry > last) last = r->iEntry;
        } while (end < count && !xllm_session__pair_compare(&refs[i], &refs[end]));
        /* Each result must have exactly one matching call, and vice versa
         * except for pending calls which may only stay in the live tail. */
        if (results && (results != 1u || end-i != 2u))
            goto invalid;
        if (!results) last = n;
        if (limits[first] < last) limits[first] = last;
        i = end;
    }
    free(refs);
    for (size_t i = 1u; i < n; ++i)
        if (limits[i] < limits[i-1u]) limits[i] = limits[i-1u];
    return limits;
invalid:
    free(refs);
    free(limits);
    return NULL;
}

bool xllm_session__plan_pair_safe(const xllm_session *pSession, uint64_t uThrough)
{
    if (!pSession) return false;
    size_t *limits = xllm_session__pair_limits(pSession, false);
    if (!limits) return false;
    size_t i = pSession->iEntryCount;
    while (i && pSession->pEntries[i-1u].uSequence > uThrough) --i;
    bool safe = !i || limits[i-1u] < i;
    free(limits);
    return safe;
}

static uint64_t xllm_session__pair_fix(const xllm_session *pSession, uint64_t uThrough,
                                       uint64_t uFloor)
{
    size_t *limits = xllm_session__pair_limits(pSession, true);
    if (!limits) return 0u;
    for (size_t i = pSession->iEntryCount; i && uThrough > uFloor; --i)
    {
        uint64_t seq = pSession->pEntries[i-1u].uSequence;
        if (seq > uThrough) continue;
        if (limits[i-1u] < i) break;
        uThrough = seq ? seq-1u : 0u;
    }
    free(limits);
    return uThrough > uFloor ? uThrough : 0u;
}

/* ------------------------------------------------------------------ */
/* Default stage 2: Pi cut point (keep-recent walk at message boundaries) */
/*                                                                      */
/* Split turns follow Pi: when the retained-window-start turn alone      */
/* exceeds the keep-recent budget, its prefix is summarized separately   */
/* (assistant-boundary cut, pair-complete) and the suffix stays in the   */
/* tail. Lexical estimates are used ONLY for this structural walk        */
/* (design §5), never for the trigger decision. The L2 ladder remains   */
/* the structural fallback when summarization is unavailable.            */
/* ------------------------------------------------------------------ */

uint64_t xllm_session__tail_cut(const xllm_session *pSession, uint64_t uKeepTokens, uint64_t uFloor)
{
    uint64_t uTotal = 0u;
    uint64_t uThrough = 0u;
    size_t i;
    size_t k;
    if (uKeepTokens == 0u)
    {
        uKeepTokens = 1u;
    }
    /* k = oldest entry index belonging to the retained tail */
    k = pSession->iEntryCount;
    for (i = pSession->iEntryCount; i > 0u; --i)
    {
        const xllm_session_entry *pEntry = &pSession->pEntries[i - 1u];
        if ((pEntry->uFlags & XLLM_SESSION_ENTRY_PINNED) != 0u || pEntry->uSequence <= uFloor)
        {
            continue;
        }
        if (uTotal >= uKeepTokens)
        {
            break;
        }
        uTotal += xllm_session__render_cost(pSession, pEntry);
        k = i - 1u;
    }
    /* Snap the boundary forward to the first entry of its turn so the tail
     * keeps whole turns (and their tool pairs) rather than a mid-turn suffix. */
    if (k < pSession->iEntryCount)
    {
        uint64_t uBoundaryTurn = pSession->pEntries[k].uTurn;
        while (k > 0u)
        {
            const xllm_session_entry *pPrev = &pSession->pEntries[k - 1u];
            if (pPrev->uTurn != uBoundaryTurn ||
                (pPrev->uFlags & XLLM_SESSION_ENTRY_PINNED) != 0u || pPrev->uSequence <= uFloor)
            {
                break;
            }
            --k;
        }
    }
    /* candidate through = newest compactable entry older than the tail */
    for (i = 0u; i < k; ++i)
    {
        const xllm_session_entry *pEntry = &pSession->pEntries[i];
        if ((pEntry->uFlags & XLLM_SESSION_ENTRY_PINNED) != 0u || pEntry->uSequence <= uFloor)
        {
            continue;
        }
        if (pEntry->uSequence > uThrough)
        {
            uThrough = pEntry->uSequence;
        }
    }
    if (uThrough <= uFloor)
    {
        return 0u;
    }
    return xllm_session__pair_fix(pSession, uThrough, uFloor);
}

/* Split-turn prefix cut: when the oldest active turn alone exceeds the
 * keep-recent budget, return the sequence its prefix may cover up to
 * (assistant boundary, pair-complete); 0 when no split applies. */
static uint64_t xllm_session__split_prefix(const xllm_session *pSession, uint64_t uFloor)
{
    size_t iFirst = pSession->iEntryCount;
    uint64_t uTurn = 0u;
    uint64_t uTurnTokens = 0u;
    uint64_t uKeep = pSession->tConfig.uKeepRecentTokens;
    uint64_t uSuffixTokens = 0u;
    size_t iSuffixStart;
    size_t i;
    for (i = 0u; i < pSession->iEntryCount; ++i)
    {
        const xllm_session_entry *pEntry = &pSession->pEntries[i];
        if ((pEntry->uFlags & XLLM_SESSION_ENTRY_PINNED) != 0u || pEntry->uSequence <= uFloor)
        {
            continue;
        }
        iFirst = i;
        uTurn = pEntry->uTurn;
        break;
    }
    if (iFirst >= pSession->iEntryCount)
    {
        return 0u;
    }
    for (i = iFirst; i < pSession->iEntryCount; ++i)
    {
        const xllm_session_entry *pEntry = &pSession->pEntries[i];
        if (pEntry->uTurn != uTurn || (pEntry->uFlags & XLLM_SESSION_ENTRY_PINNED) != 0u)
        {
            break;
        }
        uTurnTokens += xllm_session__render_cost(pSession, pEntry);
    }
    if (uTurnTokens <= uKeep || uKeep == 0u)
    {
        return 0u;
    }
    /* walk the suffix backward from the turn end until it reaches budget */
    for (i = pSession->iEntryCount; i > iFirst; --i)
    {
        const xllm_session_entry *pEntry = &pSession->pEntries[i - 1u];
        if (pEntry->uTurn != uTurn || (pEntry->uFlags & XLLM_SESSION_ENTRY_PINNED) != 0u)
        {
            continue;
        }
        uSuffixTokens += xllm_session__render_cost(pSession, pEntry);
        if (uSuffixTokens >= uKeep)
        {
            break;
        }
    }
    iSuffixStart = i - 1u; /* [i-1] crossed the budget and is retained */
    if (iSuffixStart <= iFirst + 1u)
    {
        return 0u;
    } /* prefix would be empty */
    /* Pi rule: the prefix ends on an assistant entry, never between a tool
     * call and its result (pair-completeness checked per candidate). */
    size_t *limits = xllm_session__pair_limits(pSession, true);
    if (!limits) return 0u;
    uint64_t prefix = 0u;
    for (i = iSuffixStart - 1u; i > iFirst; --i)
    {
        const xllm_session_entry *pEntry = &pSession->pEntries[i];
        if (pEntry->tMessage.eRole != XLLM_ROLE_ASSISTANT)
        {
            continue;
        }
        if (limits[i] <= i)
        {
            prefix = pEntry->uSequence;
            break;
        }
    }
    free(limits);
    return prefix;
}

static bool xllm_session__default_plan(xllm_session *pSession, uint64_t uPrevThrough,
                                       xllm_compaction_plan *pPlan, void *pUserData)
{
    uint64_t uFloor = pSession->uCompactedThrough;
    uint64_t uThrough =
        xllm_session__tail_cut(pSession, pSession->tConfig.uKeepRecentTokens, uFloor);
    (void)pUserData;
    pPlan->uPrefixThroughSequence = 0u;
    if (uThrough > uPrevThrough)
    {
        pPlan->uThroughSequence = uThrough;
        return true;
    }
    /* no complete-turn candidates: a split-turn prefix may still apply */
    pPlan->uThroughSequence = uPrevThrough;
    pPlan->uPrefixThroughSequence = xllm_session__split_prefix(pSession, uFloor);
    return pPlan->uPrefixThroughSequence > uPrevThrough;
}

/* ------------------------------------------------------------------ */
/* Default stage 3: Pi candidate serialization                          */
/* ------------------------------------------------------------------ */

static bool xllm_session__append_truncated(xllm_session_buf *pBuf, const char *sText,
                                           uint32_t uCapBytes)
{
    size_t iLen = strlen(sText);
    if (uCapBytes && iLen > uCapBytes)
    {
        size_t iHead = uCapBytes / 2u;
        size_t iTail = uCapBytes - iHead;
        char sMarker[64];
        while (iHead && ((unsigned char)sText[iHead] & 0xC0u) == 0x80u)
        {
            --iHead;
        }
        if (iTail > iLen - iHead)
        {
            iTail = iLen - iHead;
        }
        while (iHead + iTail < iLen && ((unsigned char)sText[iLen - iTail] & 0xC0u) == 0x80u)
        {
            ++iTail;
        }
        (void)snprintf(sMarker, sizeof(sMarker), "[... truncated %llu bytes]",
                       (unsigned long long)(iLen - iHead - iTail));
        return xllm_session__buf_append(pBuf, sText, iHead) && xllm_session__buf_cstr(pBuf, "\n") &&
               xllm_session__buf_cstr(pBuf, sMarker) && xllm_session__buf_cstr(pBuf, "\n") &&
               xllm_session__buf_append(pBuf, sText + iLen - iTail, iTail);
    }
    return xllm_session__buf_cstr(pBuf, sText);
}

/* Parts are authoritative when present. Preserve their text and attachment
 * identity, never inline binary bytes or provider-native replay blobs. */
static bool xllm_session__serialize_body(xllm_session_buf *pBuf,
                                          const xllm_message *pMessage, uint32_t uCap)
{
    if (!pMessage->iPartCount)
        return xllm_session__append_truncated(pBuf, pMessage->sContent ? pMessage->sContent : "", uCap);
    for (size_t i = 0u; i < pMessage->iPartCount; ++i)
    {
        const xllm_part *pPart = &pMessage->pParts[i];
        if (i && !xllm_session__buf_cstr(pBuf, "\n")) return false;
        if (pPart->eKind == XLLM_PART_TEXT || pPart->eKind == XLLM_PART_REASONING)
        {
            if (!xllm_session__append_truncated(pBuf, pPart->sText ? pPart->sText : "", uCap)) return false;
        }
        else
        {
            char sInfo[96];
            (void)snprintf(sInfo, sizeof(sInfo), "[Attachment kind=%u bytes=%llu",
                           (unsigned)pPart->eKind, (unsigned long long)pPart->iDataSize);
            if (!xllm_session__buf_cstr(pBuf, sInfo) ||
                (pPart->sMediaType && (!xllm_session__buf_cstr(pBuf, " media=") ||
                                     !xllm_session__buf_cstr(pBuf, pPart->sMediaType))) ||
                (pPart->sSourceUrl && (!xllm_session__buf_cstr(pBuf, " source=") ||
                                     !xllm_session__buf_cstr(pBuf, pPart->sSourceUrl))) ||
                !xllm_session__buf_cstr(pBuf, "]")) return false;
        }
    }
    return true;
}

char *xllm_session__serialize_candidates(const xllm_session *pSession, uint64_t uFrom, uint64_t uTo)
{
    xllm_session_buf tBuf = {0};
    size_t i;
    bool bOk = true;
    for (i = 0u; bOk && i < pSession->iEntryCount; ++i)
    {
        const xllm_session_entry *pEntry = &pSession->pEntries[i];
        if (pEntry->uSequence <= uFrom || pEntry->uSequence > uTo)
            continue;
        if ((pEntry->uFlags & XLLM_SESSION_ENTRY_PINNED) != 0u)
            continue;
        switch (pEntry->tMessage.eRole)
        {
        case XLLM_ROLE_USER:
            bOk = xllm_session__buf_cstr(&tBuf, "[User]: ") &&
                  xllm_session__serialize_body(&tBuf, &pEntry->tMessage,
                                                pSession->tConfig.uUserMessageCapBytes) &&
                  xllm_session__buf_cstr(&tBuf, "\n");
            break;
        case XLLM_ROLE_SYSTEM:
            bOk = xllm_session__buf_cstr(&tBuf, "[System]: ") &&
                  xllm_session__serialize_body(&tBuf, &pEntry->tMessage, 0u) &&
                  xllm_session__buf_cstr(&tBuf, "\n");
            break;
        case XLLM_ROLE_ASSISTANT:
            if (pEntry->tMessage.sReasoningContent && pEntry->tMessage.sReasoningContent[0])
            {
                bOk = xllm_session__buf_cstr(&tBuf, "[Assistant thinking]: ") &&
                      xllm_session__buf_cstr(&tBuf, pEntry->tMessage.sReasoningContent) &&
                      xllm_session__buf_cstr(&tBuf, "\n");
            }
            if (bOk && (pEntry->tMessage.iPartCount ||
                        (pEntry->tMessage.sContent && pEntry->tMessage.sContent[0])))
            {
                bOk = xllm_session__buf_cstr(&tBuf, "[Assistant]: ") &&
                      xllm_session__serialize_body(&tBuf, &pEntry->tMessage, 0u) &&
                      xllm_session__buf_cstr(&tBuf, "\n");
            }
            {
                size_t j;
                for (j = 0u; bOk && j < pEntry->tMessage.iToolCallCount; ++j)
                {
                    const xllm_tool_call *pCall = &pEntry->tMessage.pToolCalls[j];
                    bOk = xllm_session__buf_cstr(&tBuf, "[Assistant tool calls]: ") &&
                          xllm_session__buf_cstr(&tBuf, pCall->sName ? pCall->sName : "") &&
                          xllm_session__buf_cstr(&tBuf, "(") &&
                          xllm_session__buf_cstr(
                              &tBuf, pCall->sArgumentsJson ? pCall->sArgumentsJson : "") &&
                          xllm_session__buf_cstr(&tBuf, ")\n");
                }
            }
            break;
        case XLLM_ROLE_TOOL:
        default:
            bOk = xllm_session__buf_cstr(&tBuf, "[Tool result") &&
                  (pEntry->tMessage.sToolCallId
                       ? xllm_session__buf_cstr(&tBuf, " ") &&
                             xllm_session__buf_cstr(&tBuf, pEntry->tMessage.sToolCallId)
                       : true) &&
                  xllm_session__buf_cstr(&tBuf, "]: ") &&
                  xllm_session__append_source(&tBuf, xllm_session__carried_source(pSession, pEntry)) &&
                  xllm_session__serialize_body(&tBuf, &pEntry->tMessage,
                                                0u) &&
                  xllm_session__buf_cstr(&tBuf, "\n");
            break;
        }
    }
    if (!bOk)
    {
        xllm_session__buf_unit(&tBuf);
        return NULL;
    }
    return xllm_session__buf_detach(&tBuf);
}

static bool xllm_session__default_serialize(xllm_session *pSession, uint64_t uFrom, uint64_t uTo,
                                            char **psText, void *pUserData)
{
    (void)pUserData;
    *psText = xllm_session__serialize_candidates(pSession, uFrom, uTo);
    return *psText != NULL;
}

/* ------------------------------------------------------------------ */
/* Default stage 4: prompt construction (instruction + rolling summary) */
/* ------------------------------------------------------------------ */

static bool xllm_session__default_build_prompt(xllm_session *pSession, const char *sPrevSummary,
                                               const char *sCandidates, char **psPrompt,
                                               void *pUserData)
{
    xllm_session_buf tBuf = {0};
    const xllm_session_style *pStyle = xllm_session__style(pSession);
    (void)pUserData;
    if (!xllm_session__buf_cstr(&tBuf, pStyle->sInstruction))
        goto fail;
    if (sPrevSummary && sPrevSummary[0])
    {
        if (!xllm_session__buf_cstr(&tBuf, "<previous_summary>\n") ||
            !xllm_session__buf_cstr(&tBuf, sPrevSummary) ||
            !xllm_session__buf_cstr(&tBuf, "\n</previous_summary>\n\n"))
            goto fail;
    }
    /* The asset ledger is harness truth (it survives compaction); hand it to
     * the summarizer so file coverage stays exact across generations. */
    if (!xllm_session__append_ledger_blocks(&tBuf, pSession))
        goto fail;
    if (!xllm_session__buf_cstr(&tBuf, "<conversation>\n") ||
        !xllm_session__buf_cstr(&tBuf, sCandidates ? sCandidates : "") ||
        !xllm_session__buf_cstr(&tBuf, "</conversation>\n"))
        goto fail;
    *psPrompt = xllm_session__buf_detach(&tBuf);
    return *psPrompt != NULL;
fail:
    xllm_session__buf_unit(&tBuf);
    return false;
}

/* ------------------------------------------------------------------ */
/* Default stage 6: byte-based structural quality gate                  */
/* ------------------------------------------------------------------ */

static bool xllm_session__heading_at_line(const char *sText, const char *sHeading)
{
    const char *p = sText;
    size_t iHeading = strlen(sHeading);
    while (p && *p)
    {
        const char *q = p;
        size_t i;
        while (*q == ' ' || *q == '\t' || *q == '#' || *q == '*')
            ++q;
        for (i = 0u; i < iHeading; ++i)
        {
            if (!q[i] || tolower((unsigned char)q[i]) != tolower((unsigned char)sHeading[i]))
                break;
        }
        if (i == iHeading)
        {
            q += iHeading;
            while (*q == ' ' || *q == '\t')
                ++q;
            if (*q == ':' || *q == ';' || *q == '\r' || *q == '\n' || *q == '\0')
                return true;
        }
        p = strchr(p, '\n');
        if (p)
            ++p;
    }
    return false;
}

static uint32_t xllm_session__required_sections(const xllm_session *pSession)
{
    uint32_t uRequired = pSession->tConfig.uCompactionRequiredSections;
    const xllm_session_style *pStyle = xllm_session__style(pSession);
    uint32_t uStyleMask = 0u;
    size_t i;
    for (i = 0u; i < pStyle->iSectionCount; ++i)
    {
        uStyleMask |= pStyle->pSections[i].uFlag;
    }
    if (uRequired == 0u)
    {
        return uStyleMask;
    }
    if ((uRequired & XLLM_COMPACTION_SECTION_PI_ALL) != 0u)
    {
        uRequired |= uStyleMask; /* any Pi bit present selects the full style set */
    }
    return uRequired & (uStyleMask | XLLM_COMPACTION_SECTION_ALL);
}

static void xllm_session__quality_of(xllm_session *pSession, const char *sSummary,
                                     xllm_compaction_quality *pQuality)
{
    const xllm_session_style *pStyle = xllm_session__style(pSession);
    uint32_t uRequired = xllm_session__required_sections(pSession);
    uint32_t uPresent = 0u;
    size_t i;
    memset(pQuality, 0, sizeof(*pQuality));
    pQuality->uRequiredSections = uRequired;
    pQuality->uMaximumSummaryBytes = pSession->tConfig.uSummaryMaxBytes;
    pQuality->uMaximumSummaryTokens = pSession->tConfig.uSummaryMaxTokens;
    pQuality->uMinimumSummaryTokens = pSession->tConfig.uSummaryMinTokens;
    if (sSummary)
    {
        pQuality->uSummaryBytes = strlen(sSummary);
        pQuality->uSummaryTokens = xllmEstimateTextTokens(sSummary);
        for (i = 0u; i < pStyle->iSectionCount; ++i)
        {
            if (xllm_session__heading_at_line(sSummary, pStyle->pSections[i].sHeading))
            {
                uPresent |= pStyle->pSections[i].uFlag;
            }
        }
    }
    pQuality->uPresentSections = uPresent;
    pQuality->uMissingSections = uRequired & ~uPresent;
    pQuality->bAccepted = sSummary != NULL && sSummary[0] != '\0' &&
                          (!pQuality->uMaximumSummaryBytes || pQuality->uSummaryBytes <= pQuality->uMaximumSummaryBytes) &&
                          pQuality->uMissingSections == 0u;
}

bool xllm_session__summary_text_ok(const xllm_session *pSession, const char *sSummary)
{
    xllm_compaction_quality tQuality;
    xllm_session__quality_of((xllm_session *)pSession, sSummary, &tQuality);
    return tQuality.bAccepted;
}

static bool xllm_session__default_evaluate(xllm_session *pSession, const char *sSummary,
                                           xllm_compaction_quality *pQuality, void *pUserData)
{
    (void)pUserData;
    xllm_session__quality_of(pSession, sSummary, pQuality);
    return true;
}

/* ------------------------------------------------------------------ */
/* The default ops table: each entry is the Pi implementation stage.    */
/* ------------------------------------------------------------------ */

const xllm_compaction_ops *xllmSessionDefaultCompactionOps(void)
{
    static const xllm_compaction_ops tDefault = {
        xllm_session__default_plan,
        xllm_session__default_serialize,
        xllm_session__default_build_prompt,
        xllm_session__default_evaluate,
        NULL, /* pOnCommitted: observation only */
        NULL, /* pUserData */
        {0, 0, 0, 0}};
    return &tDefault;
}

bool xllmSessionSetCompactionOps(xllm_session *pSession, const xllm_compaction_ops *pOps)
{
    if (!pSession || pSession->bInHook)
    {
        return false;
    }
    if (pSession->eState == XLLM_SESSION_STATE_MODEL_IN_FLIGHT ||
        xllm_session__state_is_compaction(pSession->eState) ||
        pSession->eState == XLLM_SESSION_STATE_RECOVERY_REQUIRED ||
        pSession->eState == XLLM_SESSION_STATE_CORRUPT)
    {
        return false;
    }
    pSession->pOps = pOps;
    return true;
}

/* Resolve an ops stage: the session override or the default table. */
#define XLLM_SESSION_OPS(pSession, member)                                                         \
    ((pSession)->pOps && (pSession)->pOps->member ? (pSession)->pOps->member                       \
                                                  : xllmSessionDefaultCompactionOps()->member)
#define XLLM_SESSION_OPS_DATA(pSession) ((pSession)->pOps ? (pSession)->pOps->pUserData : NULL)

/* Host callbacks arm the re-entrancy guard; internal pipeline hops
 * (MaybeCompact -> auto_compact -> Prepare/Commit) must not. */
static bool xllm_session__ops_plan(xllm_session *pSession, uint64_t uPrev,
                                   xllm_compaction_plan *pPlan, xllm_error *pError)
{
    bool bOk;
    if (!xllm_session__hook_enter(pSession, pError, "ops.plan"))
    {
        return false;
    }
    bOk =
        XLLM_SESSION_OPS(pSession, pPlan)(pSession, uPrev, pPlan, XLLM_SESSION_OPS_DATA(pSession));
    xllm_session__hook_leave(pSession);
    return bOk;
}

static bool xllm_session__ops_serialize(xllm_session *pSession, uint64_t uFrom, uint64_t uTo,
                                        char **psText, xllm_error *pError)
{
    bool bOk;
    if (!xllm_session__hook_enter(pSession, pError, "ops.serialize"))
    {
        return false;
    }
    bOk = XLLM_SESSION_OPS(pSession, pSerialize)(pSession, uFrom, uTo, psText,
                                                 XLLM_SESSION_OPS_DATA(pSession));
    xllm_session__hook_leave(pSession);
    return bOk;
}

static bool xllm_session__ops_build_prompt(xllm_session *pSession, const char *sPrev,
                                           const char *sCandidates, char **psPrompt,
                                           xllm_error *pError)
{
    bool bOk;
    if (!xllm_session__hook_enter(pSession, pError, "ops.build_prompt"))
    {
        return false;
    }
    bOk = XLLM_SESSION_OPS(pSession, pBuildPrompt)(pSession, sPrev, sCandidates, psPrompt,
                                                   XLLM_SESSION_OPS_DATA(pSession));
    xllm_session__hook_leave(pSession);
    return bOk;
}

static bool xllm_session__ops_evaluate(xllm_session *pSession, const char *sSummary,
                                       xllm_compaction_quality *pQuality, xllm_error *pError)
{
    bool bOk;
    if (!xllm_session__hook_enter(pSession, pError, "ops.evaluate"))
    {
        return false;
    }
    bOk = XLLM_SESSION_OPS(pSession, pEvaluate)(pSession, sSummary, pQuality,
                                                XLLM_SESSION_OPS_DATA(pSession));
    xllm_session__hook_leave(pSession);
    return bOk;
}

static void xllm_session__compaction_no_prefix(xllm_error *pError)
{
    xllm_session__error(pError, XLLM_ERROR_PROTOCOL, "no completed prefix is safe to compact yet");
    if (pError)
        snprintf(pError->tCause.sOperation, sizeof(pError->tCause.sOperation),
                 "%s", XLLM_SESSION_COMPACTION_NO_PREFIX);
}

/* The prefix request contains the original messages. Score every legal cut
 * in one walk after indexing the tool pairs. A source remains in the suffix
 * cost until its LAST reference crosses the cut, even across checkpoints. */
static bool xllm_session__budget_plan(xllm_session *s, const xllm_session_stats *stats,
    uint64_t budget, xllm_compaction_plan *plan, uint64_t *projected, xllm_error *error)
{
    size_t *limits = xllm_session__pair_limits(s, false);
    if (!limits) {
        xllm_session__error(error, XLLM_ERROR_PROTOCOL, "cannot index compaction tool pairs");
        return false;
    }
    const xllm_session_entry *system = xllm_session__latest_pinned_system(s);
    const xllm_session_entry *user = xllm_session__latest_user(s);
    uint64_t fixed = xllmEstimateTextTokens(xllm_session__style(s)->sInstruction);
    uint64_t summary = s->sSummary ? xllmEstimateMessageTokens(&s->tSummaryMessage) : 0;
    uint64_t retained = stats->uActiveTokens - summary, tail = 0, input = 0;
    uint64_t best = UINT64_MAX, through = 0;
    unsigned bestRank = 0;
    bool over = false;
    fixed += summary;
    if (user && user->uSequence <= s->uCompactedThrough) fixed += user->uEstimatedTokens;
    for (size_t i = 0; i < s->iEntryCount; ++i) {
        const xllm_session_entry *e = &s->pEntries[i];
        if (!xllm_session__entry_is_rendered(s, e, system)) continue;
        if (e->uFlags & XLLM_SESSION_ENTRY_PINNED) fixed += e->uEstimatedTokens;
        else tail += e->uEstimatedTokens;
    }
    for (size_t i = 0; i < s->iEntryCount; ++i) {
        const xllm_session_entry *e = &s->pEntries[i];
        if (e->uSequence <= s->uCompactedThrough || (e->uFlags & XLLM_SESSION_ENTRY_PINNED)) continue;
        input += xllm_session__render_cost(s, e);
        tail -= e->uEstimatedTokens;
        if (e != user) retained -= e->uEstimatedTokens;
        if (e->pResultRef && e->pResultRef->uBaseSequence) {
            size_t b = xllm_session__reference_index(s, e->pResultRef->uBaseSequence);
            if (s->pEntries[b].iSourceLink == i+1u)
                retained -= s->pEntries[b].uEstimatedTokens + 32u;
        } else if (e->iSourceLink) {
            retained += e->uEstimatedTokens + 32u;
        }
        if (!tail || limits[i] > i || e == user) continue;
        bool whole = i+1u < s->iEntryCount && s->pEntries[i+1u].uTurn != e->uTurn;
        if (e->tMessage.eRole == XLLM_ROLE_USER && !whole) continue;
        if (fixed > budget || input > budget-fixed) { over = true; break; }
        /* Respect the recent tail. Prefer whole turns once the projected
         * request is below half the input budget; otherwise maximize relief. */
        unsigned rank = (tail >= s->tConfig.uKeepRecentTokens ? 4u : 0u) + 1u;
        if (retained <= stats->uInputBudgetTokens/2u && whole) ++rank;
        if (rank > bestRank || (rank == bestRank && retained < best)) {
            through = e->uSequence;
            best = retained;
            bestRank = rank;
        }
    }
    free(limits);
    if (!through) {
        if (over) xllm_session__error(error, XLLM_ERROR_LIMIT,
            "no complete compaction prefix fits the summary input budget");
        else xllm_session__compaction_no_prefix(error);
        return false;
    }
    plan->uThroughSequence = through;
    if (bestRank >= 5u) *projected = best;
    return true;
}

xllm_compaction *xllmSessionPrepareCompaction(xllm_session *pSession, bool bForce,
                                              xllm_error *pError)
{
    return xllmSessionPrepareCompactionWithBudget(pSession, bForce, 0u, pError);
}

static xllm_compaction *xllm_session__prepare(xllm_session *pSession, bool bForce, bool prefix,
                                                        uint64_t uPromptBudgetTokens,
                                                        xllm_error *pError)
{
    xllm_session_stats tStats;
    xllm_compaction *pCompaction = NULL;
    xllm_compaction_plan tPlan = {0};
    uint64_t estimate=0, projected=UINT64_MAX;
    char *sCandidates = NULL;
    char *sPrompt = NULL;
    if (pError)
    {
        xllmErrorInit(pError);
    }
    if (pSession && pSession->bInHook) {
        xllm_session__error(pError, XLLM_ERROR_HOOK, "compaction cannot re-enter a session hook");
        return NULL;
    }
    if (!pSession || !xllmSessionGetStats(pSession, &tStats))
    {
        xllm_session__error(pError, XLLM_ERROR_INVALID_ARGUMENT, "session is required");
        return NULL;
    }
    if (pSession->pOps && ((pSession->pOps->pSerialize &&
        pSession->pOps->pSerialize!=xllm_session__default_serialize) ||
        (pSession->pOps->pBuildPrompt && pSession->pOps->pBuildPrompt!=xllm_session__default_build_prompt)))
        prefix=false;
    if (!prefix && pSession->tSummaryMessage.sNative) {
        xllm_session__error(pError,XLLM_ERROR_INVALID_ARGUMENT,"opaque history requires prefix compaction");
        return NULL;
    }
    if (pSession->bDeferredCompaction && pSession->uDeferredWindow == pSession->uRenderGeneration &&
        !bForce && tStats.ePressure != XLLM_SESSION_PRESSURE_OVERFLOW) {
        xllm_session__compaction_no_prefix(pError);
        return NULL;
    }
    if (pSession->uCompactionCount == UINT64_MAX || pSession->uSummaryGeneration == UINT32_MAX ||
        pSession->uRenderGeneration == UINT64_MAX) {
        xllm_session__error(pError, XLLM_ERROR_LIMIT, "compaction counter is exhausted");
        return NULL;
    }
    if (pSession->pActiveCompaction || (pSession->eState != XLLM_SESSION_STATE_IDLE &&
                                        pSession->eState != XLLM_SESSION_STATE_USER_APPENDED &&
                                        pSession->eState != XLLM_SESSION_STATE_TOOLS_PENDING &&
                                        pSession->eState != XLLM_SESSION_STATE_TOOLS_PARTIAL &&
                                        pSession->eState != XLLM_SESSION_STATE_TURN_COMPLETE))
    {
        xllm_session__error(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "compaction requires a stable session with no active transaction");
        return NULL;
    }
    xllm_session__event(pSession, XLLM_SESSION_EVENT_COMPACT_PREPARE, 0u, 0u, NULL);
    if (!bForce && tStats.ePressure < XLLM_SESSION_PRESSURE_COMPACT)
    {
        xllm_session__error(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "compaction threshold has not been reached");
        return NULL;
    }
    uint64_t uBudget = xllm_session__input_budget(pSession);
    if (uPromptBudgetTokens && uPromptBudgetTokens < uBudget) uBudget = uPromptBudgetTokens;
    bool measured = prefix && (!pSession->pOps || !pSession->pOps->pPlan ||
                               pSession->pOps->pPlan == xllm_session__default_plan);
    if (measured) {
        if (!xllm_session__budget_plan(pSession, &tStats, uBudget, &tPlan, &projected, pError))
            return NULL;
    }
    else if (!xllm_session__ops_plan(pSession, pSession->uCompactedThrough, &tPlan, pError))
    {
        /* A provider rejection can arrive below our estimated threshold. In
         * forced recovery the default keep-recent target is a preference, not
         * a prohibition on compacting an otherwise complete safe prefix. */
        bool bDefault = !pSession->pOps || !pSession->pOps->pPlan ||
            pSession->pOps->pPlan == xllm_session__default_plan;
        uint64_t uFloor = pSession->uCompactedThrough;
        uint64_t uLastUser = 0u;
        for (size_t i=0u; i<pSession->iEntryCount; ++i)
            if (pSession->pEntries[i].tMessage.eRole==XLLM_ROLE_USER &&
                pSession->pEntries[i].uSequence>uFloor) uLastUser=pSession->pEntries[i].uSequence;
        if ((bForce || tStats.ePressure>=XLLM_SESSION_PRESSURE_COMPACT) && bDefault)
        {
            tPlan.uThroughSequence=0u; tPlan.uPrefixThroughSequence=0u;
            size_t *limits = xllm_session__pair_limits(pSession, false);
            if (!limits)
            {
                xllm_session__error(pError, XLLM_ERROR_PROTOCOL, "cannot index compaction tool pairs");
                return NULL;
            }
            /* Prefer keeping the newest user request verbatim. If the entire
             * task is one long turn, retain its newest complete tail instead. */
            for (unsigned pass=0u; pass<2u && !tPlan.uThroughSequence; ++pass)
            {
                uint64_t uCeiling = pass ? xllmSessionLastSequence(pSession) : uLastUser;
                for (size_t i=0u; i<pSession->iEntryCount; ++i)
                {
                    const xllm_session_entry *pEntry=&pSession->pEntries[i];
                    if (pEntry->uSequence<=uFloor || pEntry->uSequence>=uCeiling ||
                        (pEntry->uFlags&XLLM_SESSION_ENTRY_PINNED) ||
                        (pEntry->tMessage.eRole!=XLLM_ROLE_ASSISTANT && pEntry->tMessage.eRole!=XLLM_ROLE_TOOL) ||
                        limits[i] > i) continue;
                    tPlan.uThroughSequence=pEntry->uSequence;
                }
            }
            free(limits);
        }
        if (tPlan.uThroughSequence<=pSession->uCompactedThrough)
        {
            if (bDefault)
                xllm_session__compaction_no_prefix(pError);
            else if (pError && pError->eCode == XLLM_ERROR_NONE)
                xllm_session__error(pError, XLLM_ERROR_PROTOCOL,
                                    "no completed prefix is safe to compact yet");
            return NULL;
        }
    }
retry_smaller_prefix:
    if (tPlan.uPrefixThroughSequence != 0u)
    {
        if (tPlan.uPrefixThroughSequence <= pSession->uCompactedThrough ||
            tPlan.uPrefixThroughSequence <= tPlan.uThroughSequence)
        {
            xllm_session__error(pError, XLLM_ERROR_PROTOCOL, "invalid split-turn prefix range");
            return NULL;
        }
    }
    else if (tPlan.uThroughSequence <= pSession->uCompactedThrough)
    {
        xllm_session__compaction_no_prefix(pError);
        return NULL;
    }
    {
        uint64_t uEffectiveThrough = tPlan.uPrefixThroughSequence != 0u
                                         ? tPlan.uPrefixThroughSequence
                                         : tPlan.uThroughSequence;
        if (!measured && !xllm_session__plan_pair_safe(pSession, uEffectiveThrough))
        {
            xllm_session__error(pError, XLLM_ERROR_PROTOCOL,
                                "compaction plan breaks or captures an unresolved tool-call pair");
            return NULL;
        }
    }
    xllm_session__event(pSession, XLLM_SESSION_EVENT_COMPACT_PLAN, pSession->uCompactedThrough,
                        tPlan.uPrefixThroughSequence != 0u ? tPlan.uPrefixThroughSequence
                                                           : tPlan.uThroughSequence,
                        NULL);
    if (prefix) {
        const xllm_session_entry *system=xllm_session__latest_pinned_system(pSession);
        uint64_t through=tPlan.uPrefixThroughSequence ? tPlan.uPrefixThroughSequence : tPlan.uThroughSequence;
        sPrompt=xllm_session__strdup(xllm_session__style(pSession)->sInstruction);
        if (!sPrompt) {
            xllm_session__error(pError,XLLM_ERROR_OUT_OF_MEMORY,"cannot freeze handoff instruction");
            return NULL;
        }
        estimate=xllmEstimateTextTokens(sPrompt);
        if (pSession->sSummary) estimate+=xllmEstimateMessageTokens(&pSession->tSummaryMessage);
        const xllm_session_entry *user=xllm_session__latest_user(pSession);
        if (user && user->uSequence<=pSession->uCompactedThrough) estimate+=user->uEstimatedTokens;
        for (size_t i=0; i<pSession->iEntryCount; ++i) {
            const xllm_session_entry *entry=&pSession->pEntries[i];
            if ((entry->uSequence<=through || (entry->uFlags & XLLM_SESSION_ENTRY_PINNED)) &&
                xllm_session__entry_is_rendered(pSession,entry,system))
                estimate+=xllm_session__render_cost(pSession,entry);
        }
        goto check_budget;
    }
    if (tPlan.uThroughSequence > pSession->uCompactedThrough &&
        !xllm_session__ops_serialize(pSession, pSession->uCompactedThrough, tPlan.uThroughSequence,
                                     &sCandidates, pError))
    {
        xllm_session__error(pError, XLLM_ERROR_OUT_OF_MEMORY,
                            "failed to serialize compaction candidates");
        return NULL;
    }
    if (tPlan.uPrefixThroughSequence != 0u)
    {
        /* Split turn: serialize the prefix range and frame it with the Pi
         * turn-context template; pBuildPrompt keeps its single-text contract. */
        char *sPrefix = NULL;
        xllm_session_buf tFramed = {0};
        if (!xllm_session__ops_serialize(pSession, tPlan.uThroughSequence,
                                         tPlan.uPrefixThroughSequence, &sPrefix, pError))
        {
            free(sCandidates);
            xllm_session__error(pError, XLLM_ERROR_OUT_OF_MEMORY,
                                "failed to serialize the split-turn prefix");
            return NULL;
        }
        if (!xllm_session__buf_cstr(&tFramed, sCandidates ? sCandidates : ""))
            goto split_oom;
        if (!xllm_session__buf_cstr(&tFramed,
                                    "\n**Turn Context (split turn):**\n"
                                    "This is the PREFIX of a turn that was too large to keep. "
                                    "The SUFFIX (recent work) is retained.\n\n"
                                    "## Original Request\n"
                                    "When part of this prefix, the request appears once in Early Progress below.\n\n"
                                    "## Early Progress\n") ||
            !xllm_session__buf_cstr(&tFramed, sPrefix) ||
            !xllm_session__buf_cstr(&tFramed,
                                    "\n\n## Context for Suffix\n"
                                    "The suffix of this turn is retained verbatim in the recent "
                                    "window; continue from it.\n"))
            goto split_oom;
        free(sPrefix);
        free(sCandidates);
        sCandidates = xllm_session__buf_detach(&tFramed);
        if (!sCandidates)
            goto split_oom;
        goto split_done;
    split_oom:
        free(sPrefix);
        free(sCandidates);
        xllm_session__buf_unit(&tFramed);
        xllm_session__error(pError, XLLM_ERROR_OUT_OF_MEMORY,
                            "failed to frame the split-turn candidates");
        return NULL;
    split_done:;
    }
    if (!xllm_session__ops_build_prompt(pSession, pSession->sSummary, sCandidates, &sPrompt,
                                        pError))
    {
        free(sCandidates);
        xllm_session__error(pError, XLLM_ERROR_OUT_OF_MEMORY,
                            "failed to build the compaction prompt");
        return NULL;
    }
    free(sCandidates);
    sCandidates = NULL;
    estimate=xllmEstimateTextTokens(sPrompt);
check_budget:
    if (estimate > uBudget)
    {
        free(sPrompt); sPrompt = NULL;
        uint64_t uThrough = tPlan.uPrefixThroughSequence ? tPlan.uPrefixThroughSequence : tPlan.uThroughSequence;
        uint64_t uFloor = pSession->uCompactedThrough;
        uint64_t uMid = uFloor + (uThrough - uFloor) / 2u, uSmaller = 0u;
        size_t *limits = xllm_session__pair_limits(pSession, false);
        if (!limits)
        {
            xllm_session__error(pError, XLLM_ERROR_PROTOCOL, "cannot index compaction tool pairs");
            return NULL;
        }
        /* Prefer intact sources in the normal tail walk. When the prefix
         * exceeds budget, allow a retained reference to carry its source.
         * Never split a tool pair or truncate a user message to fit. */
        for (size_t i = 0u; i < pSession->iEntryCount; ++i)
        {
            const xllm_session_entry *pEntry = &pSession->pEntries[i];
            if (pEntry->uSequence <= uFloor || pEntry->uSequence >= uThrough ||
                (pEntry->uFlags & XLLM_SESSION_ENTRY_PINNED) || pEntry->tMessage.eRole == XLLM_ROLE_USER ||
                limits[i] > i) continue;
            if (!uSmaller || pEntry->uSequence <= uMid) uSmaller = pEntry->uSequence;
            if (pEntry->uSequence > uMid) break;
        }
        free(limits);
        if (!uSmaller)
        {
            xllm_session__error(pError, XLLM_ERROR_LIMIT, "no complete compaction prefix fits the summary input budget");
            return NULL;
        }
        tPlan.uThroughSequence = pSession->uCompactedThrough;
        tPlan.uPrefixThroughSequence = uSmaller;
        goto retry_smaller_prefix;
    }
    pCompaction = (xllm_compaction *)xllm_session__calloc(1u, sizeof(*pCompaction));
    if (!pCompaction)
    {
        free(sPrompt);
        xllm_session__error(pError, XLLM_ERROR_OUT_OF_MEMORY,
                            "failed to build compaction transaction");
        return NULL;
    }
    pCompaction->pSession = pSession;
    pCompaction->uBaseCompactedThrough = pSession->uCompactedThrough;
    /* the committed boundary covers the split-turn prefix when present */
    pCompaction->uThroughSequence =
        tPlan.uPrefixThroughSequence != 0u ? tPlan.uPrefixThroughSequence : tPlan.uThroughSequence;
    pCompaction->sPrompt = sPrompt;
    pCompaction->uEstimatedTokens = estimate;
    pCompaction->uRetainedTokens = projected;
    pCompaction->bPrefix = prefix;
    pCompaction->uBaseGeneration = pSession->uRenderGeneration;
    pCompaction->uBaseNext = pSession->uNextSequence;
    pSession->eCompactionResumeState = pSession->eState;
    pSession->pActiveCompaction = pCompaction;
    xllm_session__state_set(pSession, XLLM_SESSION_STATE_COMPACTION_PREPARED);
    xllm_session__event(pSession, XLLM_SESSION_EVENT_COMPACT_PROMPT, 0u,
                        pCompaction->uEstimatedTokens, NULL);
    return pCompaction;
}

xllm_compaction *xllmSessionPrepareCompactionWithBudget(xllm_session *session, bool force,
                                                        uint64_t budget, xllm_error *error)
{
    return xllm_session__prepare(session,force,false,budget,error);
}

xllm_compaction *xllmSessionPreparePrefixCompaction(xllm_session *session, bool force,
                                                     uint64_t budget, xllm_error *error)
{
    return xllm_session__prepare(session,force,true,budget,error);
}

bool xllmCompactionBegin(xllm_compaction *pCompaction, xllm_error *pError)
{
    xllm_session *pSession;
    if (pError)
    {
        xllmErrorInit(pError);
    }
    if (!pCompaction || !pCompaction->pSession || pCompaction->bCommitted)
    {
        xllm_session__error(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "an active compaction transaction is required");
        return false;
    }
    pSession = pCompaction->pSession;
    if (pSession->pActiveCompaction != pCompaction ||
        !xllm_session__state_require(pSession, XLLM_SESSION_STATE_COMPACTION_PREPARED, pError,
                                     "begin compaction execution"))
    {
        return false;
    }
    xllm_session__state_set(pSession, XLLM_SESSION_STATE_COMPACTION_IN_FLIGHT);
    return true;
}

static bool xllm_session__compaction_abort(xllm_compaction *pCompaction, xllm_error *pError,
                                           const char *sReason)
{
    xllm_session *pSession;
    if (pError)
    {
        xllmErrorInit(pError);
    }
    if (!pCompaction || pCompaction->bCommitted || !pCompaction->pSession)
    {
        xllm_session__error(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "an active compaction transaction is required");
        return false;
    }
    pSession = pCompaction->pSession;
    if (pSession->pActiveCompaction != pCompaction ||
        (pSession->eState != XLLM_SESSION_STATE_COMPACTION_PREPARED &&
         pSession->eState != XLLM_SESSION_STATE_COMPACTION_IN_FLIGHT))
    {
        xllm_session__error(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "compaction transaction is stale or not abortable");
        return false;
    }
    pSession->pActiveCompaction = NULL;
    pCompaction->pSession = NULL;
    xllm_session__state_set(pSession, pSession->eCompactionResumeState);
    xllm_session__event(pSession, XLLM_SESSION_EVENT_COMPACT_ABORT,
                        pCompaction->uBaseCompactedThrough, pCompaction->uThroughSequence,
                        sReason ? sReason : "abort");
    return true;
}

bool xllmCompactionAbort(xllm_compaction *pCompaction, xllm_error *pError)
{
    return xllm_session__compaction_abort(pCompaction, pError, "explicit");
}

const char *xllmCompactionPrompt(const xllm_compaction *pCompaction)
{
    return pCompaction ? pCompaction->sPrompt : NULL;
}

uint64_t xllmCompactionThroughSequence(const xllm_compaction *pCompaction)
{
    return pCompaction ? pCompaction->uThroughSequence : 0u;
}

uint64_t xllmCompactionEstimatedTokens(const xllm_compaction *pCompaction)
{
    return pCompaction ? pCompaction->uEstimatedTokens : 0u;
}

uint64_t xllmCompactionRetainedTokens(const xllm_compaction *pCompaction)
{
    return pCompaction ? pCompaction->uRetainedTokens : UINT64_MAX;
}

bool xllmCompactionSetUsage(xllm_compaction *pCompaction, const xllm_usage *pUsage)
{
    xllm_session *pSession;
    if (!pCompaction || !pUsage || pCompaction->bCommitted || !pCompaction->pSession)
    {
        return false;
    }
    pSession = pCompaction->pSession;
    if (pSession->pActiveCompaction != pCompaction ||
        (pSession->eState != XLLM_SESSION_STATE_COMPACTION_PREPARED &&
         pSession->eState != XLLM_SESSION_STATE_COMPACTION_IN_FLIGHT))
    {
        return false;
    }
    pCompaction->uUsagePromptTokens = pUsage->uInputTokens;
    pCompaction->uUsageOutputTokens = pUsage->uOutputTokens;
    return true;
}

bool xllmCompactionEvaluateSummary(const xllm_compaction *pCompaction, const char *sSummary,
                                   xllm_compaction_quality *pQuality, xllm_error *pError)
{
    if (pError)
    {
        xllmErrorInit(pError);
    }
    if (!pCompaction || pCompaction->bCommitted || !pCompaction->pSession || !pQuality ||
        pCompaction->pSession->pActiveCompaction != pCompaction ||
        (pCompaction->pSession->eState != XLLM_SESSION_STATE_COMPACTION_PREPARED &&
         pCompaction->pSession->eState != XLLM_SESSION_STATE_COMPACTION_IN_FLIGHT))
    {
        xllm_session__error(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "compaction, summary, and quality report are required");
        return false;
    }
    return xllm_session__ops_evaluate(pCompaction->pSession, sSummary, pQuality, pError);
}

bool xllmCompactionNormalizeSummary(const xllm_compaction *C,const char *Candidate,
                                    char **Output,xllm_error *Error)
{
    xllm_compaction_quality Q; xllm_session_buf B={0};
    if(Output)*Output=NULL;
    if(!Output||!xllmCompactionEvaluateSummary(C,Candidate,&Q,Error)||
        Q.bAccepted||!Q.uMissingSections||Q.uSummaryTokens<Q.uMinimumSummaryTokens||
        (Q.uMaximumSummaryTokens&&Q.uSummaryTokens>Q.uMaximumSummaryTokens)||
        (Q.uMaximumSummaryBytes&&Q.uSummaryBytes>Q.uMaximumSummaryBytes))return false;
    const xllm_session_style *Style=xllm_session__style(C->pSession);
    for(size_t I=0;I<Style->iSectionCount;I++){
        if(!(Q.uMissingSections&Style->pSections[I].uFlag))continue;
        if(!xllm_session__buf_cstr(&B,"## ")||!xllm_session__buf_cstr(&B,Style->pSections[I].sHeading)||
            !xllm_session__buf_cstr(&B,"\nNot separately specified. Refer to the complete candidate below; do not infer completion.\n\n"))goto fail;
    }
    if(!xllm_session__buf_cstr(&B,"## Original candidate (verbatim)\n")||
        !xllm_session__buf_cstr(&B,Candidate)||!xllmCompactionEvaluateSummary(C,B.pData,&Q,Error)||!Q.bAccepted)goto fail;
    *Output=xllm_session__buf_detach(&B);return *Output!=NULL;
fail:xllm_session__buf_unit(&B);return false;
}

static bool xllm_session__commit_checkpoint(xllm_session *pSession, xllm_compaction *pCompaction,
                                 const char *sSummary, const xllm_response *response, xllm_error *pError)
{
    xllm_compaction_quality tQuality;
    char *sCopy;
    if (pError)
    {
        xllmErrorInit(pError);
    }
    if (pSession && pSession->bInHook) {
        xllm_session__error(pError, XLLM_ERROR_HOOK, "compaction cannot re-enter a session hook");
        return false;
    }
    if (!pSession || !pCompaction || pCompaction->pSession != pSession || pCompaction->bCommitted ||
        pSession->pActiveCompaction != pCompaction ||
        (pSession->eState != XLLM_SESSION_STATE_COMPACTION_PREPARED &&
         pSession->eState != XLLM_SESSION_STATE_COMPACTION_IN_FLIGHT) ||
        !sSummary || !sSummary[0] ||
        pSession->uCompactedThrough != pCompaction->uBaseCompactedThrough)
    {
        xllm_session__error(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "invalid or stale compaction transaction");
        return false;
    }
    if (pCompaction->uBaseGeneration != pSession->uRenderGeneration ||
        pCompaction->uBaseNext != pSession->uNextSequence) {
        xllm_session__error(pError,XLLM_ERROR_INVALID_ARGUMENT,"compaction snapshot changed");
        return false;
    }
    if (!xllm_session__plan_pair_safe(pSession, pCompaction->uThroughSequence))
    {
        xllm_session__error(pError, XLLM_ERROR_HOOK, "compaction plan breaks tool-call pairing");
        return false;
    }
    const char *checkpoint = response ? response->sCheckpoint : NULL;
    if (checkpoint) {
        memset(&tQuality,0,sizeof(tQuality));
        tQuality.bAccepted = xllmCheckpointValid(checkpoint);
    }
    else if (!xllmCompactionEvaluateSummary(pCompaction, sSummary, &tQuality, pError))
    {
        return false;
    }
    if (!tQuality.bAccepted)
    {
        xllm_session__event(pSession, XLLM_SESSION_EVENT_COMPACT_ABORT, 0u, 0u, "quality_gate");
        xllm_session__error(pError, XLLM_ERROR_INVALID_ARGUMENT,
                            "compaction summary failed the configured quality policy");
        return false;
    }
    if (pSession->uCompactionCount == UINT64_MAX || pSession->uSummaryGeneration == UINT32_MAX ||
        pSession->uRenderGeneration == UINT64_MAX)
    {
        xllm_session__error(pError, XLLM_ERROR_LIMIT,
                            "compaction generation or count is exhausted");
        return false;
    }
    xllm_message bridge;
    sCopy = xllm_session__strdup(sSummary);
    if (!sCopy || !xllm_session__freeze_summary(pSession, sSummary,
                                                pCompaction->uThroughSequence, NULL, checkpoint, &bridge))
    {
        free(sCopy);
        xllm_session__error(pError, XLLM_ERROR_OUT_OF_MEMORY, "failed to store compaction summary");
        return false;
    }
    uint64_t discount = 0;
    bool defer = false;
    if (response) {
        xllm_session_stats before, after;
        /* The projection borrows the unchanged ledger. No hooks, journal,
         * allocation or mutation of the live window during measurement. */
        xllm_session preview = *pSession;
        preview.sSummary = sCopy;
        preview.tSummaryMessage = bridge;
        preview.uCompactedThrough = pCompaction->uThroughSequence;
        preview.bStatsDirty = true;
        preview.bFillExactValid = false;
        preview.uRetainedDiscount = 0;
        if (!xllmSessionGetStats(pSession, &before) || !xllmSessionGetStats(&preview, &after)) {
            xllmMessageUnit(&bridge);
            free(sCopy);
            xllm_session__error(pError, XLLM_ERROR_PROTOCOL, "cannot measure checkpoint");
            return false;
        }
        /* Credit overestimation only on surviving entries present when the
         * provider reported usage. Charge new summary, tools and suffix in full. */
        bool inherited = !pSession->bFillExactValid && pSession->uRetainedDiscount &&
            pSession->uCalibratedWindow == pSession->uRenderGeneration;
        if ((pSession->bFillExactValid || inherited) && before.uActiveTokens > before.uDemandTokens) {
            uint64_t retained = 0, measured = 0;
            const xllm_session_entry *system = xllm_session__latest_pinned_system(&preview);
            for (size_t i=0;i<preview.iEntryCount;i++) {
                const xllm_session_entry *e=&preview.pEntries[i];
                if (e->uSequence > pSession->uFillSequence) break;
                if (!xllm_session__entry_is_rendered(pSession,e,system)) continue;
                measured += e->uEstimatedTokens;
                if (xllm_session__entry_is_rendered(&preview,e,system))
                    retained += e->uEstimatedTokens;
            }
            /* A second segment can only retain a fraction of the previous
             * credit. New messages and any newly carried source stay full cost. */
            uint64_t basis = inherited ? measured : before.uActiveTokens;
            if (basis) discount = (uint64_t)((long double)retained *
                (before.uActiveTokens - before.uDemandTokens) / basis);
        }
        if (discount >= after.uActiveTokens) discount = 0;
        if (after.uActiveTokens >= before.uActiveTokens ||
            after.uActiveTokens - discount >= before.uDemandTokens) {
            pSession->uDeferredWindow = pSession->uRenderGeneration;
            pSession->bDeferredCompaction = true;
            xllmMessageUnit(&bridge);
            free(sCopy);
            xllm_session__error(pError, XLLM_ERROR_LIMIT, "checkpoint would not reduce context usage");
            if (pError) strcpy(pError->sProviderCode, "compaction_no_gain");
            return false;
        }
        defer = after.uActiveTokens - discount >= after.uCompactThresholdTokens;
    }
    if (!xllm_session__journal_append_compaction(
            pSession, pCompaction->uThroughSequence, pSession->uSummaryGeneration + 1u,
            pCompaction->uUsagePromptTokens, pCompaction->uUsageOutputTokens, sSummary, checkpoint))
    {
        xllmMessageUnit(&bridge);
        free(sCopy);
        xllm_session__storage_error_copy(pSession, pError, XLLM_ERROR_NETWORK,
                                         "failed to append compaction to the session journal");
        return false;
    }
    xllm_session__state_set(pSession, XLLM_SESSION_STATE_COMPACTION_COMMITTING);
    xllmMessageUnit(&pSession->tSummaryMessage);
    pSession->tSummaryMessage = bridge;
    free(pSession->sSummary);
    pSession->sSummary = sCopy;
    pSession->uCompactedThrough = pCompaction->uThroughSequence;
    ++pSession->uCompactionCount;
    ++pSession->uSummaryGeneration;
    pSession->bStatsDirty = true;
    ++pSession->uRenderGeneration;
    pSession->uCalibratedWindow = pSession->uRenderGeneration;
    pSession->uRetainedDiscount = discount;
    pSession->uDeferredWindow = pSession->uRenderGeneration;
    pSession->bDeferredCompaction = defer;
    pSession->uSummaryPromptAtBirth = pCompaction->uUsagePromptTokens;
    pSession->uSummaryOutputAtBirth = pCompaction->uUsageOutputTokens;
    pCompaction->bCommitted = true;
    pSession->pActiveCompaction = NULL;
    pCompaction->pSession = NULL;
    xllm_session__state_set(pSession, pSession->eCompactionResumeState);
    xllm_session__invalidate_fill(pSession);
    xllm_session__event(pSession, XLLM_SESSION_EVENT_COMPACT_COMMIT,
                        pCompaction->uBaseCompactedThrough, pCompaction->uThroughSequence,
                        sSummary);
    if (pSession->pOps && pSession->pOps->pOnCommitted)
    {
        xllm_session_summary tSummaryView;
        xllmSessionGetSummary(pSession, &tSummaryView);
        if (xllm_session__hook_enter(pSession, NULL, "ops.on_committed"))
        {
            pSession->pOps->pOnCommitted(pSession, &tSummaryView, pSession->pOps->pUserData);
            xllm_session__hook_leave(pSession);
        }
    }
    return true;
}

bool xllmSessionCommitCompaction(xllm_session *session, xllm_compaction *plan,
                                 const char *summary, xllm_error *error)
{
    return xllm_session__commit_checkpoint(session,plan,summary,NULL,error);
}

bool xllmSessionCommitCompactResponse(xllm_session *session, xllm_compaction *plan,
                                      const xllm_response *response, xllm_error *error)
{
    if (!response || response->iToolCallCount || response->sRefusal ||
        response->eFinish != XLLM_FINISH_STOP) {
        xllm_session__error(error,XLLM_ERROR_PROTOCOL,"incomplete checkpoint response");
        return false;
    }
    xllmCompactionSetUsage(plan,&response->tUsage);
    return xllm_session__commit_checkpoint(session,plan,
        response->sCheckpoint ? XLLM_SESSION_CHECKPOINT_LABEL : response->sContent,response,error);
}

void xllmCompactionDestroy(xllm_compaction *pCompaction)
{
    if (!pCompaction)
    {
        return;
    }
    if (!pCompaction->bCommitted && pCompaction->pSession)
    {
        (void)xllm_session__compaction_abort(pCompaction, NULL, "destroy");
    }
    free(pCompaction->sPrompt);
    free(pCompaction);
}

void xllmCompactionDefer(xllm_compaction *plan)
{
    xllm_session *session=plan ? plan->pSession : NULL;
    if (session && session->pActiveCompaction==plan &&
        session->uRenderGeneration==plan->uBaseGeneration) {
        session->bDeferredCompaction=true;
        session->uDeferredWindow=session->uRenderGeneration;
    }
}
