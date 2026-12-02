#include <xcron/scheduler.h>
#include <xrt/detail/wait.h>
#include <xrt/error.h>
#include <xrt/event_waiter.h>
#include <xrt/memory.h>
#include <math.h>
#include <string.h>

#if defined(XCRON_FEATURE_XCRON_SCHEDULER)

#define XCRON_NO_SLOT UINT32_MAX

typedef struct xcronslot {
    xcroncallback Callback;
    void* Context;
} xcronslot;

typedef struct xcronduejob {
    xtime Next;
    uint32 Serial;
    uint32 Slot;
} xcronduejob;

struct xcronscheduler {
    xcronexpression* Expressions;
    xcronslot* Jobs;
    xcronduejob* Heap;
    /* A live slot points into Heap. A vacant slot links the free list. */
    uint32* Positions;
    /* An ordered, equal-deadline heap remembers its other rule. For a
     * uniform wave this is the root's rule, and NULL means unverified. */
    const xcronexpression* WaveRule;
    uint32 Capacity;
    uint32 Count;
    uint32 Free;
    uint32 Serial;
    xcrondialect Dialect;
    bool Driving;
    bool HasWaiter;
    xevent Wake;
    xeventwaiter Waiter;
};

static bool xcronScheduleError(xerrkind Kind, cstr Message)
{
    xrtSetErrorInfo(Kind, "xrt.cron.scheduler", (int32)Kind, Message);
    return false;
}

static bool xcronScheduleOwner(xcronscheduler* S)
{
    if (!S) return xcronScheduleError(XERR_ARGUMENT, "scheduler required");
    if (S->Driving) return xcronScheduleError(XERR_STATE, "scheduler drive is active");
    return true;
}

static bool xcronScheduleEarlier(const xcronduejob* L, const xcronduejob* R)
{
    return L->Next < R->Next || (L->Next == R->Next && L->Serial < R->Serial);
}

static void xcronSchedulePlace(xcronscheduler* S, uint32 Position, xcronduejob Entry)
{
    S->Heap[Position] = Entry;
    S->Positions[Entry.Slot] = Position;
}

static void xcronScheduleUp(xcronscheduler* S, uint32 Position, xcronduejob Entry)
{
    while (Position) {
        uint32 Parent = (Position - 1) / 2;
        const xcronduejob* Other = &S->Heap[Parent];
        if (!xcronScheduleEarlier(&Entry, Other)) break;
        xcronSchedulePlace(S, Position, *Other);
        Position = Parent;
    }
    xcronSchedulePlace(S, Position, Entry);
}

static void xcronScheduleDown(xcronscheduler* S, uint32 Position, xcronduejob Entry)
{
    while (Position < S->Count / 2) {
        uint32 Child = Position * 2 + 1;
        if (Child + 1 < S->Count &&
            xcronScheduleEarlier(&S->Heap[Child + 1], &S->Heap[Child]))
            ++Child;
        const xcronduejob* Other = &S->Heap[Child];
        if (!xcronScheduleEarlier(Other, &Entry)) break;
        xcronSchedulePlace(S, Position, *Other);
        Position = Child;
    }
    xcronSchedulePlace(S, Position, Entry);
}

static void xcronScheduleRemoveSlot(xcronscheduler* S, uint32 Slot)
{
    uint32 Position = S->Positions[Slot];
    xcronduejob Last = S->Heap[--S->Count];
    if (Position < S->Count) {
        if (Position && xcronScheduleEarlier(&Last, &S->Heap[(Position - 1) / 2]))
            xcronScheduleUp(S, Position, Last);
        else
            xcronScheduleDown(S, Position, Last);
    }
    S->Expressions[Slot] = (xcronexpression){0};
    S->Jobs[Slot] = (xcronslot){0};
    S->Positions[Slot] = S->Free;
    S->Free = Slot;
    S->WaveRule = NULL;
}

XCRON_API bool xcronSchedulerCreate(size_t Capacity, xcrondialect Dialect, xcronscheduler** Output)
{
    size_t JobAlignment = _Alignof(xcronslot);
    if (!xrtMemRangeValid(Output, sizeof(*Output)) || !Capacity || Capacity >= UINT32_MAX ||
        Capacity > (SIZE_MAX - (JobAlignment - 1)) / (sizeof(xcronexpression) + sizeof(xcronslot)) ||
        Capacity > SIZE_MAX / (sizeof(xcronduejob) + sizeof(uint32)) ||
        (Dialect != XCRON_UNIX5 && Dialect != XCRON_SECONDS6))
        return xcronScheduleError(XERR_ARGUMENT, "invalid scheduler capacity, dialect or output");

    xcronscheduler* S = xrtCalloc(1, sizeof(*S));
    if (!S) return false;
    /* Keep callbacks contiguous while retaining one allocation for the slots. */
    size_t RuleBytes = Capacity * sizeof(*S->Expressions);
    size_t JobOffset = (RuleBytes + JobAlignment - 1) & ~(JobAlignment - 1);
    S->Expressions = xrtCalloc(1, JobOffset + Capacity * sizeof(*S->Jobs));
    if (S->Expressions) {
        S->Jobs = (xcronslot*)((unsigned char*)S->Expressions + JobOffset);
        S->Heap = xrtMalloc(Capacity * (sizeof(*S->Heap) + sizeof(*S->Positions)));
    }
    if (!S->Heap || !xrtEventInit(&S->Wake, false, false)) {
        xrtFree(S->Heap);
        xrtFree(S->Expressions);
        xrtFree(S);
        return false;
    }
    S->Positions = (uint32*)(S->Heap + Capacity);
    S->Capacity = (uint32)Capacity;
    S->Dialect = Dialect;
    for (uint32 I = 0; I < S->Capacity; ++I)
        S->Positions[I] = I + 1;
    S->Positions[Capacity - 1] = XCRON_NO_SLOT;
    *Output = S;
    return true;
}

XCRON_API bool xcronSchedulerAdd(xcronscheduler* S, xstrview Text, xcroncallback Callback,
    void* Context, xcronjobid* Output)
{
    if (!xcronScheduleOwner(S)) return false;
    if (!Callback || !xrtMemRangeValid(Output, sizeof(*Output)) ||
        xrtMemRangesOverlap(Text.Data, Text.Size, Output, sizeof(*Output)))
        return xcronScheduleError(XERR_ARGUMENT, "invalid scheduler callback or job output");
    if (S->Free == XCRON_NO_SLOT || S->Serial == UINT32_MAX)
        return xcronScheduleError(XERR_RANGE, "scheduler job capacity or identifier limit reached");

    xcronexpression Expression;
    if (!xcronExpressionCompile(Text, S->Dialect, &Expression, NULL)) return false;
    xtime Now = xrtNow();
    if (!Now) return xcronScheduleError(XERR_IO, "wall clock unavailable");
    xtime Next;
    xcroncalendarstatus Search = xcronCalendarNext(&Expression, Now, INT64_MAX,
        XCRON_SEARCH_EXCLUSIVE, &Next, NULL);
    if (Search == XCRON_CALENDAR_ERROR) return false;
    if (Search != XCRON_CALENDAR_FOUND)
        return xcronScheduleError(XERR_RANGE, "cron expression has no future occurrence");

    uint32 Slot = S->Free;
    S->Free = S->Positions[Slot];
    uint32 Serial = ++S->Serial;
    S->Expressions[Slot] = Expression;
    S->Jobs[Slot] = (xcronslot){Callback, Context};
    xcronScheduleUp(S, S->Count++, (xcronduejob){Next, Serial, Slot});
    S->WaveRule = NULL;
    *Output = ((uint64)Serial << 32) | ((uint64)Slot + 1);
    return true;
}

XCRON_API bool xcronSchedulerRemove(xcronscheduler* S, xcronjobid Job)
{
    if (!xcronScheduleOwner(S)) return false;
    uint32 Slot = (uint32)Job - 1;
    uint32 Serial = (uint32)(Job >> 32);
    if (Slot >= S->Capacity || !Serial)
        return xcronScheduleError(XERR_ARGUMENT, "unknown scheduler job");
    uint32 Position = S->Positions[Slot];
    if (Position >= S->Count || S->Heap[Position].Slot != Slot || S->Heap[Position].Serial != Serial)
        return xcronScheduleError(XERR_ARGUMENT, "unknown scheduler job");
    xcronScheduleRemoveSlot(S, Slot);
    return true;
}

typedef struct xcronnext {
    const xcronexpression* Rule;
    xtime Next;
} xcronnext;

static bool xcronScheduleMatches(const xcronexpression* Known, const xcronexpression* Rule)
{
    return Known && Known->Flags == Rule->Flags &&
        !memcmp(Known->Fields, Rule->Fields, sizeof(Rule->Fields));
}

static bool xcronScheduleCommonNext(const xcronexpression* Rule, xtime Now, xtime Expected, xcronnext* Second)
{
    xtime Next;
    if (xcronCalendarNext(Rule, Now, INT64_MAX, XCRON_SEARCH_EXCLUSIVE, &Next, NULL) != XCRON_CALENDAR_FOUND)
        return false;
    /* The heap path can reuse this lookup if the two rules diverge. */
    *Second = (xcronnext){Rule, Next};
    return Next == Expected;
}

static bool xcronScheduleOrderedWave(xcronscheduler* S, xtime Now, xcronnext First, xcronnext* Second)
{
    const xcronexpression* WaveRule = S->WaveRule;
    if (WaveRule) {
        if (xcronScheduleCommonNext(WaveRule, Now, First.Next, Second)) return true;
        S->WaveRule = NULL;
        return false;
    }
    xtime Due = S->Heap[0].Next;
    if (S->Heap[S->Count - 1].Next != Due) return false;
    uint32 Serial = S->Heap[0].Serial;
    for (uint32 I = 1; I < S->Count; ++I) {
        const xcronduejob* Entry = &S->Heap[I];
        if (Entry->Next != Due || Entry->Serial <= Serial) return false;
        Serial = Entry->Serial;
        const xcronexpression* Rule = &S->Expressions[Entry->Slot];
        if (xcronScheduleMatches(First.Rule, Rule)) continue;
        if (Second->Rule) {
            if (!xcronScheduleMatches(Second->Rule, Rule)) return false;
            continue;
        }
        if (!xcronScheduleCommonNext(Rule, Now, First.Next, Second)) return false;
    }
    S->WaveRule = Second->Rule ? Second->Rule : First.Rule;
    return true;
}

static xcronschedulestatus xcronScheduleDue(xcronscheduler* S, xtime Now, xcronpoll* Result)
{
    xcronpoll Report = {0};
    xcronnext Recent = {0}, Earlier = {0};
    while (S->Count) {
        xcronduejob Entry = S->Heap[0];
        if (Entry.Next > Now) break;
        const xcronexpression* Rule = &S->Expressions[Entry.Slot];
        const xcronslot* Job = &S->Jobs[Entry.Slot];
        xcroncallback Callback = Job->Callback;
        void* Context = Job->Context;
        /* Now and the scheduler dialect are fixed for the wave. Pending
         * expressions stay immutable while callbacks run. */
        xcronnext Match = Recent;
        if (!xcronScheduleMatches(Match.Rule, Rule)) {
            Match = Earlier;
            if (!xcronScheduleMatches(Match.Rule, Rule)) {
                xcroncalendarstatus Search = xcronCalendarNext(Rule, Now, INT64_MAX,
                    XCRON_SEARCH_EXCLUSIVE, &Match.Next, NULL);
                if (Search == XCRON_CALENDAR_ERROR) return XCRON_SCHEDULE_ERROR;
                Match.Rule = Search == XCRON_CALENDAR_FOUND ? Rule : NULL;
            }
            if (Match.Rule) {
                Earlier = Recent;
                Recent = Match;
            }
        }
        bool FirstDispatched = false;
        if (Match.Rule) {
            bool Ordered = false;
            if (!Report.Count && S->Count > 1) {
                Ordered = S->WaveRule == Match.Rule;
                if (!Ordered) {
                    /* Start the known first job before checking the rest of a cold wave. */
                    if (!S->WaveRule && S->Heap[S->Count - 1].Next == Entry.Next) {
                        Callback(Context);
                        FirstDispatched = true;
                    }
                    Ordered = xcronScheduleOrderedWave(S, Now, Match, &Earlier);
                }
            }
            if (Ordered) {
                /* Equal next deadlines preserve the verified order for this wave. */
                if (FirstDispatched) S->Heap[0].Next = Match.Next;
                for (uint32 I = FirstDispatched; I < S->Count; ++I) {
                    S->Heap[I].Next = Match.Next;
                    const xcronslot* Pending = &S->Jobs[S->Heap[I].Slot];
                    Pending->Callback(Pending->Context);
                }
                Report.Count = S->Count;
                break;
            }
            Entry.Next = Match.Next;
            xcronScheduleDown(S, 0, Entry);
        } else {
            xcronScheduleRemoveSlot(S, Entry.Slot);
        }
        ++Report.Count;
        if (!FirstDispatched) Callback(Context);
    }
    if (S->Count) {
        Report.HasNext = true;
        Report.Next = S->Heap[0].Next;
    }
    *Result = Report;
    return Report.Count ? XCRON_SCHEDULE_DISPATCHED : XCRON_SCHEDULE_IDLE;
}

static double xcronScheduleDeadline(double Sample, uint64 DelayMs, uint32 SubNs)
{
    double Delay = (double)(DelayMs / 1000) + (double)(DelayMs % 1000) * 0.001;
    return Sample + (Delay - (double)SubNs * 1e-9);
}

static xcronschedulestatus xcronScheduleDrive(xcronscheduler* S, int64 Timeout,
    bool Wait, xcronpoll* Output)
{
    if (!xcronScheduleOwner(S)) return XCRON_SCHEDULE_ERROR;
    if ((Output && !xrtMemRangeValid(Output, sizeof(*Output))) || Timeout < XRT_WAIT_FOREVER) {
        xcronScheduleError(XERR_ARGUMENT, "invalid scheduler timeout or output");
        return XCRON_SCHEDULE_ERROR;
    }

    S->Driving = true;
    bool Blocking = Wait && Timeout != 0;
    /* Take the monotonic anchor before UTC. A pause after the UTC sample
     * must not extend the absolute deadline. Recheck UTC after every expiry. */
    double Sample = Blocking && (Timeout > 0 || S->Count) ? xrtTimer() : 0;
    xcronpoll Report;
    xcronschedulestatus Status = XCRON_SCHEDULE_ERROR;
    if (Timeout > 0 && !isfinite(Sample)) goto Done;
    double Limit = Timeout > 0 ? xcronScheduleDeadline(Sample, (uint64)Timeout, 0) : INFINITY;
    for (;;) {
        uint32 SubNs = 0;
        xtime Now = 0;
        if (S->Count) {
            Now = Blocking ? __xrtNowWithSubMs(&SubNs) : xrtNow();
            if (!Now) {
                xcronScheduleError(XERR_IO, "wall clock unavailable");
                Status = XCRON_SCHEDULE_ERROR;
                break;
            }
        }
        Status = xcronScheduleDue(S, Now, &Report);
        if (Status != XCRON_SCHEDULE_IDLE || !Wait) break;

        if (Timeout == 0) { Status = XCRON_SCHEDULE_TIMEOUT; break; }
        double Deadline = Limit;
        bool CallerFirst = true;
        if (Timeout > 0 || Report.HasNext) {
            double Current = Timeout > 0 ? xrtTimer() : Sample;
            if (!isfinite(Sample) || !isfinite(Current)) { Status = XCRON_SCHEDULE_ERROR; break; }
            if (Report.HasNext) {
                uint64 WallDelay = (uint64)Report.Next - (uint64)Now;
                if (WallDelay > INT64_MAX) WallDelay = INT64_MAX;
                double Due = xcronScheduleDeadline(Sample, WallDelay, SubNs);
                CallerFirst = Limit < Due;
                Due = nextafter(Due, INFINITY);
                if (Due < Deadline) Deadline = Due;
            }
            if (Current >= Limit) {
                /* Match the waiter's ready-event priority without arming a timer. */
                xwaitresult Ready = xrtEventTryWait(&S->Wake);
                if (Ready != XWAIT_TIMEOUT) {
                    Status = Ready == XWAIT_OK ? XCRON_SCHEDULE_WOKEN : XCRON_SCHEDULE_ERROR;
                    break;
                }
                /* A pause before arming can cross both deadlines. Resample
                 * UTC once if the occurrence was projected to come first. */
                if (!CallerFirst && Sample < Limit) {
                    Sample = Current;
                    continue;
                }
                Status = XCRON_SCHEDULE_TIMEOUT;
                break;
            }
        } else {
            Status = xrtEventWait(&S->Wake) == XWAIT_OK ? XCRON_SCHEDULE_WOKEN : XCRON_SCHEDULE_ERROR;
            break;
        }
        if (!S->HasWaiter) {
            /* A signaled wake needs no native timer. The waiter will check
             * the same event again if a wake arrives during initialization. */
            xwaitresult Ready = xrtEventTryWait(&S->Wake);
            if (Ready != XWAIT_TIMEOUT) {
                Status = Ready == XWAIT_OK ? XCRON_SCHEDULE_WOKEN : XCRON_SCHEDULE_ERROR;
                break;
            }
            if (!xrtEventWaiterInit(&S->Waiter, &S->Wake, 0)) {
                Status = XCRON_SCHEDULE_ERROR;
                break;
            }
            S->HasWaiter = true;
        }
        xwaitresult Result = __xrtEventWaiterWaitUntil(&S->Waiter, Deadline);
        if (Result == XWAIT_OK) { Status = XCRON_SCHEDULE_WOKEN; break; }
        if (Result != XWAIT_TIMEOUT) { Status = XCRON_SCHEDULE_ERROR; break; }
        Sample = xrtTimer();
        if (!isfinite(Sample)) { Status = XCRON_SCHEDULE_ERROR; break; }
        /* A timer return can be delayed past both deadlines. */
        if (Timeout > 0 && CallerFirst && Sample >= Limit) {
            Status = XCRON_SCHEDULE_TIMEOUT;
            break;
        }
    }
Done:
    S->Driving = false;
    if (Status != XCRON_SCHEDULE_ERROR && Output) *Output = Report;
    return Status;
}

XCRON_API xcronschedulestatus xcronSchedulerPoll(xcronscheduler* S, xcronpoll* Output)
{
    return xcronScheduleDrive(S, 0, false, Output);
}

XCRON_API xcronschedulestatus xcronSchedulerWait(xcronscheduler* S, int64 Timeout,
    xcronpoll* Output)
{
    return xcronScheduleDrive(S, Timeout, true, Output);
}

XCRON_API bool xcronSchedulerWake(xcronscheduler* S)
{
    return S ? xrtEventSet(&S->Wake) : xcronScheduleError(XERR_ARGUMENT, "scheduler required");
}

XCRON_API bool xcronSchedulerDestroy(xcronscheduler* S)
{
    if (!xcronScheduleOwner(S)) return false;
    if (S->HasWaiter) {
        if (!xrtEventWaiterUnit(&S->Waiter)) return false;
        S->HasWaiter = false;
    }
    if (!xrtEventUnit(&S->Wake)) return false;
    xrtFree(S->Heap);
    xrtFree(S->Expressions);
    xrtFree(S);
    return true;
}

#endif
