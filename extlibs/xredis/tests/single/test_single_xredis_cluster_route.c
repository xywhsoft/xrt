#define XREDIS_CLUSTER_ROUTE_WHITEBOX
#define XREDIS_MODULE_XREDIS_CLUSTER_ROUTE
#define XRT_MODULE_MEMORY_STATS
#define XRT_MODULE_THREAD
#include <xredis/features.h>
#define XRT_IMPLEMENTATION
#include "../../../../single/xrt.h"
#include <math.h>

static _Thread_local const double* rtClockSamples;
static _Thread_local size_t rtClockCount;

static double rtRouteClock(void)
{
    if(!rtClockCount)return xrtTimer();
    --rtClockCount;
    double Now=*rtClockSamples++;
    if(!isfinite(Now))xrtSetErrorKind(XERR_IO);
    return Now;
}

#define xrtTimer rtRouteClock
#define XREDIS_IMPLEMENTATION
#include "../../../../single/extlibs/xredis.h"
#undef xrtTimer
#include "../test_cluster_route.c"
