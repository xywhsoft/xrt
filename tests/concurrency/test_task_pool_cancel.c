#include <xrt/detail/wait.h>
#include "../test.h"



/* 队列边界测试上下文由 mutex 保护开始标记和析构计数。 */
typedef struct testtaskcancel {
	xmutex Lock;
	xcond Ready;
	bool Hold;
	bool Released;
	int Hits;
	int Destroyed;
} testtaskcancel;



/* 记录受理任务的数据析构。 */
static void testTaskCancelDestroy(ptr pValue, ptr pData)
{
	testtaskcancel* pContext = (testtaskcancel*)pData;

	(void)pValue;
	(void)xrtMutexLock(&pContext->Lock);
	pContext->Destroyed++;
	(void)xrtMutexUnlock(&pContext->Lock);
}



/* 首个任务保持运行，直到任务池发出协作取消。 */
static xtaskoutcome testTaskCancelRunning(
	xcancel* pCancel,
	ptr pData,
	xtaskvalue* pResult
)
{
	testtaskcancel* pContext = (testtaskcancel*)pData;

	(void)pResult;
	(void)xrtMutexLock(&pContext->Lock);
	pContext->Hits++;
	(void)xrtCondBroadcast(&pContext->Ready);
	while ( pContext->Hold ) (void)xrtCondWait(&pContext->Ready, &pContext->Lock);
	(void)xrtMutexUnlock(&pContext->Lock);
	for ( ;; ) {
		bool bReleased;

		(void)xrtMutexLock(&pContext->Lock);
		bReleased = pContext->Released;
		(void)xrtMutexUnlock(&pContext->Lock);
		if ( bReleased ) {
			return XTASK_SUCCESS;
		}
		if ( xrtCancelRequested(pCancel) ) {
			return XTASK_CANCELLED;
		}
		xrtThreadYield();
	}
}



/* 排队任务如果被执行就会增加命中计数。 */
static xtaskoutcome testTaskCancelQueued(
	xcancel* pCancel,
	ptr pData,
	xtaskvalue* pResult
)
{
	testtaskcancel* pContext = (testtaskcancel*)pData;

	(void)pCancel;
	(void)pResult;
	(void)xrtMutexLock(&pContext->Lock);
	pContext->Hits++;
	(void)xrtMutexUnlock(&pContext->Lock);
	return XTASK_SUCCESS;
}



/* 等待指定数量的任务都进入运行过程。 */
static bool testTaskWaitStarted(testtaskcancel* pContext, int iCount)
{
	double iDeadline = __xrtWaitAfter(INT64_C(2000));
	bool bStarted;

	(void)xrtMutexLock(&pContext->Lock);
	while ( pContext->Hits < iCount && !__xrtWaitExpired(iDeadline) ) {
		(void)__xrtCondWaitUntil(&pContext->Ready, &pContext->Lock, iDeadline);
	}
	bStarted = pContext->Hits >= iCount;
	(void)xrtMutexUnlock(&pContext->Lock);
	return bStarted;
}



/* 已受理但立即取消的任务在数据析构返回前仍未排空。 */
static void testTaskCancelDrain(ptr pValue, ptr pData)
{
	xtaskpool* pPool = (xtaskpool*)pData;

	testRequire(xrtTaskPoolClose(pPool), "pre-cancelled pool close failed");
	testRequire(xrtTaskPoolWaitFor(pPool, 0) == XWAIT_TIMEOUT,
		"pool drained during pre-cancelled task cleanup");
	testTaskCancelDestroy(pValue, pValue);
}



/* 连续满载后，直接取消和共享祖先取消都必须在下次提交时腾出槽位。 */
static void testTaskRepeatedFull(testtaskcancel* pContext)
{
	enum { Limit = 64 };
	xtaskpoolconfig tConfig = { 1, Limit, 0 };
	xtaskargs tArgs = { 0 };
	xtaskpool* pPool = xrtTaskPoolCreate(&tConfig);
	xcancel* pRoot = xrtCancelCreate();
	xcancel* pChild = xrtCancelChild(pRoot);
	xcancel* pStopped = xrtCancelCreate();
	xtaskpoolstats tStats;
	xfuture* arrJobs[Limit + 3];
	xfuture* pRunning;
	int i;

	testRequire(pPool && pRoot && pChild && pStopped && xrtCancelRequest(pStopped),
		"repeated full setup failed");
	pContext->Released = false;
	pContext->Hits = pContext->Destroyed = 0;
	tArgs.Destroy = testTaskCancelDestroy;
	tArgs.DestroyData = pContext;
	pRunning = xrtTaskSubmit(pPool, testTaskCancelRunning, pContext, &tArgs);
	testRequire(pRunning && testTaskWaitStarted(pContext, 1), "repeated full worker failed");
	for ( i = 0; i < Limit; i++ ) {
		tArgs.Cancel = (i == 0 || i == Limit / 2) ? pChild : NULL;
		arrJobs[i] = xrtTaskSubmit(pPool, testTaskCancelQueued, pContext, &tArgs);
		testRequire(arrJobs[i] != NULL, "repeated full enqueue failed");
	}
	for ( i = 0; i < 2; i++ ) {
		int j;

		#if defined(XRT_FEATURE_MEMORY_DEBUG)
			testRequire(xrtMemDebugFailAfter(0), "full queue OOM setup failed");
		#endif
		for ( j = 0; j < 4; j++ ) {
			testRequire(!xrtTaskSubmit(pPool, testTaskCancelQueued, pContext, &tArgs) &&
				xrtErrorKind(xrtGetError()) == XERR_AGAIN, "repeated full rejection failed");
			xrtClearError();
		}
		testRequire(!xrtTaskSubmitFor(pPool, testTaskCancelQueued, pContext, &tArgs, 0) &&
			xrtErrorKind(xrtGetError()) == XERR_TIMEOUT, "full submit timeout mismatch");
		xrtClearError();
		testRequire(!xrtTaskSubmitForCancel(pPool, testTaskCancelQueued, pContext, &tArgs,
			5000, pStopped) && xrtErrorKind(xrtGetError()) == XERR_CANCELLED,
			"full submit cancellation mismatch");
		xrtClearError();
		#if defined(XRT_FEATURE_MEMORY_DEBUG)
			testRequire(!xrtMemDebugFailTriggered(), "full rejection allocated a job");
			xrtMemDebugFailClear();
		#endif
		testRequire(!xrtCancelRequested(pChild) && pContext->Destroyed == i,
			"repeated full changed cancellation or ownership");
		testRequire(i ? xrtCancelRequest(pRoot) : xrtFutureCancel(arrJobs[Limit - 1]),
			"repeated full cancellation failed");
		arrJobs[Limit + i] = xrtTaskSubmitFor(pPool, testTaskCancelQueued, pContext, &tArgs, 0);
		testRequire(arrJobs[Limit + i] != NULL, "full queue did not reclaim immediately");
	}
	testRequire(xrtTaskPoolGet(pPool, &tStats) && tStats.Rejected == 12,
		"full queue rejection count mismatch");
	xrtCancelDestroy(pStopped);
	testRequire(xrtFutureState(arrJobs[Limit - 1]) == XFUTURE_CANCELLED &&
		xrtFutureState(arrJobs[0]) == XFUTURE_CANCELLED &&
		xrtFutureState(arrJobs[Limit / 2]) == XFUTURE_CANCELLED && pContext->Destroyed == 3,
		"full queue missed cancelled jobs");
	arrJobs[Limit + 2] = xrtTaskSubmit(pPool, testTaskCancelQueued, pContext, &tArgs);
	testRequire(arrJobs[Limit + 2] != NULL, "repeated full refill failed");
	tArgs.Cancel = pChild;
	xfuture* pCancelled = xrtTaskSubmit(pPool, testTaskCancelQueued, pContext, &tArgs);
	testRequire(pCancelled && xrtFutureState(pCancelled) == XFUTURE_CANCELLED &&
		pContext->Destroyed == 4, "full queue rejected an already cancelled task");
	xrtFutureDestroy(pCancelled);
	#if defined(XRT_FEATURE_MEMORY_DEBUG)
		/* 已取消作业已摘出，替补分配失败也必须完成摘出的作业。 */
		tArgs.Cancel = NULL;
		testRequire(xrtFutureCancel(arrJobs[Limit + 2]) && xrtMemDebugFailAfter(0),
			"reclaim OOM setup failed");
		testRequire(!xrtTaskSubmit(pPool, testTaskCancelQueued, pContext, &tArgs) &&
			xrtMemDebugFailTriggered() && xrtErrorKind(xrtGetError()) == XERR_MEMORY,
			"reclaim OOM error mismatch");
		xrtMemDebugFailClear();
		xrtClearError();
		testRequire(xrtFutureState(arrJobs[Limit + 2]) == XFUTURE_CANCELLED &&
			pContext->Destroyed == 5, "reclaim OOM lost detached task");
	#endif
	testRequire(xrtTaskPoolCancel(pPool) &&
		xrtTaskPoolWaitFor(pPool, INT64_C(2000)) == XWAIT_OK &&
		pContext->Hits == 1 && pContext->Destroyed == Limit + 5,
		"repeated full drain mismatch");
	for ( i = 0; i < Limit + 3; i++ ) xrtFutureDestroy(arrJobs[i]);
	xrtFutureDestroy(pRunning);
	xrtCancelDestroy(pChild);
	xrtCancelDestroy(pRoot);
	testRequire(xrtTaskPoolDestroy(pPool), "repeated full pool destroy failed");
}



/* 取消回调中重入同一个池，其他运行任务仍应收到通知。 */
static void testTaskCancelAgain(ptr pData)
{
	testRequire(xrtTaskPoolCancel(pData), "reentrant pool cancellation failed");
}



/* 所有工作线程在回调完成前保持运行，检验通知与实际排空的边界。 */
static void testTaskCancelReentrant(testtaskcancel* pContext)
{
	enum { Count = 4 };
	xtaskpoolconfig tConfig = { Count, Count, 0 };
	xtaskpool* pPool = xrtTaskPoolCreate(&tConfig);
	xtaskpoolstats tStats;
	xfuture* arrJobs[Count];
	xcancelwatch* arrWatch[Count];

	testRequire(pPool != NULL, "reentrant pool create failed");
	pContext->Hold = true;
	pContext->Released = false;
	pContext->Hits = 0;
	for ( int i = 0; i < Count; i++ ) {
		arrJobs[i] = xrtTaskSubmit(pPool, testTaskCancelRunning, pContext, NULL);
		testRequire(arrJobs[i] != NULL, "reentrant task submit failed");
		xcancel* pCancel = xrtFutureCancelToken(arrJobs[i]);
		arrWatch[i] = xrtCancelWatch(pCancel, testTaskCancelAgain, pPool);
		testRequire(arrWatch[i] != NULL, "reentrant watch failed");
		xrtCancelDestroy(pCancel);
	}
	testRequire(testTaskWaitStarted(pContext, Count) && xrtTaskPoolCancel(pPool) &&
		xrtTaskPoolGet(pPool, &tStats) && tStats.Running == Count && !tStats.Completed &&
		xrtTaskPoolWaitFor(pPool, 0) == XWAIT_TIMEOUT, "cancelled workers drained too soon");
	xcancel* pStopped = xrtFutureCancelToken(arrJobs[0]);
	testRequire(pStopped && xrtTaskPoolWaitForCancel(pPool, 0, pStopped) == XWAIT_CANCELLED,
		"busy pool poll lost cancellation");
	xrtCancelDestroy(pStopped);
	testRequire(xrtTaskPoolWaitFor(pPool, -2) == XWAIT_ERROR &&
		xrtErrorKind(xrtGetError()) == XERR_ARGUMENT, "invalid drain timeout accepted");
	xrtClearError();
	for ( int i = 0; i < Count; i++ ) {
		testRequire(xrtCancelTriggered(arrWatch[i]), "running task missed cancellation");
		xrtCancelUnwatch(arrWatch[i]);
	}
	(void)xrtMutexLock(&pContext->Lock);
	pContext->Hold = false;
	(void)xrtCondBroadcast(&pContext->Ready);
	(void)xrtMutexUnlock(&pContext->Lock);
	testRequire(xrtTaskPoolWaitFor(pPool, INT64_C(2000)) == XWAIT_OK &&
		xrtTaskPoolGet(pPool, &tStats) && tStats.Cancelled == Count && !tStats.Running,
		"reentrant pool did not drain");
	for ( int i = 0; i < Count; i++ ) xrtFutureDestroy(arrJobs[i]);
	testRequire(xrtTaskPoolDestroy(pPool), "reentrant pool destroy failed");
}



/* 验证硬队列上限、调用方所有权、排队取消和运行取消。 */
int main(void)
{
	xtaskpoolconfig tConfig = { 1, 1, 0 };
	xtaskpoolstats tStats;
	xtaskargs tArgs;
	testtaskcancel tContext;
	xtaskpool* pPool;
	xfuture* pRunning;
	xfuture* pQueued;
	xfuture* pRejected;
	xfuture* pReplacement;

	memset(&tContext, 0, sizeof(tContext));
	memset(&tStats, 0, sizeof(tStats));
	memset(&tArgs, 0, sizeof(tArgs));
	testRequire(xrtMutexInit(&tContext.Lock), "task cancel lock init failed");
	testRequire(xrtCondInit(&tContext.Ready), "task cancel cond init failed");
	tArgs.Destroy = testTaskCancelDestroy;
	tArgs.DestroyData = &tContext;
	pPool = xrtTaskPoolCreate(&tConfig);
	testRequire(pPool != NULL, "bounded task pool create failed");
	testRequire(!xrtTaskSubmitFor(pPool, testTaskCancelQueued, &tContext, &tArgs, -2) &&
		xrtErrorKind(xrtGetError()) == XERR_ARGUMENT, "invalid submission timeout accepted");
	xrtClearError();
	pRunning = xrtTaskSubmit(pPool, testTaskCancelRunning, &tContext, &tArgs);
	testRequire(pRunning != NULL, "running task submit failed");
	testRequire(testTaskWaitStarted(&tContext, 1), "running task did not start");
	pQueued = xrtTaskSubmit(pPool, testTaskCancelQueued, &tContext, &tArgs);
	testRequire(pQueued != NULL, "queued task submit failed");
	pRejected = xrtTaskSubmit(pPool, testTaskCancelQueued, &tContext, &tArgs);
	testRequire(pRejected == NULL, "hard queue limit accepted excess task");
	testRequire(xrtErrorKind(xrtGetError()) == XERR_AGAIN,
		"hard queue limit error mismatch");
	testRequire(tContext.Destroyed == 0, "rejected task data ownership was consumed");

	testRequire(xrtTaskPoolCancel(pPool), "task pool cancel failed");
	testRequire(xrtTaskPoolWaitFor(pPool, INT64_C(2000)) == XWAIT_OK,
		"cancelled task pool did not drain");
	testRequire(xrtFutureState(pRunning) == XFUTURE_CANCELLED,
		"running task cancel state mismatch");
	testRequire(xrtFutureState(pQueued) == XFUTURE_CANCELLED,
		"queued task cancel state mismatch");
	testRequire((tContext.Hits == 1) && (tContext.Destroyed == 2),
		"cancelled task execution or ownership count mismatch");
	testRequire(xrtTaskPoolGet(pPool, &tStats), "cancelled task stats failed");
	testRequire(
		(tStats.Submitted == 2) && (tStats.Completed == 2) &&
		(tStats.Cancelled == 2) && (tStats.Rejected == 1) &&
		(tStats.Queued == 0) && (tStats.Running == 0) &&
		tStats.Closed && tStats.Cancelling,
		"cancelled task pool stats mismatch"
	);
	xrtFutureDestroy(pQueued);
	xrtFutureDestroy(pRunning);
	testRequire(xrtTaskPoolDestroy(pPool), "cancelled task pool destroy failed");

	/* 队列满的慢路径应回收单独取消的作业，而不是长期占住槽位。 */
	(void)xrtMutexLock(&tContext.Lock);
	tContext.Released = false;
	tContext.Hits = 0;
	tContext.Destroyed = 0;
	(void)xrtMutexUnlock(&tContext.Lock);
	pPool = xrtTaskPoolCreate(&tConfig);
	testRequire(pPool != NULL, "cancel reclaim task pool create failed");
	pRunning = xrtTaskSubmit(pPool, testTaskCancelRunning, &tContext, &tArgs);
	testRequire((pRunning != NULL) && testTaskWaitStarted(&tContext, 1),
		"cancel reclaim running task failed");
	pQueued = xrtTaskSubmit(pPool, testTaskCancelQueued, &tContext, &tArgs);
	testRequire(pQueued != NULL, "cancel reclaim queued task failed");
	testRequire(xrtFutureCancel(pQueued), "queued future cancel request failed");
	pReplacement = xrtTaskSubmit(pPool, testTaskCancelQueued, &tContext, &tArgs);
	testRequire(pReplacement != NULL, "cancelled queue slot was not reclaimed");
	testRequire(xrtFutureState(pQueued) == XFUTURE_CANCELLED,
		"reclaimed queued future was not completed as cancelled");
	(void)xrtMutexLock(&tContext.Lock);
	tContext.Released = true;
	(void)xrtMutexUnlock(&tContext.Lock);
	testRequire(xrtTaskPoolClose(pPool), "cancel reclaim task pool close failed");
	testRequire(xrtTaskPoolWaitFor(pPool, INT64_C(2000)) == XWAIT_OK,
		"cancel reclaim task pool did not drain");
	testRequire(
		(xrtFutureState(pRunning) == XFUTURE_RESOLVED) &&
		(xrtFutureState(pReplacement) == XFUTURE_RESOLVED) &&
		(tContext.Hits == 2) && (tContext.Destroyed == 3),
		"cancel reclaim execution or ownership mismatch"
	);
	xrtFutureDestroy(pReplacement);
	xrtFutureDestroy(pQueued);
	xrtFutureDestroy(pRunning);
	testRequire(xrtTaskPoolDestroy(pPool), "cancel reclaim task pool destroy failed");

	pPool = xrtTaskPoolCreate(&tConfig);
	tContext.Hits = tContext.Destroyed = 0;
	tArgs.Cancel = xrtCancelCreate();
	tArgs.Destroy = testTaskCancelDrain;
	tArgs.DestroyData = pPool;
	testRequire(pPool && tArgs.Cancel && xrtCancelRequest(tArgs.Cancel),
		"pre-cancelled task setup failed");
	pQueued = xrtTaskSubmit(pPool, testTaskCancelQueued, &tContext, &tArgs);
	testRequire(pQueued && xrtFutureState(pQueued) == XFUTURE_CANCELLED &&
		!tContext.Hits && tContext.Destroyed == 1,
		"pre-cancelled task execution or ownership mismatch");
	testRequire(xrtTaskPoolWaitFor(pPool, 0) == XWAIT_OK &&
		xrtTaskPoolGet(pPool, &tStats) && tStats.Submitted == 1 &&
		tStats.Completed == 1 && tStats.Cancelled == 1 && !tStats.Queued,
		"pre-cancelled task did not drain after cleanup");
	xrtFutureDestroy(pQueued);
	xrtCancelDestroy(tArgs.Cancel);
	testRequire(xrtTaskPoolDestroy(pPool), "pre-cancelled pool destroy failed");

	testTaskRepeatedFull(&tContext);
	testTaskCancelReentrant(&tContext);
	testRequire(xrtCondUnit(&tContext.Ready), "task cancel cond unit failed");
	testRequire(xrtMutexUnit(&tContext.Lock), "task cancel lock unit failed");

	printf("[PASS] task pool cancel\n");
	return 0;
}
