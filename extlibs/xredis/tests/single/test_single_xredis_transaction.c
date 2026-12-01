#define XREDIS_MODULE_XREDIS_TRANSACTION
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
#define main transactionSuite
#include "../test_transaction.c"
#undef main

int main(void)
{
    redistransactionpeer Peer;
    redisTransactionPeerStart(&Peer, TX_NORMAL, false);
    xredisclient* Client = redisTransactionPeerConnect(&Peer, NULL);
    transactionReady(Client);
    xfuture* Output = (xfuture*)(uintptr_t)1;
    FailAdmissionClock = true;
    testRequire(xredisClientTransactionAsync(Client, NULL, 0, NULL, 5000, &Output) == XREDIS_ADMISSION_ERROR &&
        Output == (xfuture*)(uintptr_t)1 && !FailAdmissionClock && xrtErrorKind(xrtGetError()) == XERR_IO,
        "transaction refuses unavailable entry clock atomically");
    xrtClearError();
    testRequire(!xrtAtomic32Load(&Peer.Execs, XMEMORY_ACQUIRE), "clock refusal executed a transaction");
    Output = transactionSubmit(Client, NULL, 0, 5000);
    testRequire(transactionWait(Output)->Execution == XREDIS_TRANSACTION_EXECUTED,
        "transaction succeeds after clock recovery");
    xrtFutureDestroy(Output);
    redisTransactionPeerStop(&Peer);
    return transactionSuite();
}
