#define XREDIS_REFRESH_WHITEBOX
#define XREDIS_MODULE_XREDIS_CLUSTER_REFRESH
#define XRT_MODULE_MEMORY_STATS
#define XRT_MODULE_THREAD
#include <xredis/features.h>
#define XRT_IMPLEMENTATION
#include "../../../../single/xrt.h"
/* Control only the extension's caller-thread clock. Native workers and
 * unarmed ordinary tests continue to use the real clock. */
#include <math.h>
static _Thread_local bool frClockFixed;
static _Thread_local double frClockValue;
static _Thread_local unsigned frClockReads;
static _Thread_local unsigned frClockTicks;
static _Thread_local double frClockAfter;
static double frClock(void)
{
    if(frClockFixed)++frClockReads;
    double Now=frClockTicks && --frClockTicks==0?frClockAfter:frClockFixed?frClockValue:xrtTimer();
    if(!isfinite(Now))xrtSetErrorInfo(XERR_IO,"xrt.test.clock",611,"clock unavailable");
    return Now;
}
#define xrtTimer frClock
#define XREDIS_IMPLEMENTATION
#include "../../../../single/extlibs/xredis.h"
#undef xrtTimer
#include "../test_cluster_refresh.c"
