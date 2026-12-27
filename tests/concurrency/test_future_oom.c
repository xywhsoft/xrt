#include "../test.h"



/* 可切换分配失败，分别覆盖创建和等待。 */
static ptr testFutureOomAlloc(ptr pContext, size_t iSize)
{
	return *(bool*)pContext ? NULL : malloc(iSize);
}



/* 重分配遵循相同的故障开关。 */
static ptr testFutureOomRealloc(ptr pContext, ptr pMemory, size_t iSize)
{
	return *(bool*)pContext ? NULL : realloc(pMemory, iSize);
}



/* 分配失败时仍需正常释放已有对象。 */
static void testFutureOomFree(ptr pContext, ptr pMemory)
{
	(void)pContext;
	free(pMemory);
}



/* 创建失败须清空端点，能立即返回的等待不依赖新分配。 */
int main(void)
{
	bool bFail = true;
	xallocator tAllocator = {
		&bFail,
		testFutureOomAlloc,
		testFutureOomRealloc,
		testFutureOomFree
	};
	xfuture* pFuture = (xfuture*)(uintptr_t)1;

	testRequire(xrtSetAllocator(&tAllocator), "failed to install future OOM allocator");
	testRequire(xrtPromiseCreate(&pFuture, NULL) == NULL,
		"future create succeeded under OOM");
	testRequire(pFuture == NULL, "future OOM did not clear output endpoint");
	testRequire(xrtErrorKind(xrtGetError()) == XERR_MEMORY, "future OOM error mismatch");

	xrtClearError();
	bFail = false;
	xpromise* pPromise = xrtPromiseCreate(&pFuture, NULL);
	xcancel* pCancel = xrtCancelCreate();
	testRequire(pPromise && pCancel, "future wait OOM setup failed");
	bFail = true;
	testRequire(xrtFutureWaitForCancel(pFuture, 0, pCancel) == XWAIT_TIMEOUT,
		"poll allocated a cancellation watch");
	testRequire(xrtFutureWaitForCancel(pFuture, 2000, pCancel) == XWAIT_ERROR &&
		xrtErrorKind(xrtGetError()) == XERR_MEMORY, "blocking wait lost watch OOM");
	xrtClearError();
	testRequire(xrtCancelRequest(pCancel) &&
		xrtFutureWaitForCancel(pFuture, 0, pCancel) == XWAIT_CANCELLED &&
		xrtFutureState(pFuture) == XFUTURE_PENDING, "wait cancellation changed Future");
	testRequire(xrtPromiseResolve(pPromise, NULL) &&
		xrtFutureWaitForCancel(pFuture, 0, pCancel) == XWAIT_OK,
		"ready Future lost to cancellation or allocation failure");
	xrtCancelDestroy(pCancel);
	xrtPromiseDestroy(pPromise);
	xrtFutureDestroy(pFuture);

	printf("[PASS] future OOM\n");
	return 0;
}
