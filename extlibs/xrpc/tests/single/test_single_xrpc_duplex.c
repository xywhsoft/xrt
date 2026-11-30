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
#define XRPC_IMPLEMENTATION
#include "../../../../single/extlibs/xrpc.h"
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

int main(void)
{
    testDuplexGeneratedIdLimit();
    testDuplexCloseWhileAllocatingHostJob(false);
    testDuplexCloseWhileAllocatingHostJob(true);
    puts("[PASS] xrpc duplex submission and close during APP allocation");
    return duplexNormalTests();
}
