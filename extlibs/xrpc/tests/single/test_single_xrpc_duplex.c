#define XRPC_MODULE_XRPC_DUPLEX
#define XRPC_MODULE_XRPC_DISPATCH
#define XRT_MODULE_MEMORY_STATS
#define XRT_MODULE_THREAD
#define XRT_MODULE_EVENT
#include <xrpc/features.h>
#define XRT_IMPLEMENTATION
#include "../../../../single/xrt.h"
typedef struct duplexHostAllocationTest {
    struct xrpcduplex* Endpoint;
    xevent *Entered, *Closed;
    xfuture* Outgoing;
    bool Fail, CloseReturned;
} duplexHostAllocationTest;

static _Thread_local duplexHostAllocationTest* PausedHostAllocation;
static bool UseDuplexTestClock;
static double DuplexTestTime;
static size_t DuplexClockReads;

static double duplexTestTimer(void)
{
    if (!UseDuplexTestClock) return xrtTimer();
    ++DuplexClockReads;
    return DuplexTestTime;
}

static ptr duplexHostAllocation(size_t Bytes)
{
    duplexHostAllocationTest* Test = PausedHostAllocation;
    if (Test) {
        PausedHostAllocation = NULL;
        Test->CloseReturned = xrtEventSet(Test->Entered) &&
            xrtEventWaitFor(Test->Closed, 5000) == XWAIT_OK;
        if (Test->Fail || !Test->CloseReturned) return NULL;
    }
    return xrtMalloc(Bytes);
}

#define xrtMalloc duplexHostAllocation
#define xrtTimer duplexTestTimer
#define XRPC_IMPLEMENTATION
#include "../../../../single/extlibs/xrpc.h"
#undef xrtTimer
#undef xrtMalloc
#define main duplexNormalTests
#include "../test_duplex.c"
#undef main

static int32 duplexSubmitAndClose(ptr Context)
{
    duplexHostAllocationTest* Test = Context;
    if (xrtEventWaitFor(Test->Entered, 5000) != XWAIT_OK) return 1;
    xstrview Method = XRT_STR_LITERAL("echo");
    xstrview Empty = {0};
    xfuture* Extra = NULL;
    bool OK = xrpcDuplexCall(Test->Endpoint, Method, Empty, XRT_WAIT_FOREVER,
        &Test->Outgoing) == XRPC_DUPLEX_ACCEPTED &&
        xrpcDuplexCall(Test->Endpoint, Method, Empty, XRT_WAIT_FOREVER,
            &Extra) == XRPC_DUPLEX_OVERLOADED && !Extra &&
        xrpcDuplexClose(Test->Endpoint, XRPC_CALL_TRANSPORT);
    return xrtEventSet(Test->Closed) && OK ? 0 : 1;
}

static void testDuplexCloseWhileAllocatingHostJob(bool Fail)
{
    duplexHostTest Host = {0};
    xrpcduplexconfig Config;
    testRequire(xrpcDuplexConfigInit(&Config), "paused allocation config");
    Config.MaxOperations = 2;
    Config.MaxIncoming = 1;
    Config.OnRequest = duplexHostRequest;
    Config.User = &Host;
    duplexHostAllocationTest Test = {.Fail = Fail};
    Test.Entered = xrtEventCreate(false, false);
    Test.Closed = xrtEventCreate(false, false);
    testRequire(Test.Entered && Test.Closed && xrpcDuplexCreate(&Config, &Test.Endpoint),
        "paused allocation setup");
    xthread* Closer = xrtThreadCreate(duplexSubmitAndClose, &Test, 0);
    testRequire(Closer != NULL, "start concurrent submitter and closer");

    unsigned char Tag = 42;
    xstrview Input = XRT_STR_LITERAL("{\"jsonrpc\":\"2.0\",\"method\":\"echo\",\"id\":1}");
    PausedHostAllocation = &Test;
    xrpcduplexadmission Status = xrpcDuplexReceive(Test.Endpoint, Input, (xbytesview){&Tag, 1});
    testRequire(Test.CloseReturned && !PausedHostAllocation &&
        xrtThreadWaitFor(Closer, 5000) == XWAIT_OK && !xrtThreadExitCode(Closer),
        "outbound submission and close finish during the paused APP allocation");
    xrtThreadDestroy(Closer);
    testRequire(Status == (Fail ? XRPC_DUPLEX_ERROR : XRPC_DUPLEX_ACCEPTED) &&
        Host.Requests == (Fail ? 0u : 1u), "reserved host operation completes or rolls back");
    xrtClearError();
    xrpcduplexinfo Info = duplexTestInfo(Test.Endpoint);
    testRequire(Info.Reason == XRPC_CALL_TRANSPORT && Info.Operations == (Fail ? 1u : 2u) &&
        Info.Incoming == Host.Requests && !Info.Drained, "close preserves the physical obligations");
    duplexTestClose(Test.Endpoint);
    duplexTestResult(Test.Outgoing, XRPC_CALL_TRANSPORT, XRPC_NOT_SENT);
    xrtFutureDestroy(Test.Outgoing);
    testRequire(xrtEventDestroy(Test.Entered) && xrtEventDestroy(Test.Closed),
        "paused allocation events retired");
}

static void testDuplexGeneratedIdLimit(void)
{
    char Buffer[24];
    xstrview Wire = xrpcDuplexId(UINT64_MAX, Buffer);
    const xstrview Expected = XRT_STR_LITERAL("\"18446744073709551615\"");
    testRequire(Wire.Size == Expected.Size && !memcmp(Wire.Data, Expected.Data, Expected.Size),
        "encode the full quoted uint64 duplex identifier");
}

static void duplexAdvanceTestClock(ptr Data)
{
    DuplexTestTime = *(const double*)Data;
}

static void testDuplexScanClock(void)
{
    duplexTestContext Context;
    duplexTestInit(&Context);
    UseDuplexTestClock = true;
    DuplexTestTime = 100.0;
    xrpcduplex* Duplex = duplexTestCreate(&Context, NULL);
    xfuture* Calls[3] = {0};
    const int64 Timeouts[] = {100, 200, XRT_WAIT_FOREVER};
    for (size_t Index = 0; Index < 3; ++Index) {
        testRequire(xrpcDuplexCall(Duplex, XRT_STR_LITERAL("held"), (xstrview){0},
            Timeouts[Index], &Calls[Index]) == XRPC_DUPLEX_ACCEPTED, "admit clock cohort");
        uint64 Token;
        xrpcDuplexOutputRelease(duplexTestSend(Duplex, &Token));
    }
    DuplexClockReads = 0;
    testRequire(xrpcDuplexStep(Duplex) && DuplexClockReads == 1,
        "pending cancellation scan shares one deadline sample");

    double Later = 100.3;
    xfuturewatch Watch;
    testRequire(xrtFutureWatchInit(&Watch, duplexAdvanceTestClock, NULL, &Later) &&
        xrtFutureWatchAdd(Calls[0], &Watch) == XFUTURE_WATCH_PENDING, "advance clock during the owner step");
    xcancel* Cancel = xrtFutureCancelToken(Calls[0]);
    testRequire(Cancel && xrtCancelRequest(Cancel), "request cancellation before the due owner step");
    xrtCancelDestroy(Cancel);
    DuplexTestTime = 100.15;
    testRequire(xrpcDuplexStep(Duplex) && DuplexTestTime == Later && !xrtFutureDone(Calls[1]),
        "a deadline crossed during a completion callback stays due for the next step");
    duplexTestResult(Calls[0], XRPC_CALL_TIMEOUT, XRPC_MAY_HAVE_EXECUTED);
    testRequire(duplexTestInfo(Duplex).NextDeadline <= DuplexTestTime, "expose the elapsed deadline to the APP");

    Cancel = xrtFutureCancelToken(Calls[2]);
    testRequire(Cancel && xrtCancelRequest(Cancel), "request an infinite call's raw cancellation");
    xrtCancelDestroy(Cancel);
    testRequire(xrpcDuplexStep(Duplex), "retire elapsed deadline and raw cancellation");
    duplexTestResult(Calls[1], XRPC_CALL_TIMEOUT, XRPC_MAY_HAVE_EXECUTED);
    duplexTestResult(Calls[2], XRPC_CALL_CANCELLED, XRPC_MAY_HAVE_EXECUTED);
    xrtFutureWatchRemove(Calls[0], &Watch);
    duplexTestClose(Duplex);
    for (size_t Index = 0; Index < 3; ++Index) xrtFutureDestroy(Calls[Index]);
    UseDuplexTestClock = false;
}

static void testDuplexStoppedReplyAtFullQuota(bool Batch, bool Expired, bool Cancel)
{
    duplexTestContext Context;
    duplexTestInit(&Context);
    xrpcduplexconfig Config;
    testRequire(xrpcDuplexConfigInit(&Config), "stopped reply quota config");
    Config.MaxResults = 2;
    UseDuplexTestClock = true;
    DuplexTestTime = 100.0;
    xrpcduplex* D = duplexTestCreate(&Context, &Config);
    xfuture *Stopped = NULL, *Live = NULL;
    const xrpcduplexitem Items[] = {
        {false, XRT_STR_LITERAL("echo"), (xstrview){0}},
        {false, XRT_STR_LITERAL("echo"), (xstrview){0}}
    };
    int64 Timeout = Expired ? 250 : XRT_WAIT_FOREVER;
    testRequire((Batch ? xrpcDuplexBatch(D, Items, 2, Timeout, &Stopped) :
        xrpcDuplexCall(D, Items[0].Method, (xstrview){0}, Timeout, &Stopped)) == XRPC_DUPLEX_ACCEPTED &&
        xrpcDuplexCall(D, Items[0].Method, (xstrview){0}, XRT_WAIT_FOREVER, &Live) ==
            XRPC_DUPLEX_ACCEPTED, "two reserved terminal results fill the quota");
    uint64 Token;
    xrpcDuplexOutputRelease(duplexTestSend(D, &Token));
    xrpcDuplexOutputRelease(duplexTestSend(D, &Token));

    const xstrview Reply = Batch ? XRT_STR_LITERAL("[{\"jsonrpc\":\"2.0\",\"id\":\"2\",\"result\":20},"
        "{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"result\":10}]") :
        XRT_STR_LITERAL("{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"result\":10}");
    if (Cancel) testRequire(xrtFutureCancel(Stopped), "cancel before receiving the matching reply");
    if (Expired) DuplexTestTime = xrpcCallDeadline(D->Head->Call);
    xrtSetErrorKind(XERR_STATE);
    const xerror* Previous = xrtGetError();
    testRequire(Previous && duplexTestInfo(D).Results == 2, "result quota and ambient diagnostic");
    testRequire(xrpcDuplexReceive(D, Reply, (xbytesview){0}) == XRPC_DUPLEX_ACCEPTED &&
        xrtGetError() == Previous, "stopped reply needs no snapshot credit or diagnostic");
    const xrpccallresult* Result = duplexTestResult(Stopped,
        Expired ? XRPC_CALL_TIMEOUT : XRPC_CALL_CANCELLED, XRPC_REPLIED);
    testRequire(!Result->Responses, "the stopped call records delivery without a payload");
    if (Batch) {
        const xrpcbatchcallresult* Group = (const xrpcbatchcallresult*)Result;
        testRequire(Group->Count == 2 && Group->Indices[0] == SIZE_MAX && Group->Indices[1] == SIZE_MAX,
            "stopped batch has no retained indices");
    }
    testRequire(xrpcDuplexReceive(D, Reply, (xbytesview){0}) == XRPC_DUPLEX_ACCEPTED &&
        duplexTestInfo(D).UnknownResponses == (Batch ? 2u : 1u) &&
        !xrtFutureDone(Live) && !duplexTestInfo(D).ResultRefusals,
        "stale replies do not consume credit or resolve a live call");

    xrtClearError();
    xrtFutureDestroy(Stopped);
    const xstrview LiveReply = Batch ? XRT_STR_LITERAL("{\"jsonrpc\":\"2.0\",\"id\":\"3\",\"result\":42}") :
        XRT_STR_LITERAL("{\"jsonrpc\":\"2.0\",\"id\":\"2\",\"result\":42}");
    testRequire(xrpcDuplexReceive(D, LiveReply, (xbytesview){0}) == XRPC_DUPLEX_ACCEPTED,
        "receive the live reply after the stopped result releases credit");
    Result = duplexTestResult(Live, XRPC_CALL_OK, XRPC_REPLIED);
    xrpcresponseinfo Info = {.Size = sizeof(Info)};
    testRequire(Result->Responses && xrpcResponsesInfo(Result->Responses, &Info) &&
        Info.Messages[Result->Index].Result.Raw.Size == 2 &&
        !memcmp(Info.Messages[Result->Index].Result.Raw.Data, "42", 2), "the live reply keeps its payload");
    duplexTestClose(D);
    xrtFutureDestroy(Live);
    UseDuplexTestClock = false;
}

int main(void)
{
    testDuplexGeneratedIdLimit();
    testDuplexScanClock();
    for (unsigned Batch = 0; Batch < 2; ++Batch) {
        testDuplexStoppedReplyAtFullQuota(Batch != 0, false, true);
        testDuplexStoppedReplyAtFullQuota(Batch != 0, true, false);
        testDuplexStoppedReplyAtFullQuota(Batch != 0, true, true);
    }
    testDuplexCloseWhileAllocatingHostJob(false);
    testDuplexCloseWhileAllocatingHostJob(true);
    puts("[PASS] xrpc duplex submission and close during APP allocation");
    return duplexNormalTests();
}
