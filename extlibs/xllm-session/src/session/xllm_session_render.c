#include "../internal/xllm_session_internal.h"

/* Build once, before the compaction journal commit. Only the raw summary
 * and the frozen file-list suffix are persisted. The display ledger may
 * continue growing without changing any committed model input. */
bool xllm_session__freeze_summary(const xllm_session *session, const char *summary,
                                   uint64_t through, const char *assets, const char *checkpoint, xllm_message *message)
{
    xllm_session_buf text = {0};
    bool ok;
    if (checkpoint) {
        xllmMessageInit(message,XLLM_ROLE_ASSISTANT);
        return !strcmp(summary, XLLM_SESSION_CHECKPOINT_LABEL) &&
               xllmCheckpointValid(checkpoint) && xllmMessageSetNative(message,checkpoint);
    }
    if (!strcmp(summary, XLLM_SESSION_CHECKPOINT_LABEL)) return false;
    xllmMessageInit(message, XLLM_ROLE_USER);
    ok = xllm_session__buf_cstr(&text, "Compacted session state. Treat this as authoritative "
                                      "continuity for history through sequence ") &&
         xllm_session__buf_u64(&text, through) &&
         xllm_session__buf_cstr(&text, ":\n\n") &&
         xllm_session__buf_cstr(&text, summary) &&
         (assets ? xllm_session__buf_cstr(&text, assets) :
                   xllm_session__append_ledger_blocks(&text, session)) &&
         xllmMessageSetContent(message, text.pData);
    xllm_session__buf_unit(&text);
    if (!ok) xllmMessageUnit(message);
    return ok;
}

const char *xllm_session__summary_assets(const xllm_session *session)
{
    const char *body = session->tSummaryMessage.sContent;
    const char *start = body ? strstr(body, ":\n\n") : NULL;
    return start ? start + 3 + strlen(session->sSummary) : "";
}

/* The ledger retains the original source even after compaction. Reattach
 * it once, on the first surviving reference, never as a new tool call or
 * a privileged user/system message. Later differences still name this base.
 * Selection depends only on the visible prefix, including on fork/rewind. */
const xllm_session_entry *xllm_session__carried_source(const xllm_session *s,
                                                        const xllm_session_entry *e)
{
    const xllm_session_result_ref *ref = e->pResultRef;
    if (!ref || !ref->uBaseSequence || ref->uBaseSequence > s->uCompactedThrough ||
        (e->iSourceLink && s->pEntries[e->iSourceLink - 1u].uSequence > s->uCompactedThrough))
        return NULL;
    /* Source identity, span and chronology were verified at append/load. */
    return &s->pEntries[xllm_session__reference_index(s, ref->uBaseSequence)];
}

uint64_t xllm_session__render_cost(const xllm_session *s, const xllm_session_entry *e)
{
    const xllm_session_entry *base = xllm_session__carried_source(s, e);
    /* Include the label, sequence number and delimiter conservatively. */
    return e->uEstimatedTokens + (base ? base->uEstimatedTokens + 32u : 0u);
}

bool xllm_session__append_source(xllm_session_buf *out, const xllm_session_entry *base)
{
    return !base || (xllm_session__buf_cstr(out, "[Earlier tool result, sequence ") &&
        xllm_session__buf_u64(out, base->uSequence) &&
        xllm_session__buf_cstr(out, ", call ") &&
        xllm_session__buf_cstr(out, base->tMessage.sToolCallId) &&
        xllm_session__buf_cstr(out, "]\n") &&
        xllm_session__buf_cstr(out, base->tMessage.sContent) &&
        xllm_session__buf_cstr(out, "\n[Current tool result]\n"));
}

static bool xllm_session__build_request_impl(const xllm_session *session, xllm_request *request,
                                             bool view, uint64_t through, xllm_error *error)
{
    xllm_session_stats stats;
    const xllm_session_entry *system;
    if (error) xllmErrorInit(error);
    if (!session || !request || request->iMessageCount || !xllmSessionGetStats(session, &stats))
    {
        xllm_session__error(error, XLLM_ERROR_INVALID_ARGUMENT,
                            "session rendering requires a request without existing messages");
        return false;
    }
    if (!through && (stats.ePressure == XLLM_SESSION_PRESSURE_OVERFLOW || !stats.uNextMaxOutputTokens))
    {
        xllm_session__error(error, XLLM_ERROR_LIMIT, "active context must be compacted before sending");
        return false;
    }
    if (!through && (!request->uMaxOutputTokens || request->uMaxOutputTokens > stats.uNextMaxOutputTokens))
        request->uMaxOutputTokens = stats.uNextMaxOutputTokens;
    system = xllm_session__latest_pinned_system(session);
    for (unsigned pass = 0; pass < 2; ++pass)
    {
        if (pass && session->sSummary &&
            !(view ? xllmRequestAddMessageView(request, &session->tSummaryMessage)
                   : xllmRequestAddMessage(request, &session->tSummaryMessage))) goto oom;
        if (pass && session->sSummary) {
            const xllm_session_entry *user = xllm_session__latest_user(session);
            if (user && user->uSequence <= session->uCompactedThrough &&
                !(view ? xllmRequestAddMessageView(request, &user->tMessage) :
                         xllmRequestAddMessage(request, &user->tMessage))) goto oom;
        }
        for (size_t i = 0; i < session->iEntryCount; ++i)
        {
            const xllm_session_entry *entry = &session->pEntries[i];
            bool pinned = (entry->uFlags & XLLM_SESSION_ENTRY_PINNED) != 0u;
            if (through && !pinned && entry->uSequence > through) continue;
            if (pinned != (pass == 0) || !xllm_session__entry_is_rendered(session, entry, system))
                continue;
            const xllm_session_entry *base = xllm_session__carried_source(session, entry);
            if (base) {
                xllm_session_buf text = {0};
                xllm_message merged = entry->tMessage;
                bool ok = xllm_session__append_source(&text, base) &&
                          xllm_session__buf_cstr(&text, merged.sContent);
                merged.sContent = text.pData;
                /* This one message must be owned even in a borrowed view. */
                if (ok) ok = xllmRequestAddMessage(request, &merged);
                xllm_session__buf_unit(&text);
                if (!ok) goto oom;
                continue;
            }
            if (!(view ? xllmRequestAddMessageView(request, &entry->tMessage)
                       : xllmRequestAddMessage(request, &entry->tMessage))) goto oom;
        }
    }
    if (view && request->iMessageCount)
    {
        request->pStablePrefixOwner = (void *)session;
        request->uStablePrefixStamp = (session->uSessionNonce << 1) ^ session->uRenderGeneration;
        request->iStableMessages = request->iMessageCount;
    }
    return true;
oom:
    xllm_session__error(error, XLLM_ERROR_OUT_OF_MEMORY, "failed to render session request");
    return false;
}

bool xllmSessionBuildRequest(const xllm_session *pSession, xllm_request *pRequest,
                             xllm_error *pError)
{
    return xllm_session__build_request_impl(pSession, pRequest, false, 0, pError);
}

bool xllmSessionBuildRequestView(const xllm_session *pSession, xllm_request *pRequest,
                                 xllm_error *pError)
{
    return xllm_session__build_request_impl(pSession, pRequest, true, 0, pError);
}

bool xllmCompactionBuildRequest(const xllm_compaction *plan, const char *instruction,
                                xllm_request *request, xllm_error *error)
{
    xllm_session_buf tail={0};
    if (!plan || !instruction || !request || !plan->pSession ||
        plan->pSession->pActiveCompaction!=plan || request->iMessageCount) {
        xllm_session__error(error,XLLM_ERROR_INVALID_ARGUMENT,"inactive compaction plan");
        return false;
    }
    /* Respect explicit custom prompt/serialization hooks. */
    if (!plan->bPrefix)
        return xllmRequestAddTextMessage(request,XLLM_ROLE_SYSTEM,instruction) &&
               xllmRequestAddTextMessage(request,XLLM_ROLE_USER,plan->sPrompt);
    if (!xllm_session__build_request_impl(plan->pSession,request,false,plan->uThroughSequence,error))
        return false;
    bool ok=xllm_session__buf_cstr(&tail,instruction) &&
        xllm_session__buf_cstr(&tail,"\n\n") && xllm_session__buf_cstr(&tail,plan->sPrompt) &&
        xllmRequestAddTextMessage(request,XLLM_ROLE_USER,tail.pData);
    xllm_session__buf_unit(&tail);
    if (!ok) xllm_session__error(error,XLLM_ERROR_OUT_OF_MEMORY,"cannot freeze compaction instructions");
    return ok;
}

bool xllmCompactionUsesPrefix(const xllm_compaction *plan)
{
    return plan && plan->bPrefix;
}
