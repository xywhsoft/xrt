#ifndef XREDIS_TEST_ADMISSION_CLOCK_H
#define XREDIS_TEST_ADMISSION_CLOCK_H

#include <math.h>

static _Thread_local bool FailAdmissionClock;

static double redisAdmissionClock(void)
{
    if (!FailAdmissionClock) return xrtTimer();
    FailAdmissionClock = false;
    xrtSetErrorKind(XERR_IO);
    return NAN;
}

#define xrtTimer redisAdmissionClock
#endif
