#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"



/* 单头文件协程过程等待已经完成的 Future。 */
static ptr testSingleFutureAwait(ptr pData)
{
	xfuture* pFuture = (xfuture*)pData;
	int32 iRefs = pFuture->RefCount;
	xwaitresult Result;

	/* 快速路径仍拒绝饱和计数，且不能消耗提前唤醒。 */
	pFuture->RefCount = INT32_MAX;
	Result = xrtFutureAwaitFor(pFuture, 0);
	pFuture->RefCount = iRefs;
	if ( Result != XWAIT_ERROR || xrtErrorKind(xrtGetError()) != XERR_STATE ) return NULL;
	xrtClearError();
	return xrtCoWake(xrtCoCurrent()) && xrtFutureAwait(pFuture) == XWAIT_OK &&
		xrtCoParkFor(0) == XWAIT_OK && pFuture->RefCount == iRefs ? pData : NULL;
}



/* 验证单头文件接通 Future 与协程调度器的可裁剪桥。 */
int main(void)
{
	xfuture* pFuture;
	xpromise* pPromise;
	xcosched* pSched;
	xcoro* pCo;
	int iResult = 1;

	pPromise = xrtPromiseCreate(&pFuture, NULL);
	pSched = xrtCoSchedCreate();
	if ( (pPromise != NULL) && (pSched != NULL) &&
		xrtPromiseResolve(pPromise, pFuture) ) {
		pCo = xrtCoSpawn(pSched, testSingleFutureAwait, pFuture, NULL);
		if ( (pCo != NULL) && xrtCoSchedRun(pSched) &&
			(xrtCoResult(pCo) == pFuture) ) {
			iResult = 0;
		}
		xrtCoDestroy(pCo);
	}
	xrtCoSchedDestroy(pSched);
	xrtPromiseDestroy(pPromise);
	xrtFutureDestroy(pFuture);
	return iResult;
}
