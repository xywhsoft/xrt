#include <xrt/detail/wait.h>
#include "../test.h"

/* Keep the real Ring implementation and its private slot-return path in this
 * translation unit, with distinct public names from the linked module. */
static xatomic32 ReturnWaiting;
static xatomic32* FlushGate;
static xqueueresult FlushPushResult = XQUEUE_ERROR;
static void testRingReturnYield(void)
{
	testRequire(!FlushGate, "Ring flush kept waiting after worker failure");
	xrtAtomic32Store(&ReturnWaiting, 1u, XMEMORY_RELEASE);
	xrtThreadYield();
}

/* 在刷新栅栏入队处检查关闭方能看见它，并模拟不同的排队结果。 */
static xqueueresult testRingPush(xmpscqueue* pQueue, ptr pItem)
{
	if ( FlushGate == NULL ) return xrtMPSCQueueTryPush(pQueue, pItem);
	testRequire(xrtAtomic32Load(FlushGate, XMEMORY_ACQUIRE) == 1u,
		"Ring flush published without writer admission");
	return FlushPushResult;
}

#define xrtMPSCQueueTryPush testRingPush
#define xrtThreadYield testRingReturnYield
#define xrtLogRingConfigInit testRingConfigInit
#define xrtLogRing testRingCreate
#define xrtLogAddRing testRingAdd
#define xrtLogRingTarget testRingTarget
#define xrtLogRingStop testRingStop
#define xrtLogRingStats testRingStats
#define xrtLogRingLastError testRingLastError
#define xrtLogRingSinkOwnershipV1Get testRingSinkOwnershipV1Get
#define xrtLogRingOwnershipAdapterV1 testRingOwnershipAdapterV1
XRT_API const xlogsinkownershipv1* testRingSinkOwnershipV1Get(void);
XRT_API const xrtownershipadapterv1* testRingOwnershipAdapterV1(xrtownershipref);
#include "../../src/logging/logger_ring.c"
#undef xrtLogRingSinkOwnershipV1Get
#undef xrtLogRingOwnershipAdapterV1
#undef xrtMPSCQueueTryPush
#undef xrtThreadYield
#undef xrtLogRingConfigInit
#undef xrtLogRing
#undef xrtLogAddRing
#undef xrtLogRingTarget
#undef xrtLogRingStop
#undef xrtLogRingStats
#undef xrtLogRingLastError

typedef struct test_ring_return {
	xlogringstate* State;
	xlogringslot* Slot;
	xqueueresult Result;
	xatomic32 Done;
} test_ring_return;

static int32 testRingReturnWorker(ptr pData)
{
	test_ring_return* pTest = (test_ring_return*)pData;
	pTest->Result = __xrtLogRingSlotReturn(pTest->State, pTest->Slot);
	xrtAtomic32Store(&pTest->Done, 1u, XMEMORY_RELEASE);
	return 0;
}

/* Reproduce a paused Free-queue consumer after its head reservation. A later
 * consumer can publish a record while that first sequence is still pending. */
int main(void)
{
	xlogringstate State;
	xlogringslot First, Second;
	test_ring_return Test;
	xthread* pThread;
	ptr pItem = NULL;
	double Deadline;

	memset(&State, 0, sizeof(State));
	memset(&First, 0, sizeof(First));
	memset(&Second, 0, sizeof(Second));
	memset(&Test, 0, sizeof(Test));
	testRequire(xrtMPMCQueueInit(&State.Free, 2u), "Ring return queue init failed");
	testRequire(xrtMPMCQueueTryPush(&State.Free, &First) == XQUEUE_OK &&
		xrtMPMCQueueTryPush(&State.Free, &Second) == XQUEUE_OK,
		"Ring return queue setup failed");
	/* This is the exact intermediate state in MPMC TryPop: Head has advanced
	 * but the reserved slot's release sequence has not yet been stored. */
	xrtAtomic32Store(&State.Free.Head.Position, 1u, XMEMORY_RELAXED);
	testRequire(xrtMPMCQueueTryPop(&State.Free, &pItem) == XQUEUE_OK &&
		pItem == &Second, "Ring return second consumer failed");
	Test.State = &State;
	Test.Slot = &Second;
	pThread = xrtThreadCreate(testRingReturnWorker, &Test, 0u);
	testRequire(pThread != NULL, "Ring return thread create failed");
	Deadline = __xrtWaitAfter(5000);
	while ( xrtAtomic32Load(&ReturnWaiting, XMEMORY_ACQUIRE) == 0u ) {
		testRequire(xrtAtomic32Load(&Test.Done, XMEMORY_ACQUIRE) == 0u,
			"Ring returned a slot before the pending consumer released its sequence");
		testRequire(!__xrtWaitExpired(Deadline), "Ring return did not wait for reservation");
		xrtThreadYield();
	}
	testRequire(xrtAtomic32Load(&Test.Done, XMEMORY_ACQUIRE) == 0u,
		"Ring return discarded the temporarily blocked slot");
	State.Free.Slots[0].Item = NULL;
	xrtAtomic32Store(&State.Free.Slots[0].Sequence, 2u, XMEMORY_RELEASE);
	testRequire(xrtThreadWait(pThread) == XWAIT_OK && Test.Result == XQUEUE_OK,
		"Ring return did not finish after sequence release");
	xrtThreadDestroy(pThread);
	testRequire(__xrtLogRingSlotReturn(&State, &First) == XQUEUE_OK,
		"Ring return lost the first consumer's slot");
	testRequire(xrtMPMCQueueTryPop(&State.Free, &pItem) == XQUEUE_OK &&
		pItem == &Second, "Ring return lost or duplicated the second slot");
	testRequire(xrtMPMCQueueTryPop(&State.Free, &pItem) == XQUEUE_OK &&
		pItem == &First, "Ring return lost or duplicated the first slot");
	testRequire(xrtMPMCQueueTryPop(&State.Free, &pItem) == XQUEUE_EMPTY,
		"Ring return queue has a duplicate slot");
	xrtMPMCQueueUnit(&State.Free);

	__xrtLogRingAtomicsInit(&State);
	testRequire(xrtMutexInit(&State.ManageLock), "Ring flush lock init failed");
	FlushGate = &State.Gate;
	/* 依次模拟入队失败、队满时消费者退出和栅栏入队后消费者退出。 */
	xqueueresult Results[] = { XQUEUE_ERROR, XQUEUE_FULL, XQUEUE_OK };
	for ( size_t i = 0; i < sizeof(Results) / sizeof(Results[0]); i++ ) {
		FlushPushResult = Results[i];
		xrtAtomic32Store(&State.Flush.Aborted, i != 0u, XMEMORY_RELEASE);
		xrtAtomic32Store(&State.Flush.Done, 1u, XMEMORY_RELEASE);
		testRequire(!__xrtLogRingFlush(&State) && xrtErrorKind(xrtGetError()) == XERR_STATE,
			"Ring flush queue failure not reported");
		xrtClearError();
		testRequire(xrtAtomic32Load(&State.Gate, XMEMORY_ACQUIRE) == 0u,
			"Ring failed flush blocked shutdown");
	}
	FlushGate = NULL;
	testRequire(xrtMutexUnit(&State.ManageLock), "Ring flush lock unit failed");
	puts("[PASS] Logger ring delayed slot return and flush admission");
	return 0;
}
