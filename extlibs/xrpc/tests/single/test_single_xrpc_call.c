#define XRPC_MODULE_XRPC_CALL
#define XRPC_MODULE_XRPC_RECEIVE
#define XRPC_MODULE_XRPC_RESULT_QUOTA
#define XRPC_CALL_WHITEBOX
#define XRT_MODULE_MEMORY_STATS
#include <xrpc/features.h>
#define XRT_IMPLEMENTATION
#include "../../../../single/xrt.h"
#include <math.h>
/* Control only the extension's caller-thread clock, not XRT waits. */
static _Thread_local bool rpcClockControlled;
static _Thread_local double rpcClockTime;
static _Thread_local unsigned rpcClockReads;
static double rpcCallTestTimer(void)
{
    if(!rpcClockControlled)return xrtTimer();
    ++rpcClockReads;
    if(!isfinite(rpcClockTime))xrtSetErrorInfo(XERR_IO,"xrt.test.clock",711,"clock unavailable");
    return rpcClockTime;
}
#define xrtTimer rpcCallTestTimer
#define XRPC_IMPLEMENTATION
#include "../../../../single/extlibs/xrpc.h"
#undef xrtTimer
#include "../test_call.c"
