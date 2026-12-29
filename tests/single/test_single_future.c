#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"



/* 立即返回的等待仍需校验引用上限，并在返回前结束嵌套变更。 */
static bool testFuturePoll(xfuture* pFuture)
{
	xrtownershipscope Freeze = {0};
	int32 iRefs = pFuture->RefCount;
	xwaitresult Result;

	pFuture->RefCount = INT32_MAX;
	Result = xrtFutureWaitFor(pFuture, 0);
	pFuture->RefCount = iRefs;
	if ( Result != XWAIT_ERROR || xrtErrorKind(xrtGetError()) != XERR_STATE ) return false;
	xrtClearError();
	if ( !xrtOwnershipFreezeTryBegin(&Freeze) ) return false;
	Result = xrtFutureWaitFor(pFuture, 0);
	return xrtOwnershipScopeEnd(&Freeze) && Result == XWAIT_TIMEOUT && pFuture->RefCount == iRefs;
}



/* 验证单头文件包含可裁剪的 Future/Promise 核心。 */
int main(void)
{
	xfuture* pFuture;
	xpromise* pPromise;
	int iValue = 5;
	int iResult = 1;

	pPromise = xrtPromiseCreate(&pFuture, NULL);
	if ( (pPromise != NULL) && testFuturePoll(pFuture) &&
		xrtPromiseResolve(pPromise, &iValue) &&
		(xrtFutureWait(pFuture) == XWAIT_OK) &&
		(xrtFutureValue(pFuture) == &iValue) ) {
		iResult = 0;
	}
	xrtPromiseDestroy(pPromise);
	xrtFutureDestroy(pFuture);
	return iResult;
}
