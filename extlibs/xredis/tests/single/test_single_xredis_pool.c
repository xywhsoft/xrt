#define XREDIS_MODULE_XREDIS_POOL
#define XREDIS_MODULE_XREDIS_TLS
#define XRT_MODULE_TLS_IDENTITY_RSA
#define XRT_MODULE_MEMORY_STATS
#include <xredis/features.h>
#define XRT_IMPLEMENTATION
#include "../../../../single/xrt.h"
#include "../support/admission_clock.h"
#define XREDIS_IMPLEMENTATION
#include "../../../../single/extlibs/xredis.h"
#undef xrtTimer
#define main poolSuite
#include "../test_pool.c"
#undef main

int main(void)
{
    redisinitpeer Peer;
    redisInitPeerStart(&Peer, poolHello, 1);
    xredisclient* Client = NULL;
    xredispool* Pool = poolCreate(&Peer, NULL, &Client);
    xfuture* Output = (xfuture*)(uintptr_t)1;
    FailAdmissionClock = true;
    testRequire(xredisPoolAcquireAsync(Pool, 5000, &Output) == XREDIS_ADMISSION_ERROR &&
        Output == (xfuture*)(uintptr_t)1 && !FailAdmissionClock && xrtErrorKind(xrtGetError()) == XERR_IO,
        "pool acquire refuses unavailable entry clock atomically");
    xrtClearError();
    xredispoolinfo Info = {.Size = sizeof(Info)};
    testRequire(xredisPoolInfo(Pool, &Info) && !Info.Pending && !Info.Acquired,
        "clock refusal created pending or granted lease");
    Output = poolAcquire(Pool, 5000);
    xredislease* Lease = poolWait(Output)->Lease;
    testRequire(Lease != NULL, "lease acquisition succeeds after clock recovery");
    xfuture* Closed = poolReturn(Lease, XREDIS_REQUEST_OK, true);
    xrtFutureDestroy(Closed);
    xrtFutureDestroy(Output);
    poolStop(&Peer, Pool, Client);
    return poolSuite();
}
