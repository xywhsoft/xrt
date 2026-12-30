#if defined(_WIN32) || defined(_WIN64)
	#ifndef __TINYC__
		#include <winsock2.h>
		#include <windows.h>
		void WINAPI testPostUnlock(PSRWLOCK pLock);
	#endif
	#define ReleaseSRWLockExclusive testPostUnlock
#endif

#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"



#if defined(_WIN32) || defined(_WIN64)
#undef ReleaseSRWLockExclusive
#ifdef __TINYC__
void WINAPI ReleaseSRWLockExclusive(PSRWLOCK pLock);
#endif

static xcoro* RepostFirst;
static xcoro* RepostSecond;

/* 模拟另一线程在唤醒节点出队、锁已释放时按顺序重新投递两个节点。 */
void WINAPI testPostUnlock(PSRWLOCK pLock)
{
	ReleaseSRWLockExclusive(pLock);
	xcoro* pFirst = RepostFirst;
	if ( pFirst && !pFirst->PostQueued ) {
		RepostFirst = NULL;
		if ( !xrtCoWake(pFirst) || !xrtCoWake(RepostSecond) ) abort();
	}
}



static ptr testPark(ptr pData)
{
	return xrtCoPark() == XWAIT_OK ? pData : NULL;
}



/* 两步都必须有进展，丢失第二次唤醒时直接失败，不让测试无限等待。 */
static bool testRepost(xcosched* pSched)
{
	xcoro* pFirst = xrtCoSpawn(pSched, testPark, pSched, NULL);
	xcoro* pSecond = xrtCoSpawn(pSched, testPark, pSched, NULL);
	if ( !pFirst || !pSecond || xrtCoSchedStep(pSched) != XWAIT_OK ||
		xrtCoSchedStep(pSched) != XWAIT_OK || !xrtCoWake(pFirst) ) return false;
	RepostSecond = pSecond;
	RepostFirst = pFirst;
	return xrtCoSchedStep(pSched) == XWAIT_OK && !RepostFirst &&
		xrtCoSchedStep(pSched) == XWAIT_OK &&
		xrtCoResult(pFirst) == pSched && xrtCoResult(pSecond) == pSched &&
		xrtCoDestroy(pFirst) && xrtCoDestroy(pSecond);
}
#endif



/* 长期限只用于入堆，所有定时器都由测试主动唤醒。 */
static ptr testTimedPark(ptr pData)
{
	return xrtCoParkFor(*(int64*)pData) == XWAIT_OK ? pData : NULL;
}



static void testPostWake(xcosched* pSched, ptr pData)
{
	(void)pSched;
	(void)xrtCoWake((xcoro*)pData);
}



/* 逆序挂入定时器，乱序唤醒，逐步检查最小堆和协程的反向索引。 */
static bool testTimers(xcosched* pSched)
{
	enum { COUNT = 23 };
	int64 Timeouts[COUNT];
	xcoro* Co[COUNT];

	for ( int i = 0; i < COUNT; ++i ) {
		Timeouts[i] = 60000 + (COUNT - i) * 1000;
		Co[i] = xrtCoSpawn(pSched, testTimedPark, &Timeouts[i], NULL);
		if ( !Co[i] || xrtCoSchedStep(pSched) != XWAIT_OK ) return false;
	}
	if ( xrtCoSchedStep(pSched) != XWAIT_TIMEOUT ) return false;
	for ( size_t n = COUNT; n != 0; --n ) {
		size_t k = (n * 7u) % COUNT;
		if ( pSched->TimerCount != n ) return false;
		for ( size_t i = 0; i < n; ++i ) {
			xcoro** pHeap = pSched->Timers;
			if ( pHeap[i]->TimerIndex != i ||
				(i && pHeap[(i - 1u) / 2u]->Deadline > pHeap[i]->Deadline) ) return false;
		}
		if ( !xrtCoSchedPost(pSched, testPostWake, Co[k]) ||
			xrtCoSchedStep(pSched) != XWAIT_OK || xrtCoResult(Co[k]) != &Timeouts[k] ||
			Co[k]->TimerIndex != SIZE_MAX || !xrtCoDestroy(Co[k]) ) return false;
	}
	return pSched->TimerCount == 0 && xrtCoSchedAlive(pSched) == 0;
}



/* 单头文件调度协程执行一次异步睡眠。 */
static ptr testSingleCoSchedProc(ptr pData)
{
	return xrtCoSleep(1) == XWAIT_OK ? pData : NULL;
}



/* 验证单头文件包含完整调度器和协程核心。 */
int main(void)
{
	xcosched* pSched = xrtCoSchedCreate();
	int iValue = 17;
	xcoro* pCo;
	int iResult = 1;

	if ( pSched == NULL ) {
		return 1;
	}
	#if defined(_WIN32) || defined(_WIN64)
		if ( !testRepost(pSched) ) return 2;
	#endif
	if ( !testTimers(pSched) ) return 3;
	pCo = xrtCoSpawn(pSched, testSingleCoSchedProc, &iValue, NULL);
	if ( (pCo != NULL) && xrtCoSchedRun(pSched) &&
		 (xrtCoResult(pCo) == &iValue) && xrtCoDestroy(pCo) ) {
		iResult = 0;
	}
	(void)xrtCoSchedDestroy(pSched);
	(void)xrtCoThreadDetach();
	return iResult;
}
