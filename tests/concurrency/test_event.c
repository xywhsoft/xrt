#include <xrt/detail/wait.h>
#include "../test.h"
#include "../test_thread.h"



/* 等待跨线程设置的事件。 */
static int testEventWaiter(ptr pData)
{
	xevent* pEvent = (xevent*)pData;

	return xrtEventWaitFor(pEvent, INT64_C(500)) == XWAIT_OK ? 37 : 1;
}



/* 验证自动复位、手动复位、重置和跨线程等待。 */
int main(void)
{
	xevent tEvent;
	xevent* pEvent;
	testthread arrThreads[2];
	double iDeadline;
	double iStarted;
	double iElapsed;
	int iAutoWakeCount = 0;

	memset(&tEvent, 0, sizeof(tEvent));
	testRequire(xrtEventInit(&tEvent, false, false), "auto-reset event init failed");
	testRequire(xrtEventTryWait(&tEvent) == XWAIT_TIMEOUT, "clear auto event was signaled");
	testRequire(xrtEventSet(&tEvent), "auto event set failed");
	testRequire(xrtEventTryWait(&tEvent) == XWAIT_OK, "auto event first wait failed");
	testRequire(xrtEventTryWait(&tEvent) == XWAIT_TIMEOUT, "auto event did not reset");
	testRequire(xrtEventSet(&tEvent) && xrtEventWaitFor(&tEvent, 0) == XWAIT_OK &&
		xrtEventWaitFor(&tEvent, 0) == XWAIT_TIMEOUT && !xrtGetError(),
		"zero timeout did not consume exactly one auto event signal");
	memset(arrThreads, 0, sizeof(arrThreads));
	for ( size_t i = 0; i < 2; i++ ) {
		arrThreads[i].Proc = testEventWaiter;
		arrThreads[i].Data = &tEvent;
	}
	testThreadsStart(arrThreads, 2);
	xrtSleep(20);
	testRequire(xrtEventSet(&tEvent), "auto event waiter set failed");
	testThreadsJoin(arrThreads, 2);
	for ( size_t i = 0; i < 2; i++ ) {
		if ( arrThreads[i].Result == 37 ) {
			iAutoWakeCount++;
		} else {
			testRequire(arrThreads[i].Result == 1, "auto event waiter failed");
		}
	}
	testRequire(iAutoWakeCount == 1, "auto event released the wrong waiter count");
	testRequire(xrtEventUnit(&tEvent), "auto event unit failed");

	pEvent = xrtEventCreate(true, true);
	testRequire(pEvent != NULL, "manual event create failed");
	testRequire(xrtEventTryWait(pEvent) == XWAIT_OK, "manual event first wait failed");
	testRequire(xrtEventTryWait(pEvent) == XWAIT_OK, "manual event did not preserve signal");
	testRequire(xrtEventReset(pEvent), "manual event reset failed");
	testRequire(xrtEventTryWait(pEvent) == XWAIT_TIMEOUT, "manual event remained signaled");
	memset(arrThreads, 0, sizeof(arrThreads));
	for ( size_t i = 0; i < 2; i++ ) {
		arrThreads[i].Proc = testEventWaiter;
		arrThreads[i].Data = pEvent;
	}
	testThreadsStart(arrThreads, 2);
	xrtSleep(20);
	testRequire(xrtEventSet(pEvent), "cross-thread event set failed");
	testThreadsJoin(arrThreads, 2);
	for ( size_t i = 0; i < 2; i++ ) {
		testRequire(arrThreads[i].Result == 37, "manual event lost a waiter");
	}
	testRequire(xrtEventReset(pEvent), "manual event second reset failed");
	iStarted = xrtTimer();
	iDeadline = __xrtWaitAfter(INT64_C(20));
	testRequire(
		__xrtEventWaitUntil(pEvent, iDeadline) == XWAIT_TIMEOUT,
		"event deadline result mismatch"
	);
	iElapsed = xrtTimer() - iStarted;
	testRequire(iElapsed >= 0.01, "event deadline returned too early");
	testRequire(iElapsed < 2, "event deadline returned too late");
    testRequire(xrtEventSet(pEvent), "boundary event signal failed");
    testRequire(xrtEventWaitFor(pEvent, -2) == XWAIT_ERROR,
        "invalid negative timeout was accepted by a ready event");
    xrtClearError();
    testRequire(xrtEventWaitFor(pEvent, INT64_MAX) == XWAIT_OK,
        "largest finite millisecond timeout failed on a ready event");
    testRequire(xrtEventReset(pEvent) && xrtEventWaitFor(pEvent, 0) == XWAIT_TIMEOUT,
        "zero millisecond wait did not poll");

	testRequire(xrtEventDestroy(pEvent), "manual event destroy failed");

	printf("[PASS] event\n");
	return 0;
}
