#include "../bench_common.h"

#define XRT_MODULE_COROUTINE_SCHEDULER
#define XRT_IMPLEMENTATION
#include "../../../single/xrt.h"



/* 即时定时器状态记录计划执行次数和实际完成次数。 */
typedef struct benchcoroutinetimer {
	uint64 Target;
	uint64 Completed;
} benchcoroutinetimer;



/* 保留原有零毫秒路径，已到期的等待直接返回，不会进入定时器堆。 */
static ptr benchCoroutineTimerProc(ptr pData)
{
	benchcoroutinetimer* pState = (benchcoroutinetimer*)pData;

	while ( pState->Completed < pState->Target ) {
		if ( xrtCoSleepFor(0) != XWAIT_OK ) {
			return NULL;
		}
		pState->Completed++;
	}
	return pState;
}



/* 协程在同一调度线程领取等待次数，只有提前唤醒才算成功。 */
static ptr benchTimedPark(ptr pData)
{
	uint64* pRemaining = (uint64*)pData;

	while ( *pRemaining != 0 ) {
		--*pRemaining;
		if ( xrtCoParkFor(60000) != XWAIT_OK ) return NULL;
	}
	return pData;
}



/* 预先挂满定时器，轮流唤醒堆中的协程，让它们重新挂入。 */
static bool benchTimedWakes(xcosched* pSched, uint64* pRemaining)
{
	enum { WIDTH = 64 };
	xcoro* Co[WIDTH];
	uint64 iTarget = *pRemaining;
	size_t iCount = iTarget < WIDTH ? (size_t)iTarget : WIDTH;
	xbenchtimer Timer;

	for ( size_t i = 0; i < iCount; ++i ) {
		Co[i] = xrtCoSpawn(pSched, benchTimedPark, pRemaining, NULL);
		if ( !Co[i] || xrtCoSchedStep(pSched) != XWAIT_OK ) return false;
	}
	if ( pSched->TimerCount != iCount ) return false;
	xbenchTimerStart(&Timer);
	for ( uint64 i = 0; i < iTarget; ++i ) {
		if ( !xrtCoWake(Co[i % WIDTH]) || xrtCoSchedStep(pSched) != XWAIT_OK ) return false;
	}
	xbenchTimerStop(&Timer);
	if ( *pRemaining || pSched->TimerCount || xrtCoSchedAlive(pSched) ) return false;
	for ( size_t i = 0; i < iCount; ++i ) {
		if ( xrtCoResult(Co[i]) != pRemaining ) return false;
	}
	xbenchPrintMetricDouble("coroutine_timed_wakes_per_sec",
		xbenchSafeRate(iTarget, xbenchTimerElapsedNs(&Timer)));
	return true;
}



/* 分开测量即时到期检查和实际挂起后的轮转唤醒。 */
int main(int argc, char** argv)
{
	uint64 iTarget = xbenchArgU64(argc, argv, 1, 200000u);
	benchcoroutinetimer State = {iTarget, 0};
	xbenchtimer Timer;
	xcosched* pSched;
	xcoro* pCo;
	int iResult = 1;

	if ( !iTarget ) return 1;
	pSched = xrtCoSchedCreate();
	if ( !pSched ) return 2;
	pCo = xrtCoSpawn(pSched, benchCoroutineTimerProc, &State, NULL);
	if ( !pCo ) goto Exit;
	xbenchTimerStart(&Timer);
	if ( !xrtCoSchedRun(pSched) ) goto Exit;
	xbenchTimerStop(&Timer);
	if ( State.Completed != iTarget || xrtCoResult(pCo) != &State ) goto Exit;
	xbenchPrintMetricDouble("coroutine_timers_per_sec",
		xbenchSafeRate(iTarget, xbenchTimerElapsedNs(&Timer)));
	if ( benchTimedWakes(pSched, &iTarget) ) iResult = 0;
Exit:
	if ( iResult && xrtCoSchedClose(pSched) ) (void)xrtCoSchedRun(pSched);
	if ( !xrtCoSchedDestroy(pSched) ) return 4;
	return iResult;
}
