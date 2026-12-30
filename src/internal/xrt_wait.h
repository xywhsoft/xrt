#ifndef XRT_INTERNAL_WAIT_H
#define XRT_INTERNAL_WAIT_H
#include "xrt_internal.h"
#include <xrt/detail/wait.h>
#if defined(XRT_FEATURE_WAIT)
static inline uint32 __xrtWaitMilliseconds(int64 Milliseconds)
{
    if ( Milliseconds == XRT_WAIT_FOREVER ) { return UINT32_MAX; }
    if ( Milliseconds < 0 ) { return 0; }
    return Milliseconds >= UINT32_MAX ? UINT32_MAX - 1u : (uint32)Milliseconds;
}

#if !defined(_WIN32) && !defined(_WIN64)
#include <errno.h>
#include <time.h>

/* 加到零基准或 CLOCK_REALTIME 样本上。向外取整，只在可表示时写回。 */
static inline xwaitresult __xrtWaitAddSeconds(struct timespec* pTime, double Seconds)
{
    double Whole = floor(Seconds);
    if ( !(Seconds >= 0 && Whole < 0x1p63) ) {
        __xrtErrorSetInvalidArgument();
        return XWAIT_ERROR;
    }
    long Nanos = pTime->tv_nsec + (long)ceil((Seconds - Whole) * 1e9);
    int64 Delta = (int64)Whole + Nanos / 1000000000L;
    if ( (int64)pTime->tv_sec > INT64_MAX - Delta ) {
        __xrtErrorSetInvalidArgument();
        return XWAIT_ERROR;
    }
    int64 Limit = (int64)pTime->tv_sec + Delta;
    time_t Native = (time_t)Limit;
    if ( (int64)Native != Limit ) {
        __xrtErrorSetInvalidArgument();
        return XWAIT_ERROR;
    }
    pTime->tv_sec = Native;
    pTime->tv_nsec = Nanos % 1000000000L;
    return XWAIT_OK;
}

/* xrtTimer 和单调条件变量使用同一时钟。每个原生等待最多一天。 */
static inline xwaitresult __xrtWaitPosixDeadline(double Deadline, bool Monotonic,
    struct timespec* pTime, void (*Report)(cstr, int, cstr))
{
    if ( Deadline == 0 ) return XWAIT_TIMEOUT;
    double Now = xrtTimer();
    if ( !isfinite(Now) ) return XWAIT_ERROR;
    if ( Now >= Deadline ) return XWAIT_TIMEOUT;
    if ( Monotonic ) {
        pTime->tv_sec = 0;
        pTime->tv_nsec = 0;
        return __xrtWaitAddSeconds(pTime, fmin(Deadline, Now + 86400.0));
    }
    if ( clock_gettime(CLOCK_REALTIME, pTime) != 0 ) {
        Report("timer", errno, "condition clock is unavailable");
        return XWAIT_ERROR;
    }
    return __xrtWaitAddSeconds(pTime, fmin(Deadline - Now, 86400.0));
}
#endif
#endif
#endif
