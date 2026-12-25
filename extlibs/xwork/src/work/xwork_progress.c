#include "../internal/xwork_internal.h"

/* Workers fingerprint raw outcomes before view shortening. Only the run
 * thread reads or changes the progress window, in model call order. */
static bool xwork__observation_key(xwork_observation_key *key, const char *tool,
                                   const char *target, const char *value)
{
    xsha256 hash;
    xrtSha256Init(&hash);
    return xrtSha256Update(&hash, tool, strlen(tool)+1u) &&
        xrtSha256Update(&hash, target, strlen(target)+1u) &&
        xrtSha256Final(&hash, key->target) && xrtSha256(value, strlen(value), key->value);
}

static void xwork__observation_command(xvalue* Result)
{
    xrtValueObjectRemove(Result,XRT_STR_LITERAL("duration_ms"));
    /* A fresh output artifact is allocated even for identical stdout. */
    const char *Streams[]={"stdout","stderr"};
    for (size_t i=0;i<2;++i) {
        xvalue* Stream=xrtValueObjectEdit(Result,xrtStrView(Streams[i]));
        if (!Stream) continue;
        xrtValueObjectRemove(Stream,XRT_STR_LITERAL("path"));
        xrtValueObjectRemove(Stream,XRT_STR_LITERAL("native_path"));
    }
}

/* The built-in read tool echoes the requested byte budget in its footer.
 * Keep the actual next offset and all file data in the comparison. */
static char* xwork__observation_page(const char *Output)
{
    const char *Tail=Output+strlen(Output);
    if (Tail-Output<2 || memcmp(Tail-2,"]\n",2)) return NULL;
    const char *Digits=Tail-2;
    while (Digits>Output && Digits[-1]>='0' && Digits[-1]<='9') --Digits;
    static const char Field[]=", max_bytes=";
    size_t N=sizeof(Field)-1;
    if ((size_t)(Digits-Output)<N || memcmp(Digits-N,Field,N)) return NULL;
    const char *Line=Digits-N;
    while (Line>Output && Line[-1]!='\n') --Line;
    if (strstr(Line,"[truncated: more content remains; continue with offset=")!=Line) return NULL;
    return xrtStrDupN(Output,(size_t)(Digits-Output));
}

void xwork__observe(xwork_observation *out, const xllm_tool_call *call,
                    const xwork_tool_entry *tool, const xwork_tool_output *result)
{
    if (!tool || !result->bSuccess || !result->sContent || result->iImageSize) return;
    const char *name = tool->sName;
    bool command = !strcmp(name, "exec");
    bool read = !strcmp(name, "read");
    bool poll = !strcmp(name, "wait") || !strcmp(name, "status");
    if (!result->bUnchanged && !command && !poll &&
        (tool->uEffects & (XWORK_TOOL_EFFECT_WORKSPACE_WRITE | XWORK_TOOL_EFFECT_PROCESS |
                           XWORK_TOOL_EFFECT_AGENT_DELEGATION | XWORK_TOOL_EFFECT_SCHEDULE))) {
        out->action = true;
        return;
    }
    xerror *saved = xrtTakeError();
    const char *args = call->sArgumentsJson ? call->sArgumentsJson : "{}";
    xvalue *fields = xrtJsonParse(xrtStrView(args));
    if (fields && read) {
        xrtValueObjectRemove(fields, XRT_STR_LITERAL("max_bytes"));
        xrtValueObjectRemove(fields, XRT_STR_LITERAL("max_lines"));
    }
    char *target = fields ? xrtJsonStringify(fields, false, NULL) : NULL;
    xvalue *parsed = command ? xrtJsonParse(xrtStrView(result->sContent)) : NULL;
    if (parsed) xwork__observation_command(parsed);
    char *text = parsed ? xrtJsonStringify(parsed, false, NULL) :
        read ? xwork__observation_page(result->sContent) : NULL;
    if (poll && strlen(result->sContent) <= 65536u)
        out->poll = xwork__strdup(result->sContent);
    out->valid = xwork__observation_key(&out->key, name, target ? target : args,
        result->bUnchanged ? "unchanged" : text ? text : result->sContent);
    xrtFree(text);
    xrtFree(target);
    xrtValueRelease(parsed);
    xrtValueRelease(fields);
    xrtClearError();
    if (saved) xrtSetErrorTake(saved);
}

typedef struct xwork_progress_batch {
    xsha256 hash;
    bool observed, fresh, action;
    uint64_t pending[32];
    size_t pendingCount;
} xwork_progress_batch;

static void xwork__record_observation(xwork_progress *state, xwork_progress_batch *batch,
                                      const xwork_observation_key *key)
{
    batch->observed = true;
    xrtSha256Update(&batch->hash, key->target, 32u);
    xrtSha256Update(&batch->hash, key->value, 32u);
    for (size_t i = 0; i < state->count; ++i) {
        xwork_observation_key *old = &state->history[i];
        if (memcmp(old->target, key->target, 32u)) continue;
        if (memcmp(old->value, key->value, 32u)) {
            *old = *key;
            batch->fresh = true;
        }
        return;
    }
    const size_t capacity = sizeof(state->history)/sizeof(state->history[0]);
    state->history[state->next] = *key;
    state->next = (state->next+1u) % capacity;
    if (state->count < capacity) ++state->count;
    batch->fresh = true;
}

/* Recognize the same task through wait or status. Never wait for IDs taken
 * from model arguments, only those returned by the scoped runtime. */
static bool xwork__observe_poll(xwork_progress *state, xwork_progress_batch *batch, xvalue *report)
{
    bool ready = false;
    const xvalue *tasks = xwork__json_get(report, "tasks");
    size_t count = tasks ? xrtValueCount(tasks) : 1u;
    if (!count || count > 32u || (tasks && !xrtValueGetBool(xwork__json_get(report, "ready"), &ready)))
        return false;
    for (size_t i=0; i<count; ++i) {
        const xvalue *item = tasks ? xrtValueArrayGet(tasks, i) : report;
        const xvalue *id = xrtValueObjectGet(item, XRT_STR_LITERAL("task_id"));
        uint64_t task = 0;
        int64_t n;
        bool finished = false;
        if (!xrtValueGetUInt(id, &task) && xrtValueGetInt(id, &n) && n>0) task = (uint64_t)n;
        if (!task || !xrtValueGetBool(xrtValueObjectGet(item, XRT_STR_LITERAL("finished")), &finished))
            return false;
        char name[32];
        snprintf(name, sizeof(name), "%llu", (unsigned long long)task);
        char *value = xrtJsonStringify(item, false, NULL);
        xwork_observation_key key;
        bool valid = value && xwork__observation_key(&key, "status", name, value);
        xrtFree(value);
        if (!valid) return false;
        xwork__record_observation(state, batch, &key);
        if (!ready && !finished && batch->pendingCount < 32u) {
            size_t j=0;
            while (j < batch->pendingCount && batch->pending[j] != task) ++j;
            if (j == batch->pendingCount) batch->pending[batch->pendingCount++] = task;
        }
    }
    return true;
}

xwork_result xwork__progress_batch(xwork_agent *agent, xwork_progress *state,
    const xwork_tool_batch_output *outputs, size_t count, uint64_t started,
    bool *warn, xwork_run_result *run, xwork_error *error)
{
    uint32_t limit = agent->uRepeatedToolBatchLimit;
    *warn = false;
    if (limit == UINT32_MAX) return XWORK_RESULT_OK;
    xwork_progress_batch batch = {0};
    xrtSha256Init(&batch.hash);
    for (size_t i=0; i<count; ++i) {
        const xwork_observation *sample = &outputs[i].observation;
        if (sample->action) batch.action = true;
        if (sample->poll) {
            xerror *saved = xrtTakeError();
            xvalue *report = xrtJsonParse(xrtStrView(sample->poll));
            bool handled = report && xwork__observe_poll(state, &batch, report);
            xrtValueRelease(report);
            xrtClearError();
            if (saved) xrtSetErrorTake(saved);
            if (handled) continue;
        }
        if (sample->valid) xwork__record_observation(state, &batch, &sample->key);
    }
    if (!batch.observed && !batch.action) return XWORK_RESULT_OK;
    uint8 bytes[32];
    char digest[65] = {0};
    if (batch.observed && xrtSha256Final(&batch.hash, bytes))
        (void)xwork__source_digest(bytes, sizeof(bytes), digest);
    bool resumed = state->stopped[0] && !strcmp(state->stopped, digest);
    state->stopped[0] = 0;
    state->repeats = batch.action ? 0u : resumed && !batch.pendingCount ? limit :
        batch.fresh ? 0u : state->repeats + 1u;
    if (state->repeats && batch.pendingCount && agent->pRuntime) {
        uint64_t seconds = state->repeats >= 7u ? 60u : 1u << (state->repeats-1u);
        uint64_t until = started + seconds*1000000u;
        uint64_t deadline = xwork__active_deadline(agent);
        if (deadline && deadline < until) until = deadline;
        xwork_error wait;
        xworkErrorInit(&wait);
        xwork_result status = xworkRuntimeWaitTasks(agent->pRuntime, batch.pending, batch.pendingCount,
            XWORK_TASK_WAIT_ANY, until, xwork__active_cancel(agent), NULL, &wait);
        if (status == XWORK_RESULT_CANCELLED) {
            if (error) *error = wait;
            return status;
        }
        if (deadline && xllmClockUs() >= deadline) {
            xwork__set_error(error, XWORK_ERROR_TIMEOUT, "task deadline expired waiting for progress");
            return XWORK_RESULT_TIMEOUT;
        }
        if (status == XWORK_RESULT_OK) state->repeats = 0;
        if (status == XWORK_RESULT_TIMEOUT && state->repeats < 12u) return XWORK_RESULT_OK;
    }
    if (state->repeats < limit) {
        *warn = limit > 1u && state->repeats == limit / 2u;
        return XWORK_RESULT_OK;
    }
    memcpy(run->sStoppedBatch, digest, sizeof(digest));
    xwork__set_error(error, XWORK_ERROR_LOOP_GUARD,
        "Repeated tool results without progress. Review the completed steps and use a different approach.");
    if (error) strcpy(error->tModelError.sProviderCode, "repeated_results");
    return XWORK_RESULT_LIMIT;
}
