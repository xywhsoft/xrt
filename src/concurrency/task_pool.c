#include <xrt/detail/wait.h>
#include "../internal/xrt_task.h"
#include "../internal/xrt_cancel.h"



#if defined(XRT_FEATURE_TASK_POOL)

typedef struct xrt_task_worker {
	struct xtaskpool* Pool;
	xthread* Thread;
	bool Parked;
	bool Exited;
} xrt_task_worker;



/* 任务池用一把锁统一保护队列、运行链、统计和生命周期状态。 */
struct xtaskpool {
	xmutex Lock;
	xmutex OwnershipLock;
	xcond Work;
	xcond Idle;
	xcond Space;
	xrt_task_worker* Workers;
	uint32 ThreadCount;
	uint32 StartedThreads;
	size_t QueueLimit;
	size_t StackSize;
	size_t QueueDepth;
	size_t SpaceWaiters; /* 持锁登记真正进入容量等待的提交者。 */
	size_t Queued;
	size_t Running;
	size_t FinalizerQueued;
	size_t FinalizerRunning;
	uint64 QueueStamp; /* 0 未检查或已出队，1 首次满载，>= 2 可复用的版本。 */
	uint64 Submitted;
	uint64 Completed;
	uint64 Succeeded;
	uint64 Failed;
	uint64 Cancelled;
	uint64 Rejected;
	bool Closed;
	bool Cancelling;
	bool Shutdown;
	volatile int32 SubmitHint; /* 0 有空位，1 已满，-1 已关闭。锁内复核后决定。 */
	xrt_task_job* Head;
	xrt_task_job* Tail;
	xrt_task_job* RunningHead; /* 仍需发出取消请求的运行任务。 */
	xrt_task_finalizer* FinalizerHead;
	xrt_task_finalizer* FinalizerTail;
	size_t References;
	size_t Entries;
	size_t Resources;
	ptr ExitData;
	const xtaskpoolworkerexitownershipv1* ExitPolicy;
	const void* OwnershipClaim;
	bool Initialized;
	bool OwnerHeld;
	bool Destroying;
	bool Joining;
	/* Ownership-domain transition: unlike Closed, this permanently closes
	 * native resource admission after existing credits have drained. */
	bool JoinStarted;
	bool Joined;
	bool Retiring;
	bool Retired;
	bool OwnershipCleared;
};

/* OwnershipLock never encloses a queue lock, a wait, or a user callback. Native
 * bodies keep an actual reference/entry while their old queue-lock protocol is
 * in use. Count refuses that whole interval, including detached cancellation
 * lists, cancel-watch removal and user cleanup tails. */
static void __xrtTaskPoolOwnershipBegin(xtaskpool* pPool, xrtownershipscope* pScope)
{
	if (!xrtOwnershipMutationBegin(pScope) || !xrtMutexLock(&pPool->OwnershipLock)) abort();
}
static void __xrtTaskPoolOwnershipEnd(xtaskpool* pPool, xrtownershipscope* pScope)
{
	if (!xrtMutexUnlock(&pPool->OwnershipLock) || !xrtOwnershipScopeEnd(pScope)) abort();
}
static bool __xrtTaskPoolEnter(xtaskpool* pPool, bool bTerminal)
{
	xrtownershipscope Mutation = {0}; bool bEntered = false;
	if (pPool == NULL) { __xrtErrorSetInvalidArgument(); return false; }
	__xrtTaskPoolOwnershipBegin(pPool, &Mutation);
	if (pPool->References && pPool->References < SIZE_MAX && pPool->Entries < SIZE_MAX &&
		!pPool->Retiring && (!pPool->Joining || !pPool->Destroying) && (!pPool->Retired || bTerminal)) {
		++pPool->References; ++pPool->Entries; bEntered = true;
	}
	__xrtTaskPoolOwnershipEnd(pPool, &Mutation);
	if (!bEntered) __xrtErrorSetInvalidState();
	return bEntered;
}
static void __xrtTaskPoolDropLocked(xtaskpool* pPool, xrtownershipscope* pScope)
{
	if (!pPool->References) abort();
	bool bLast = --pPool->References == 0;
	if (bLast && (!pPool->Retired || pPool->OwnerHeld || pPool->Entries || pPool->Resources ||
		pPool->Workers || pPool->ExitData || pPool->ExitPolicy)) abort();
	if (!xrtMutexUnlock(&pPool->OwnershipLock)) abort();
	if (bLast) {
		if (!xrtCondUnit(&pPool->Space) || !xrtCondUnit(&pPool->Idle) || !xrtCondUnit(&pPool->Work) ||
			!xrtMutexUnit(&pPool->Lock) || !xrtMutexUnit(&pPool->OwnershipLock)) abort();
		xrtFree(pPool);
	}
	if (!xrtOwnershipScopeEnd(pScope)) abort();
}
static void __xrtTaskPoolRelease(const void* pData)
{
	xtaskpool* pPool = (xtaskpool*)pData; xrtownershipscope Mutation = {0};
	__xrtTaskPoolOwnershipBegin(pPool, &Mutation); __xrtTaskPoolDropLocked(pPool, &Mutation);
}
static void __xrtTaskPoolLeave(xtaskpool* pPool)
{
	xrtownershipscope Mutation = {0}; __xrtTaskPoolOwnershipBegin(pPool, &Mutation);
	if (!pPool->Entries) abort();
	--pPool->Entries; __xrtTaskPoolDropLocked(pPool, &Mutation);
}
bool __xrtTaskPoolAcquireResource(xtaskpool* pPool)
{
	xrtownershipscope Mutation = {0}; bool bHeld = false;
	if (!pPool) { __xrtErrorSetInvalidArgument(); return false; }
	__xrtTaskPoolOwnershipBegin(pPool, &Mutation);
	if (pPool->Initialized && pPool->References && pPool->References < SIZE_MAX && pPool->Resources < SIZE_MAX &&
		!pPool->Retired && !pPool->Retiring && !pPool->Joining && !pPool->JoinStarted && !pPool->OwnershipCleared) {
		/* Destroy may be draining an already accepted task that still creates
		 * and closes a native resource. Preserve that original work; its real
		 * resource credit prevents join until cleanup actually finishes. */
		++pPool->References; ++pPool->Resources; bHeld = true;
	}
	__xrtTaskPoolOwnershipEnd(pPool, &Mutation);
	if (!bHeld) __xrtErrorSetInvalidState();
	return bHeld;
}
void __xrtTaskPoolReleaseResource(xtaskpool* pPool)
{
	xrtownershipscope Mutation = {0}; __xrtTaskPoolOwnershipBegin(pPool, &Mutation);
	if (!pPool->Resources) abort();
	--pPool->Resources; __xrtTaskPoolDropLocked(pPool, &Mutation);
}
static void __xrtTaskPoolWorkerBegin(xtaskpool* pPool, xrtownershipscope* pScope)
{
	if (!xrtOwnershipMutationBegin(pScope) || !xrtMutexLock(&pPool->Lock)) abort();
}
static void __xrtTaskPoolWorkerEnd(xtaskpool* pPool, xrtownershipscope* pScope)
{
	if (!xrtMutexUnlock(&pPool->Lock) || !xrtOwnershipScopeEnd(pScope)) abort();
}



/* 判断普通任务与资源回收过程是否都已经排空。 */
static bool __xrtTaskPoolIdleLocked(const xtaskpool* pPool)
{
	return (pPool->Queued == 0) &&
		(pPool->Running == 0) &&
		(pPool->FinalizerQueued == 0) &&
		(pPool->FinalizerRunning == 0);
}



/* 判断调用线程是否属于指定任务池。 */
static bool __xrtTaskPoolIsWorker(const xtaskpool* pPool)
{
	xthread* pCurrent = xrtThreadCurrent();

	if ( pCurrent == NULL ) {
		return false;
	}
	for ( uint32 i = 0; i < pPool->StartedThreads; i++ ) {
		if ( pPool->Workers[i].Thread == pCurrent ) {
			return true;
		}
	}
	return false;
}



/* 调用方取消容量或排空等待时，唤醒两类条件变量重新检查状态。 */
static void __xrtTaskPoolWakeWaiters(ptr pData)
{
	xtaskpool* pPool = (xtaskpool*)pData;

	(void)xrtMutexLock(&pPool->Lock);
	(void)xrtCondBroadcast(&pPool->Space);
	(void)xrtCondBroadcast(&pPool->Idle);
	(void)xrtMutexUnlock(&pPool->Lock);
}



/* 在锁内按 Future 终态更新任务完成统计。 */
static void __xrtTaskPoolRecordLocked(xtaskpool* pPool, xfuturestate State)
{
	pPool->Completed++;
	if ( State == XFUTURE_RESOLVED ) {
		pPool->Succeeded++;
	} else if ( State == XFUTURE_FAILED ) {
		pPool->Failed++;
	} else {
		pPool->Cancelled++;
	}
}



/* 完成和取消都可摘出任务。已通知取消的任务仍计入 Running，直到清理结束。 */
static void __xrtTaskPoolRunningRemoveLocked(xrt_task_job* pJob)
{
	if ( pJob->RunningLink == NULL ) return;
	*pJob->RunningLink = pJob->RunningNext;
	if ( pJob->RunningNext != NULL ) pJob->RunningNext->RunningLink = pJob->RunningLink;
	pJob->RunningLink = NULL;
	pJob->RunningNext = NULL;
}



/* 队列满时摘出已经请求取消的作业，为新任务及时腾出硬上限槽位。 */
static xrt_task_job* __xrtTaskPoolPruneCancelledLocked(xtaskpool* pPool)
{
	xrt_task_job* pCancelledHead = NULL;
	xrt_task_job** ppCancelled = &pCancelledHead;
	xrt_task_job* pPrevious = NULL;
	xrt_task_job** ppJob = &pPool->Head;
	uint64 iStamp = pPool->QueueStamp ? __xrtCancelQueueStamp() : 0;

	/* 首次满载只读检查。连续满载时先取版本，再标记令牌和祖先，
	 * 这样扫描期间的取消也能使本次结果失效。 */
	if ( iStamp && pPool->QueueStamp == iStamp ) return NULL;
	while ( *ppJob != NULL ) {
		xrt_task_job* pJob = *ppJob;

		if ( iStamp ? __xrtCancelQueueCheck(pJob->Cancel) : xrtCancelRequested(pJob->Cancel) ) {
			*ppJob = pJob->Next;
			*ppCancelled = pJob;
			ppCancelled = &pJob->Next;
			pPool->QueueDepth--;
		} else {
			pPrevious = pJob;
			ppJob = &pJob->Next;
		}
	}
	pPool->Tail = pPrevious;
	if ( pCancelledHead != NULL ) {
		*ppCancelled = NULL;
		(void)__xrtAtomicRefCompareExchange(&pPool->SubmitHint, 0, 1);
		pPool->QueueStamp = 0;
		(void)xrtCondBroadcast(&pPool->Space);
	} else if ( pPool->QueueLimit >= 64 ) {
		pPool->QueueStamp = iStamp ? iStamp : 1;
	}
	return pCancelledHead;
}



/* 在池锁外完成一组已经安全摘除的取消任务。 */
static void __xrtTaskPoolFinishCancelled(
	xtaskpool* pPool,
	xrt_task_job* pList
)
{
	while ( pList != NULL ) {
		xrt_task_job* pJob = pList;

		pList = pJob->Next;
		pJob->Next = NULL;
		__xrtTaskCancel(pJob);
		__xrtTaskDestroy(pJob, true);
		(void)xrtMutexLock(&pPool->Lock);
		pPool->Queued--;
		__xrtTaskPoolRecordLocked(pPool, XFUTURE_CANCELLED);
		if ( __xrtTaskPoolIdleLocked(pPool) ) {
			(void)xrtCondBroadcast(&pPool->Idle);
		}
		(void)xrtMutexUnlock(&pPool->Lock);
	}
}



/* 工作线程持续消费普通任务和 finalizer，只在 Destroy 发出 Shutdown 后退出。 */
static int32 __xrtTaskPoolWorker(ptr pData)
{
	xrt_task_worker* pWorker = (xrt_task_worker*)pData;
	xtaskpool* pPool = pWorker->Pool;

	for ( ;; ) {
		xrt_task_job* pJob;
		xrt_task_finalizer* pFinalizer;
		xfuturestate State;
		xrtownershipscope Mutation = {0};

		__xrtTaskPoolWorkerBegin(pPool, &Mutation);
		while (
			(pPool->Head == NULL) &&
			(pPool->FinalizerHead == NULL) &&
			!pPool->Shutdown
		) {
			/* Publish the real worker state before sleeping. CondWait may return
			 * with the queue lock held while a collector owns freeze: release
			 * that lock BEFORE reacquiring mutation to avoid lock inversion. */
			pWorker->Parked = true;
			if (!xrtOwnershipScopeEnd(&Mutation)) abort();
			(void)xrtCondWait(&pPool->Work, &pPool->Lock);
			(void)xrtMutexUnlock(&pPool->Lock);
			__xrtTaskPoolWorkerBegin(pPool, &Mutation);
			pWorker->Parked = false;
		}

		/*
			优先回收已关闭资源，避免普通任务洪峰长期占用文件和套接字。
			节点属于资源自身，回调返回后不能再访问节点。
		*/
		pFinalizer = pPool->FinalizerHead;
		if ( pFinalizer != NULL ) {
			pPool->FinalizerHead = pFinalizer->Next;
			if ( pPool->FinalizerHead == NULL ) {
				pPool->FinalizerTail = NULL;
			}
			pPool->FinalizerQueued--;
			pPool->FinalizerRunning++;
			__xrtTaskPoolWorkerEnd(pPool, &Mutation);

			pFinalizer->Proc(pFinalizer->Data);

			__xrtTaskPoolWorkerBegin(pPool, &Mutation);
			pPool->FinalizerRunning--;
			if ( __xrtTaskPoolIdleLocked(pPool) ) {
				(void)xrtCondBroadcast(&pPool->Idle);
			}
			__xrtTaskPoolWorkerEnd(pPool, &Mutation);
			continue;
		}
		if ( pPool->Head == NULL ) {
			__xrtTaskPoolWorkerEnd(pPool, &Mutation);
			break;
		}
		pJob = pPool->Head;
		pPool->Head = pJob->Next;
		if ( pPool->Head == NULL ) {
			pPool->Tail = NULL;
		}
		pJob->Next = NULL;
		pJob->RunningLink = &pPool->RunningHead;
		pJob->RunningNext = pPool->RunningHead;
		if ( pJob->RunningNext != NULL ) pJob->RunningNext->RunningLink = &pJob->RunningNext;
		pPool->RunningHead = pJob;
		pPool->QueueStamp = 0;
		if ( pPool->QueueDepth == pPool->QueueLimit ) {
			(void)__xrtAtomicRefCompareExchange(&pPool->SubmitHint, 0, 1);
		}
		pPool->QueueDepth--;
		pPool->Queued--;
		pPool->Running++;
		if ( pPool->SpaceWaiters ) (void)xrtCondSignal(&pPool->Space);
		__xrtTaskPoolWorkerEnd(pPool, &Mutation);

		/* Future 取消只请求协作；在真正执行前再次检查即可跳过过程。 */
		__xrtTaskRun(pJob);
		State = __xrtTaskState(pJob);

		__xrtTaskPoolWorkerBegin(pPool, &Mutation);
		__xrtTaskPoolRunningRemoveLocked(pJob);
		__xrtTaskPoolWorkerEnd(pPool, &Mutation);
		/* The worker's physical Job reference and cleanup tail remain active
		 * until Destroy returns. Wait/retirement must not observe false idle. */
		__xrtTaskDestroy(pJob, true);
		__xrtTaskPoolWorkerBegin(pPool, &Mutation);
		pPool->Running--;
		__xrtTaskPoolRecordLocked(pPool, State);
		if ( __xrtTaskPoolIdleLocked(pPool) ) {
			(void)xrtCondBroadcast(&pPool->Idle);
		}
		__xrtTaskPoolWorkerEnd(pPool, &Mutation);
	}
	xrtownershipscope ExitMutation = {0};
	__xrtTaskPoolOwnershipBegin(pPool, &ExitMutation);
	/* Startup rollback never publishes Initialized or consumes the context. */
	const xtaskpoolworkerexitownershipv1* pPolicy = pPool->Initialized ? pPool->ExitPolicy : NULL;
	ptr pExitData = pPool->ExitData;
	__xrtTaskPoolOwnershipEnd(pPool, &ExitMutation);
	if (pPolicy) pPolicy->Exit(pExitData);
	__xrtTaskPoolWorkerBegin(pPool, &ExitMutation);
	pWorker->Exited = true;
	(void)xrtCondBroadcast(&pPool->Idle);
	__xrtTaskPoolWorkerEnd(pPool, &ExitMutation);
	return 0;
}



/* 所有提示更新都持有池锁。关闭后出队只能把满载提示 1 改为 0，不会覆盖 -1。 */
static void __xrtTaskPoolCloseLocked(xtaskpool* pPool)
{
	if ( pPool->Closed ) return;
	pPool->Closed = true;
	(void)__xrtAtomicRefCompareExchange(&pPool->SubmitHint, -1, __xrtAtomicRefLoad(&pPool->SubmitHint));
	(void)xrtCondBroadcast(&pPool->Space);
}



/* 停止创建失败的半成品任务池并释放已启动线程。 */
static void __xrtTaskPoolCreateCleanup(xtaskpool* pPool)
{
	(void)xrtMutexLock(&pPool->Lock);
	__xrtTaskPoolCloseLocked(pPool);
	pPool->Shutdown = true;
	(void)xrtCondBroadcast(&pPool->Work);
	(void)xrtMutexUnlock(&pPool->Lock);
	for ( uint32 i = 0; i < pPool->StartedThreads; i++ ) {
		(void)xrtThreadWait(pPool->Workers[i].Thread);
		xrtThreadDestroy(pPool->Workers[i].Thread);
	}
	(void)xrtCondUnit(&pPool->Space);
	(void)xrtCondUnit(&pPool->Idle);
	(void)xrtCondUnit(&pPool->Work);
	(void)xrtMutexUnit(&pPool->Lock);
	(void)xrtMutexUnit(&pPool->OwnershipLock);
	xrtFree(pPool->Workers);
	xrtFree(pPool);
}



/* 创建有界任务池并启动全部工作线程。 */
static xtaskpool* __xrtTaskPoolCreate(const xtaskpoolconfig* pConfig,
	ptr pExitData, const xtaskpoolworkerexitownershipv1* pExitPolicy)
{
	xtaskpoolconfig tConfig;
	xtaskpool* pPool;
	xerror* pError;
	bool bDefaultThreads;

	memset(&tConfig, 0, sizeof(tConfig));
	if ( pConfig != NULL ) {
		tConfig = *pConfig;
	}
	bDefaultThreads = tConfig.Threads == 0;
	if ( bDefaultThreads ) {
		tConfig.Threads = __xrtProcessorCount();
		if ( tConfig.Threads > XRT_TASK_POOL_THREAD_LIMIT ) {
			tConfig.Threads = XRT_TASK_POOL_THREAD_LIMIT;
		}
	}
	if ( tConfig.QueueLimit == 0 ) {
		tConfig.QueueLimit = XRT_TASK_POOL_QUEUE_LIMIT_DEFAULT;
	}
	if ( tConfig.Threads > XRT_TASK_POOL_THREAD_LIMIT ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	pPool = (xtaskpool*)xrtCalloc(1, sizeof(xtaskpool));
	if ( pPool == NULL ) {
		return NULL;
	}
	pPool->ThreadCount = tConfig.Threads;
	pPool->References = 1;
	pPool->OwnerHeld = true;
	pPool->QueueLimit = tConfig.QueueLimit;
	pPool->StackSize = tConfig.StackSize;
	pPool->ExitData = pExitData;
	pPool->ExitPolicy = pExitPolicy;
	if ( !xrtMutexInit(&pPool->Lock) ) {
		xrtFree(pPool);
		return NULL;
	}
	if ( !xrtMutexInit(&pPool->OwnershipLock) ) {
		(void)xrtMutexUnit(&pPool->Lock);
		xrtFree(pPool);
		return NULL;
	}
	if ( !xrtCondInit(&pPool->Work) ) {
		(void)xrtMutexUnit(&pPool->OwnershipLock);
		(void)xrtMutexUnit(&pPool->Lock);
		xrtFree(pPool);
		return NULL;
	}
	if ( !xrtCondInit(&pPool->Idle) ) {
		(void)xrtMutexUnit(&pPool->OwnershipLock);
		(void)xrtCondUnit(&pPool->Work);
		(void)xrtMutexUnit(&pPool->Lock);
		xrtFree(pPool);
		return NULL;
	}
	if ( !xrtCondInit(&pPool->Space) ) {
		(void)xrtMutexUnit(&pPool->OwnershipLock);
		(void)xrtCondUnit(&pPool->Idle);
		(void)xrtCondUnit(&pPool->Work);
		(void)xrtMutexUnit(&pPool->Lock);
		xrtFree(pPool);
		return NULL;
	}
	pPool->Workers = (xrt_task_worker*)xrtCalloc(
		tConfig.Threads,
		sizeof(xrt_task_worker)
	);
	if ( pPool->Workers == NULL ) {
		(void)xrtMutexUnit(&pPool->OwnershipLock);
		(void)xrtCondUnit(&pPool->Space);
		(void)xrtCondUnit(&pPool->Idle);
		(void)xrtCondUnit(&pPool->Work);
		(void)xrtMutexUnit(&pPool->Lock);
		xrtFree(pPool);
		return NULL;
	}

	/* 持有池锁发布线程对象，确保工作入口不会观察到半初始化槽位。 */
	for ( uint32 i = 0; i < tConfig.Threads; i++ ) {
		xrt_task_worker* pWorker = &pPool->Workers[i];

		pWorker->Pool = pPool;
		(void)xrtMutexLock(&pPool->Lock);
		pWorker->Thread = xrtThreadCreate(
			__xrtTaskPoolWorker,
			pWorker,
			tConfig.StackSize
		);
		if ( pWorker->Thread != NULL ) {
			pPool->StartedThreads++;
		}
		(void)xrtMutexUnlock(&pPool->Lock);
		if ( pWorker->Thread == NULL ) {
			pError = xrtTakeError();
			if ( pError == NULL ) {
				__xrtErrorSetInternal();
				pError = xrtTakeError();
			}
			__xrtTaskPoolCreateCleanup(pPool);
			__xrtErrorRestoreOwned(pError);
			return NULL;
		}
	}
	xrtownershipscope Mutation = {0};
	__xrtTaskPoolOwnershipBegin(pPool, &Mutation);
	pPool->Initialized = true;
	__xrtTaskPoolOwnershipEnd(pPool, &Mutation);
	return pPool;
}

XRT_API xtaskpool* xrtTaskPoolCreate(const xtaskpoolconfig* pConfig)
{ return __xrtTaskPoolCreate(pConfig, NULL, NULL); }
XRT_API xtaskpool* xrtTaskPoolCreateOwnedExitV1(const xtaskpoolconfig* pConfig,
	ptr pData, const xtaskpoolworkerexitownershipv1* pPolicy)
{
	if (!pData || !pPolicy || pPolicy->size != sizeof(*pPolicy) || !pPolicy->Exit || !pPolicy->Drop ||
		!pPolicy->Ops || !pPolicy->Ops->Count || !pPolicy->Ops->Trace) {
		__xrtErrorSetInvalidArgument(); return NULL;
	}
	return __xrtTaskPoolCreate(pConfig, pData, pPolicy);
}



typedef enum xrt_task_submit_stop {
	XRT_TASK_SUBMIT_NONE = 0,
	XRT_TASK_SUBMIT_CLOSED,
	XRT_TASK_SUBMIT_FULL,
	XRT_TASK_SUBMIT_TIMEOUT,
	XRT_TASK_SUBMIT_CANCELLED,
	XRT_TASK_SUBMIT_WORKER,
	XRT_TASK_SUBMIT_ERROR
} xrt_task_submit_stop;



/* 等待取消仅限容量等待期间，不会成为已受理任务的父令牌。 */
typedef struct xrt_task_pool_wait {
	double Deadline;
	xcancel* Caller;
	xcancel* Group;
} xrt_task_pool_wait;



/* 满载时判断是否还需等待，槽位可用或任务本身已取消时仍优先受理。 */
static xrt_task_submit_stop __xrtTaskPoolWaitStop(const xrt_task_pool_wait* pWait)
{
	if ( !pWait ) return XRT_TASK_SUBMIT_FULL;
	if ( (pWait->Caller && xrtCancelRequested(pWait->Caller)) ||
		(pWait->Group && xrtCancelRequested(pWait->Group)) ) return XRT_TASK_SUBMIT_CANCELLED;
	return (pWait->Deadline == 0 || __xrtWaitExpired(pWait->Deadline))
		? XRT_TASK_SUBMIT_TIMEOUT : XRT_TASK_SUBMIT_NONE;
}



/* 按立即或可等待模式提交，并且只在受理成功后取得任务数据所有权。 */
static xfuture* __xrtTaskPoolSubmitBody(
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs,
	xfutureownershiptrace pResultTrace,
	const xfuturepayloadownershipv1* pResultPolicy,
	const xtaskdataownershipv1* pDataPolicy,
	const xrt_task_pool_wait* pWait
)
{
	xrt_task_job* pJob;
	xfuture* pFuture;
	xcancelwatch* arrWatch[3]; /* 任务、调用方和任务组。 */
	size_t iWatches = 0;
	xerror* pWaitError = NULL;
	xrt_task_job* pCancelledList = NULL;
	xrt_task_submit_stop Stop = XRT_TASK_SUBMIT_NONE;
	bool bCancelled = false;
	bool bPrepared = false;
	xcancel* pTaskCancel = NULL;

	if ( (pPool == NULL) || (pProc == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	/* 只为可直接拒绝的提交提前加锁，复核可用槽位和关闭状态。 */
	int32 iHint = __xrtAtomicRefLoad(&pPool->SubmitHint);
	if ( iHint ) Stop = iHint < 0 ? XRT_TASK_SUBMIT_CLOSED : __xrtTaskPoolWaitStop(pWait);
	if ( Stop != XRT_TASK_SUBMIT_NONE ) {
		(void)xrtMutexLock(&pPool->Lock);
		if ( pPool->Closed ) {
			Stop = XRT_TASK_SUBMIT_CLOSED;
		} else if ( pPool->QueueDepth < pPool->QueueLimit ||
			(pArgs && xrtCancelRequested(pArgs->Cancel)) ) {
			Stop = XRT_TASK_SUBMIT_NONE;
		} else {
			pCancelledList = __xrtTaskPoolPruneCancelledLocked(pPool);
			if ( pCancelledList ) Stop = XRT_TASK_SUBMIT_NONE;
			else if ( pWait && __xrtTaskPoolIsWorker(pPool) ) Stop = XRT_TASK_SUBMIT_WORKER;
		}
		if ( Stop != XRT_TASK_SUBMIT_NONE ) pPool->Rejected++;
		(void)xrtMutexUnlock(&pPool->Lock);
		if ( Stop != XRT_TASK_SUBMIT_NONE ) goto Rejected;
	}
	pJob = __xrtTaskCreateOwned(pProc, pData, pArgs, pDataPolicy, &pFuture);
	/* 受理前 Future 尚未公开，只有父令牌可能取消此任务。 */
	if ( pJob && pArgs && pArgs->Cancel ) pTaskCancel = pJob->Cancel;
	/* 先读取传入参数，再在锁外运行旧任务的析构；分配失败也要完成回收。 */
	if ( pCancelledList ) {
		if ( !pJob ) pWaitError = xrtTakeError();
		__xrtTaskPoolFinishCancelled(pPool, pCancelledList);
		if ( pWaitError ) __xrtErrorRestoreOwned(pWaitError);
	}
	if ( pJob == NULL ) {
		return NULL;
	}
	pJob->ResultTrace = pResultTrace;
	pJob->ResultPolicy = pResultPolicy;

	(void)xrtMutexLock(&pPool->Lock);
	for ( ;; ) {
		if ( pPool->Closed ) {
			Stop = XRT_TASK_SUBMIT_CLOSED;
			break;
		}
		bCancelled = pTaskCancel && xrtCancelRequested(pTaskCancel);
		if ( bCancelled || (pPool->QueueDepth < pPool->QueueLimit) ) {
			break;
		}

		Stop = pWait && !bPrepared && __xrtTaskPoolIsWorker(pPool)
			? XRT_TASK_SUBMIT_WORKER : __xrtTaskPoolWaitStop(pWait);
		if ( Stop == XRT_TASK_SUBMIT_NONE && !bPrepared &&
			(pTaskCancel || pWait->Caller || pWait->Group) ) {
			xcancel* arrCancel[] = { pTaskCancel, pWait->Caller, pWait->Group };

			/* 注册时可能同步回调。锁外装配后必须重新检查槽位、关闭及取消。 */
			(void)xrtMutexUnlock(&pPool->Lock);
			for ( size_t i = 0; i < sizeof(arrCancel) / sizeof(arrCancel[0]); i++ ) {
				if ( !arrCancel[i] ) continue;
				arrWatch[iWatches] = xrtCancelWatch(arrCancel[i], __xrtTaskPoolWakeWaiters, pPool);
				if ( !arrWatch[iWatches] ) {
					Stop = XRT_TASK_SUBMIT_ERROR;
					pWaitError = xrtTakeError();
					goto Cleanup;
				}
				iWatches++;
			}
			bPrepared = true;
			(void)xrtMutexLock(&pPool->Lock);
			continue;
		}

		/* 有可回收槽位时仍优先受理。把扫描放在监听注册之后，避免首次阻塞扫两遍。 */
		pCancelledList = __xrtTaskPoolPruneCancelledLocked(pPool);
		if ( pCancelledList != NULL ) {
			(void)xrtMutexUnlock(&pPool->Lock);
			__xrtTaskPoolFinishCancelled(pPool, pCancelledList);
			(void)xrtMutexLock(&pPool->Lock);
			Stop = XRT_TASK_SUBMIT_NONE;
			continue;
		}
		if ( Stop != XRT_TASK_SUBMIT_NONE ) break;
		bPrepared = true;
		pPool->SpaceWaiters++;
		xwaitresult Result = __xrtCondWaitUntil(&pPool->Space, &pPool->Lock, pWait->Deadline);
		pPool->SpaceWaiters--;
		if ( Result == XWAIT_ERROR ) {
			Stop = XRT_TASK_SUBMIT_ERROR;
			pWaitError = xrtTakeError();
			break;
		}
	}

	if ( Stop == XRT_TASK_SUBMIT_NONE ) {
		__xrtTaskAccept(pJob);
		pPool->Submitted++;
		/* 已取消的任务不占槽位，但析构和 Future 完成前仍计入排空等待。 */
		pPool->Queued++;
		if ( !bCancelled ) {
			if ( pPool->Tail != NULL ) {
				pPool->Tail->Next = pJob;
			} else {
				pPool->Head = pJob;
			}
			pPool->Tail = pJob;
			if ( ++pPool->QueueDepth == pPool->QueueLimit ) {
				(void)__xrtAtomicRefCompareExchange(&pPool->SubmitHint, 1, 0);
			}
			(void)xrtCondSignal(&pPool->Work);
		}
	} else {
		pPool->Rejected++;
	}
	(void)xrtMutexUnlock(&pPool->Lock);
Cleanup:
	while ( iWatches ) xrtCancelUnwatch(arrWatch[--iWatches]);

	if ( Stop != XRT_TASK_SUBMIT_NONE ) {
		__xrtTaskDestroy(pJob, false);
Rejected:
		if ( Stop == XRT_TASK_SUBMIT_CLOSED ) {
			__xrtErrorSetClosed();
		} else if ( Stop == XRT_TASK_SUBMIT_FULL ) {
			__xrtErrorSetAgain();
		} else if ( Stop == XRT_TASK_SUBMIT_TIMEOUT ) {
			__xrtErrorSetTimeout();
		} else if ( Stop == XRT_TASK_SUBMIT_CANCELLED ) {
			__xrtErrorSetCancelled();
		} else if ( Stop == XRT_TASK_SUBMIT_WORKER ) {
			__xrtErrorSetInvalidState();
		} else if ( pWaitError != NULL ) {
			__xrtErrorRestoreOwned(pWaitError);
		} else {
			__xrtErrorSetInternal();
		}
		return NULL;
	}
	if ( bCancelled ) {
		__xrtTaskPoolFinishCancelled(pPool, pJob);
	}
	return pFuture;
}

static xfuture* __xrtTaskPoolSubmit(xtaskpool* pPool, xtaskproc pProc, ptr pData,
	const xtaskargs* pArgs, xfutureownershiptrace pResultTrace,
	const xfuturepayloadownershipv1* pResultPolicy, const xtaskdataownershipv1* pDataPolicy,
	const xrt_task_pool_wait* pWait)
{
	if (!__xrtTaskPoolEnter(pPool, false)) return NULL;
	xfuture* pFuture = __xrtTaskPoolSubmitBody(pPool, pProc, pData, pArgs,
		pResultTrace, pResultPolicy, pDataPolicy, pWait);
	__xrtTaskPoolLeave(pPool); return pFuture;
}



/* 立即尝试提交；队列已满时返回 AGAIN。 */
XRT_API xfuture* xrtTaskSubmit(
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs
)
{
	return __xrtTaskPoolSubmit(
		pPool,
		pProc,
		pData,
		pArgs,
		NULL,
		NULL,
		NULL,
		NULL
	);
}



XRT_API xfuture* xrtTaskSubmitTraced(
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs,
	xfutureownershiptrace pResultTrace
)
{
	if ( pResultTrace == NULL ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	return __xrtTaskPoolSubmit(pPool, pProc, pData, pArgs,
		pResultTrace, NULL, NULL, NULL);
}

XRT_API xfuture* xrtTaskSubmitOwnedPolicyV1(xtaskpool* pPool, xtaskproc pProc,
	ptr pData, const xtaskargs* pArgs, const xfuturepayloadownershipv1* pPolicy)
{
	if (pPolicy == NULL || pPolicy->size != sizeof(*pPolicy) || pPolicy->Drop == NULL || pPolicy->Trace == NULL) {
		__xrtErrorSetInvalidArgument(); return NULL;
	}
	return __xrtTaskPoolSubmit(pPool, pProc, pData, pArgs,
		pPolicy->Trace, pPolicy, NULL, NULL);
}

XRT_API xfuture* xrtTaskSubmitOwnedJobV1(xtaskpool* pPool, ptr pData, xcancel* pCancel,
	const xtaskdataownershipv1* pDataPolicy, const xfuturepayloadownershipv1* pResultPolicy)
{
	if (pData == NULL || pDataPolicy == NULL || pDataPolicy->size != sizeof(*pDataPolicy) ||
		pDataPolicy->Proc == NULL || pDataPolicy->Drop == NULL || pDataPolicy->Ops == NULL ||
		pDataPolicy->Ops->Count == NULL || pDataPolicy->Ops->Trace == NULL ||
		pResultPolicy == NULL || pResultPolicy->size != sizeof(*pResultPolicy) ||
		pResultPolicy->Drop == NULL || pResultPolicy->Trace == NULL) {
		__xrtErrorSetInvalidArgument(); return NULL;
	}
	xtaskargs Args = {pCancel, pDataPolicy->Drop, NULL};
	return __xrtTaskPoolSubmit(pPool, pDataPolicy->Proc, pData, &Args,
		pResultPolicy->Trace, pResultPolicy, pDataPolicy, NULL);
}



xfuture* __xrtTaskPoolSubmitWait(xtaskpool* pPool, xtaskproc pProc, ptr pData,
	const xtaskargs* pArgs, double iDeadline, xcancel* pCaller, xcancel* pGroupCancel)
{
	xrt_task_pool_wait Wait = { iDeadline, pCaller, pGroupCancel };

	return __xrtTaskPoolSubmit(pPool, pProc, pData, pArgs, NULL, NULL, NULL, &Wait);
}



/* 永久等待队列槽位后提交。 */
XRT_API xfuture* xrtTaskSubmitWait(
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs
)
{
	return __xrtTaskSubmitUntilCancel(
		pPool,
		pProc,
		pData,
		pArgs,
		INFINITY,
		NULL
	);
}



/* 在相对超时内等待队列槽位后提交。 */
XRT_API xfuture* xrtTaskSubmitFor(
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs,
	int64 iTimeout
)
{
	return xrtTaskSubmitForCancel(pPool, pProc, pData, pArgs, iTimeout, NULL);
}



XRT_API xfuture* xrtTaskSubmitForCancel(
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs,
	int64 iTimeout,
	xcancel* pCancel
)
{
	double iDeadline = iTimeout == 0 ? 0 : __xrtWaitAfter(iTimeout);
	return __xrtTaskSubmitUntilCancel(pPool, pProc, pData, pArgs, iDeadline, pCancel);
}



/* 等待到指定截止时间后提交。 */
XRT_API xfuture* __xrtTaskSubmitUntil(
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs,
	double iDeadline
)
{
	return __xrtTaskSubmitUntilCancel(
		pPool,
		pProc,
		pData,
		pArgs,
		iDeadline,
		NULL
	);
}



/* 等待队列槽位、截止时间或调用方取消中的首个事件。 */
XRT_API xfuture* __xrtTaskSubmitUntilCancel(
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs,
	double iDeadline,
	xcancel* pCancel
)
{
    if ( !__xrtWaitValid(iDeadline) ) { return NULL; }

	return __xrtTaskPoolSubmitWait(pPool, pProc, pData, pArgs, iDeadline, pCancel, NULL);
}



/*
	投递一个无分配资源回收过程。
	该内部通道不受普通队列上限和 Closed 状态影响，但调用方必须保证池仍存活。
*/
static void __xrtTaskPoolFinalizeBody(
	xtaskpool* pPool,
	xrt_task_finalizer* pFinalizer,
	xrt_task_finalizer_proc pProc,
	ptr pData
)
{
	/*
		内部调用点都在资源所有权已转移后到达这里。
		参数失效时同步回收是最后一道防泄漏保护，不属于正常执行路径。
	*/
	if ( (pPool == NULL) ||
		(pFinalizer == NULL) ||
		(pProc == NULL) ) {
		if ( pProc != NULL ) {
			pProc(pData);
		}
		return;
	}

	pFinalizer->Next = NULL;
	pFinalizer->Proc = pProc;
	pFinalizer->Data = pData;
	(void)xrtMutexLock(&pPool->Lock);
	if ( pPool->FinalizerTail != NULL ) {
		pPool->FinalizerTail->Next = pFinalizer;
	} else {
		pPool->FinalizerHead = pFinalizer;
	}
	pPool->FinalizerTail = pFinalizer;
	pPool->FinalizerQueued++;
	(void)xrtCondSignal(&pPool->Work);
	(void)xrtMutexUnlock(&pPool->Lock);
}



/* 停止接收普通任务；工作线程保留到 Destroy，以便回收已受理资源。 */
static bool __xrtTaskPoolCloseBody(xtaskpool* pPool)
{
	if ( pPool == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	(void)xrtMutexLock(&pPool->Lock);
	__xrtTaskPoolCloseLocked(pPool);
	if ( __xrtTaskPoolIdleLocked(pPool) ) {
		(void)xrtCondBroadcast(&pPool->Idle);
	}
	(void)xrtMutexUnlock(&pPool->Lock);
	return true;
}

void __xrtTaskPoolFinalize(xtaskpool* pPool, xrt_task_finalizer* pFinalizer,
	xrt_task_finalizer_proc pProc, ptr pData)
{
	if (!pPool || !pFinalizer || !pProc) {
		__xrtTaskPoolFinalizeBody(pPool, pFinalizer, pProc, pData); return;
	}
	/* Internal submitters already own accepted resource-lifetime credit. A
	 * joined/retired pool is a violated caller lifetime, not permission to run
	 * its resource destructor on an arbitrary thread. */
	if (!__xrtTaskPoolEnter(pPool, false)) abort();
	__xrtTaskPoolFinalizeBody(pPool, pFinalizer, pProc, pData);
	__xrtTaskPoolLeave(pPool);
}

XRT_API bool xrtTaskPoolClose(xtaskpool* pPool)
{
	if (!__xrtTaskPoolEnter(pPool, false)) return false;
	bool bClosed = __xrtTaskPoolCloseBody(pPool);
	__xrtTaskPoolLeave(pPool); return bClosed;
}



/* 取出一个尚未通知取消的运行任务令牌。 */
static xcancel* __xrtTaskPoolNextRunningCancel(xtaskpool* pPool)
{
	xcancel* pCancel = NULL;

	(void)xrtMutexLock(&pPool->Lock);
	xrt_task_job* pJob = pPool->RunningHead;
	if ( pJob != NULL ) {
		pCancel = xrtCancelRef(pJob->Cancel);
		if ( pCancel != NULL ) __xrtTaskPoolRunningRemoveLocked(pJob);
	}
	(void)xrtMutexUnlock(&pPool->Lock);
	return pCancel;
}



/* 取消排队任务，并在池锁外逐个通知运行任务。 */
static bool __xrtTaskPoolCancelBody(xtaskpool* pPool)
{
	xrt_task_job* pList;

	if ( pPool == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	(void)xrtMutexLock(&pPool->Lock);
	__xrtTaskPoolCloseLocked(pPool);
	pPool->Cancelling = true;
	pList = pPool->Head;
	pPool->Head = NULL;
	pPool->Tail = NULL;
	pPool->QueueDepth = 0;
	(void)xrtCondBroadcast(&pPool->Work);
	(void)xrtMutexUnlock(&pPool->Lock);

	/* 排队计数直到对应 Future 完成后才减少，保持 Wait 的严格含义。 */
	__xrtTaskPoolFinishCancelled(pPool, pList);

	for ( ;; ) {
		xcancel* pCancel = __xrtTaskPoolNextRunningCancel(pPool);

		if ( pCancel == NULL ) {
			break;
		}
		(void)xrtCancelRequest(pCancel);
		xrtCancelDestroy(pCancel);
	}
	return true;
}

XRT_API bool xrtTaskPoolCancel(xtaskpool* pPool)
{
	if (!__xrtTaskPoolEnter(pPool, false)) return false;
	bool bCancelled = __xrtTaskPoolCancelBody(pPool);
	__xrtTaskPoolLeave(pPool); return bCancelled;
}



/* 永久等待已关闭任务池排空。 */
XRT_API xwaitresult xrtTaskPoolWait(xtaskpool* pPool)
{
	return __xrtTaskPoolWaitUntilCancel(
		pPool,
		INFINITY,
		NULL
	);
}



/* 在相对毫秒数内等待已关闭任务池排空。 */
XRT_API xwaitresult xrtTaskPoolWaitFor(xtaskpool* pPool, int64 iTimeout)
{
	return xrtTaskPoolWaitForCancel(pPool, iTimeout, NULL);
}



XRT_API xwaitresult xrtTaskPoolWaitForCancel(
	xtaskpool* pPool,
	int64 iTimeout,
	xcancel* pCancel
)
{
	double iDeadline = iTimeout == 0 ? 0 : __xrtWaitAfter(iTimeout);
	return __xrtTaskPoolWaitUntilCancel(pPool, iDeadline, pCancel);
}



/* 等待已关闭任务池中的全部任务完成到指定截止时间。 */
XRT_API xwaitresult __xrtTaskPoolWaitUntil(xtaskpool* pPool, double iDeadline)
{
	return __xrtTaskPoolWaitUntilCancel(pPool, iDeadline, NULL);
}



/* 等待排空、截止时间或调用方取消；已经排空时完成优先。 */
static xwaitresult __xrtTaskPoolWaitUntilCancelBody(
	xtaskpool* pPool,
	double iDeadline,
	xcancel* pCancel
)
{
	xcancelwatch* pWatch = NULL;
	xerror* pWaitError = NULL;
	xwaitresult Result = XWAIT_OK;

	if ( pPool == NULL ) {
		__xrtErrorSetInvalidArgument();
		return XWAIT_ERROR;
	}
	if ( __xrtTaskPoolIsWorker(pPool) ) {
		__xrtErrorSetInvalidState();
		return XWAIT_ERROR;
	}
	(void)xrtMutexLock(&pPool->Lock);
	if ( !pPool->Closed ) {
		(void)xrtMutexUnlock(&pPool->Lock);
		__xrtErrorSetInvalidState();
		return XWAIT_ERROR;
	}
	while ( !__xrtTaskPoolIdleLocked(pPool) ) {
		if ( (pCancel != NULL) && xrtCancelRequested(pCancel) ) {
			Result = XWAIT_CANCELLED;
			break;
		}
		if ( iDeadline == 0 || __xrtWaitExpired(iDeadline) ) {
			Result = XWAIT_TIMEOUT;
			break;
		}
		/* 只有确实要睡眠时才分配监听。注册可同步回调，重新加锁后复查排空。 */
		if ( pCancel && !pWatch ) {
			(void)xrtMutexUnlock(&pPool->Lock);
			pWatch = xrtCancelWatch(pCancel, __xrtTaskPoolWakeWaiters, pPool);
			if ( !pWatch ) return XWAIT_ERROR;
			(void)xrtMutexLock(&pPool->Lock);
			continue;
		}
		Result = __xrtCondWaitUntil(&pPool->Idle, &pPool->Lock, iDeadline);
		if ( Result == XWAIT_ERROR ) {
			pWaitError = xrtTakeError();
			break;
		}
		if ( Result == XWAIT_TIMEOUT ) {
			if ( __xrtTaskPoolIdleLocked(pPool) ) {
				Result = XWAIT_OK;
			}
			break;
		}
	}
	(void)xrtMutexUnlock(&pPool->Lock);
	if ( pWatch ) xrtCancelUnwatch(pWatch);
	if ( pWaitError != NULL ) {
		__xrtErrorRestoreOwned(pWaitError);
	} else if ( Result == XWAIT_ERROR ) {
		__xrtErrorSetInternal();
	}
	return Result;
}

XRT_API xwaitresult __xrtTaskPoolWaitUntilCancel(xtaskpool* pPool, double iDeadline, xcancel* pCancel)
{
    if ( !__xrtWaitValid(iDeadline) ) { return XWAIT_ERROR; }

	if (!__xrtTaskPoolEnter(pPool, false)) return XWAIT_ERROR;
	xwaitresult Result = __xrtTaskPoolWaitUntilCancelBody(pPool, iDeadline, pCancel);
	__xrtTaskPoolLeave(pPool); return Result;
}



/* 复制任务池统计快照。 */
static bool __xrtTaskPoolGetBody(const xtaskpool* pPool, xtaskpoolstats* pStats)
{
	if ( (pPool == NULL) || (pStats == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	(void)xrtMutexLock((xmutex*)&pPool->Lock);
	pStats->Threads = pPool->ThreadCount;
	pStats->QueueLimit = pPool->QueueLimit;
	pStats->Queued = pPool->Queued;
	pStats->Running = pPool->Running;
	pStats->Submitted = pPool->Submitted;
	pStats->Completed = pPool->Completed;
	pStats->Succeeded = pPool->Succeeded;
	pStats->Failed = pPool->Failed;
	pStats->Cancelled = pPool->Cancelled;
	pStats->Rejected = pPool->Rejected;
	pStats->Closed = pPool->Closed;
	pStats->Cancelling = pPool->Cancelling;
	(void)xrtMutexUnlock((xmutex*)&pPool->Lock);
	return true;
}

XRT_API bool xrtTaskPoolGet(const xtaskpool* pPool, xtaskpoolstats* pStats)
{
	if (!__xrtTaskPoolEnter((xtaskpool*)pPool, false)) return false;
	bool bGot = __xrtTaskPoolGetBody(pPool, pStats);
	__xrtTaskPoolLeave((xtaskpool*)pPool); return bGot;
}



/* Joined control/thread allocations are uniquely contained resources. Keep
 * the locks/conditions with the shell until the last actual reference drops. */
static bool __xrtTaskPoolRetire(xtaskpool* pPool, size_t iEntries)
{
	xrtownershipscope Mutation = {0};
	__xrtTaskPoolOwnershipBegin(pPool, &Mutation);
	if (pPool->Retired) { __xrtTaskPoolOwnershipEnd(pPool, &Mutation); return true; }
	if (!pPool->Joined || pPool->Joining || pPool->Retiring || pPool->Resources || pPool->Entries != iEntries) {
		__xrtTaskPoolOwnershipEnd(pPool, &Mutation); return false;
	}
	pPool->Retiring = true;
	xrt_task_worker* pWorkers = pPool->Workers; uint32 iCount = pPool->StartedThreads;
	pPool->Workers = NULL; pPool->StartedThreads = 0;
	ptr pExitData = pPool->ExitData;
	const xtaskpoolworkerexitownershipv1* pExitPolicy = pPool->ExitPolicy;
	pPool->ExitData = NULL; pPool->ExitPolicy = NULL;
	__xrtTaskPoolOwnershipEnd(pPool, &Mutation);
	for (uint32 i = 0; i < iCount; ++i) {
		if (!pWorkers[i].Exited || pWorkers[i].Parked) abort();
		xrtThreadDestroy(pWorkers[i].Thread);
	}
	xrtFree(pWorkers);
	if (pExitPolicy) pExitPolicy->Drop(pExitData, NULL);
	__xrtTaskPoolOwnershipBegin(pPool, &Mutation);
	pPool->Retired = true; pPool->Retiring = false;
	__xrtTaskPoolOwnershipEnd(pPool, &Mutation); return true;
}

/* Close and drain with every accepted cleanup tail still accounted for. The
 * caller must stop other concurrent access (the existing public contract).
 * A reentrant Destroy refuses before closing or freeing an outer entry's pool. */
XRT_API bool xrtTaskPoolDestroy(xtaskpool* pPool)
{
	if (!pPool) return true;
	if (!__xrtTaskPoolEnter(pPool, true)) return false;
	xrtownershipscope Mutation = {0}; __xrtTaskPoolOwnershipBegin(pPool, &Mutation);
	bool bReady = pPool->Entries == 1 && !pPool->Destroying && !pPool->Joining && !pPool->Retiring &&
		(!pPool->OwnershipClaim || pPool->OwnershipCleared) && !__xrtTaskPoolIsWorker(pPool);
	bool bRetired = pPool->Retired;
	if (bReady) pPool->Destroying = true;
	__xrtTaskPoolOwnershipEnd(pPool, &Mutation);
	if (!bReady) { __xrtTaskPoolLeave(pPool); __xrtErrorSetInvalidState(); return false; }
	if (!bRetired) {
		bReady = __xrtTaskPoolCloseBody(pPool) &&
			__xrtTaskPoolWaitUntilCancelBody(pPool, INFINITY, NULL) == XWAIT_OK;
		__xrtTaskPoolOwnershipBegin(pPool, &Mutation);
		bReady = bReady && pPool->Entries == 1 && !pPool->Resources;
		if (bReady) { pPool->Joining = true; pPool->JoinStarted = true; }
		__xrtTaskPoolOwnershipEnd(pPool, &Mutation);
		if (bReady) {
			__xrtTaskPoolWorkerBegin(pPool, &Mutation);
			pPool->Shutdown = true; (void)xrtCondBroadcast(&pPool->Work);
			__xrtTaskPoolWorkerEnd(pPool, &Mutation);
			for (uint32 i = 0; i < pPool->StartedThreads; ++i)
				if (xrtThreadWait(pPool->Workers[i].Thread) != XWAIT_OK) bReady = false;
			__xrtTaskPoolOwnershipBegin(pPool, &Mutation);
			pPool->Joining = false; pPool->Joined = bReady;
			__xrtTaskPoolOwnershipEnd(pPool, &Mutation);
			if (bReady) bReady = __xrtTaskPoolRetire(pPool, 1);
		}
	}
	__xrtTaskPoolOwnershipBegin(pPool, &Mutation);
	bool bOwner = bReady && pPool->OwnerHeld;
	if (bOwner) pPool->OwnerHeld = false;
	pPool->Destroying = false;
	__xrtTaskPoolOwnershipEnd(pPool, &Mutation);
	if (bOwner) __xrtTaskPoolRelease(pPool);
	__xrtTaskPoolLeave(pPool); return bReady;
}

/* Shared physical stop/join transaction. Freeze serializes the transition
 * against resource admission and queue mutations, but is NEVER held across
 * a worker callback or thread join. iEntries is the caller's real API entry
 * (one) or the collector's authorized unreachable preparation (zero). */
static xwaitresult __xrtTaskPoolTryJoin(xtaskpool* pPool, size_t iEntries,
	const void* pToken, bool bClaimed)
{
	xrtownershipscope Freeze = {0}, Mutation = {0};
	if (!xrtOwnershipFreezeTryBegin(&Freeze)) return XWAIT_TIMEOUT;
	if (bClaimed && (!pToken || pPool->OwnershipClaim != pToken || pPool->OwnershipCleared)) abort();
	bool bInvalid = !bClaimed && (pPool->OwnershipCleared || pPool->OwnershipClaim);
	bool bBusy = pPool->Entries != iEntries || pPool->Resources || pPool->Joining ||
		pPool->Destroying || pPool->Retiring;
	bool bReady = !bInvalid && !bBusy && pPool->Joined;
	bool bJoin = false;
	if (!bInvalid && !bBusy && !bReady) {
		/* Every other API entry is absent. Worker condition wakeups drop
		 * Lock before requesting mutation, so Lock cannot invert freeze. */
		(void)xrtMutexLock(&pPool->Lock);
		if (bClaimed) {
			__xrtTaskPoolCloseLocked(pPool);
		} else if (!pPool->Closed) bInvalid = true;
		if (!bInvalid && __xrtTaskPoolIdleLocked(pPool)) {
			pPool->JoinStarted = true;
			pPool->Shutdown = true;
			(void)xrtCondBroadcast(&pPool->Work);
			bJoin = true;
			for (uint32 i = 0; i < pPool->StartedThreads; ++i)
				if (!pPool->Workers[i].Exited || pPool->Workers[i].Parked) bJoin = false;
			if (bJoin) pPool->Joining = true;
		}
		(void)xrtMutexUnlock(&pPool->Lock);
	}
	if (!xrtOwnershipScopeEnd(&Freeze)) abort();
	if (bInvalid) { __xrtErrorSetInvalidState(); return XWAIT_ERROR; }
	if (bReady) return XWAIT_OK;
	if (!bJoin) return XWAIT_TIMEOUT;
	bool bJoined = true, bFailed = false;
	for (uint32 i = 0; i < pPool->StartedThreads; ++i) {
		xwaitresult Result = xrtThreadWaitFor(pPool->Workers[i].Thread, 0);
		if (Result != XWAIT_OK) { bJoined = false; if (Result != XWAIT_TIMEOUT) bFailed = true; }
	}
	__xrtTaskPoolOwnershipBegin(pPool, &Mutation);
	pPool->Joining = false; pPool->Joined = bJoined;
	/* A concurrent read/control entry during the zero-time join is legal,
	 * but conservatively delays this preparation's ready report. */
	bReady = bJoined && pPool->Entries == iEntries && !pPool->Resources;
	__xrtTaskPoolOwnershipEnd(pPool, &Mutation);
	return bFailed ? XWAIT_ERROR : bReady ? XWAIT_OK : XWAIT_TIMEOUT;
}

XRT_API bool xrtTaskPoolIsCurrentWorkerV1(const xtaskpool* pPool)
{
    if(!pPool){__xrtErrorSetInvalidArgument();return false;}
    xrtownershipscope Mutation={0};
    __xrtTaskPoolOwnershipBegin((xtaskpool*)pPool,&Mutation);
    bool Valid=pPool->Initialized && pPool->References && !pPool->OwnershipCleared;
    bool Current=Valid && __xrtTaskPoolIsWorker((xtaskpool*)pPool);
    __xrtTaskPoolOwnershipEnd((xtaskpool*)pPool,&Mutation);
    if(!Valid)__xrtErrorSetInvalidState();
    return Current;
}

XRT_API xwaitresult xrtTaskPoolTryJoinV1(xtaskpool* pPool)
{
	if (!pPool) { __xrtErrorSetInvalidArgument(); return XWAIT_ERROR; }
	xrtownershipscope Mutation = {0};
	__xrtTaskPoolOwnershipBegin(pPool, &Mutation);
	bool bInvalid = !pPool->Initialized || !pPool->References || pPool->References == SIZE_MAX ||
		pPool->Entries == SIZE_MAX || pPool->OwnershipCleared;
	if (!bInvalid && !pPool->Retiring && __xrtTaskPoolIsWorker(pPool)) bInvalid = true;
	bool bBusy = pPool->Joining || pPool->Destroying || pPool->Retiring;
	if (!bInvalid && !bBusy) { ++pPool->References; ++pPool->Entries; }
	__xrtTaskPoolOwnershipEnd(pPool, &Mutation);
	if (bInvalid) { __xrtErrorSetInvalidState(); return XWAIT_ERROR; }
	if (bBusy) return XWAIT_TIMEOUT;
	xwaitresult Result = __xrtTaskPoolTryJoin(pPool, 1, NULL, false);
	__xrtTaskPoolLeave(pPool); return Result;
}

static bool __xrtTaskPoolOwnershipCount(const void* pData, size_t* pCount)
{
	const xtaskpool* pPool = pData;
	if (!pPool || !pCount || !pPool->Initialized || !pPool->References || pPool->Entries ||
		pPool->Joining || pPool->Destroying || pPool->Retiring || pPool->OwnershipCleared ||
		(pPool->JoinStarted && !pPool->Joined) ||
		((pPool->ExitData == NULL) != (pPool->ExitPolicy == NULL))) return false;
	if (pPool->Running || pPool->RunningHead || pPool->FinalizerQueued || pPool->FinalizerRunning ||
		pPool->FinalizerHead || pPool->FinalizerTail || pPool->Queued != pPool->QueueDepth) return false;
	if (pPool->Retired) {
		if (!pPool->Joined || !pPool->Closed || pPool->Workers || pPool->StartedThreads) return false;
	} else {
		if (!pPool->Workers || pPool->StartedThreads != pPool->ThreadCount) return false;
		for (uint32 i = 0; i < pPool->StartedThreads; ++i) {
			const xrt_task_worker* pWorker = &pPool->Workers[i];
			/* Freeze prevents the next worker mutation. An idle worker may
			 * not have entered its first iteration, or be between iterations;
			 * neither requires Parked. Running/finalizer counters above cover
			 * every callback and cleanup tail. Keep the terminal consistency
			 * checks: an exited worker cannot be parked, and Joined requires
			 * every worker to have exited. No worker reference is fabricated. */
			if (pWorker->Pool != pPool || !pWorker->Thread ||
				(pWorker->Exited ? pWorker->Parked : pPool->Joined)) return false;
		}
	}
	size_t iJobs = 0; const xrt_task_job* pTail = NULL;
	for (const xrt_task_job* pJob = pPool->Head; pJob; pJob = pJob->Next) {
		if (iJobs++ == pPool->Queued || !pJob->Accepted || pJob->Active || pJob->Destroyed ||
			pJob->RunningLink || pJob->RunningNext) return false;
		pTail = pJob;
	}
	if (iJobs != pPool->Queued || pTail != pPool->Tail) return false;
	*pCount = pPool->References; return true;
}
static bool __xrtTaskPoolOwnershipTrace(const void* pData, xrtownershipvisitor pVisit, ptr pContext)
{
	const xtaskpool* pPool = pData; size_t iCount;
	if (!pVisit || !__xrtTaskPoolOwnershipCount(pData, &iCount)) return false;
	if (pPool->ExitPolicy && !pVisit((xrtownershipref){pPool->ExitData, pPool->ExitPolicy->Ops}, pContext)) return false;
	/* One actual accepted executor reference per queued Job. Tail/Next are
	 * non-owning links; do not report duplicates or invent worker RC nodes. */
	for (const xrt_task_job* pJob = pPool->Head; pJob; pJob = pJob->Next)
		if (!pVisit(__xrtTaskOwnership(pJob), pContext)) return false;
	return true;
}
static const xrtownershipops __xrtTaskPoolOwnershipOps = {
	__xrtTaskPoolOwnershipCount, __xrtTaskPoolOwnershipTrace
};
static bool __xrtTaskPoolOwnershipBusy(const void* pData)
{
	const xtaskpool* pPool = pData;
	if (!pPool || !pPool->Initialized || !pPool->References || pPool->OwnershipCleared || pPool->Retired) return false;
	return pPool->Entries || pPool->Joining || pPool->Destroying || pPool->Retiring ||
		(pPool->JoinStarted && !pPool->Joined) ||
		pPool->Running || pPool->FinalizerQueued || pPool->FinalizerRunning;
}
XRT_API const xrtownershipquiescencev1* xrtTaskPoolOwnershipQuiescenceV1Get(void)
{
	static const xrtownershipquiescencev1 Policy = {sizeof(Policy), &__xrtTaskPoolOwnershipOps, __xrtTaskPoolOwnershipBusy};
	return &Policy;
}
XRT_API xrtownershipref xrtTaskPoolOwnership(const xtaskpool* pPool)
{ return (xrtownershipref){pPool, pPool ? &__xrtTaskPoolOwnershipOps : NULL}; }
static bool __xrtTaskPoolHold(const void* pData)
{
	xtaskpool* pPool = (xtaskpool*)pData; xrtownershipscope Mutation = {0}; bool bHeld = false;
	__xrtTaskPoolOwnershipBegin(pPool, &Mutation);
	if (pPool->References && pPool->References < SIZE_MAX && !pPool->OwnershipCleared) {
		++pPool->References; bHeld = true;
	}
	__xrtTaskPoolOwnershipEnd(pPool, &Mutation); return bHeld;
}
static bool __xrtTaskPoolClaim(const void* pData, const void* pToken)
{
	xtaskpool* pPool = (xtaskpool*)pData;
	if (!pToken || pPool->Resources || pPool->OwnershipCleared || (pPool->OwnershipClaim && pPool->OwnershipClaim != pToken)) return false;
	pPool->OwnershipClaim = pToken; return true;
}
static void __xrtTaskPoolRestore(const void* pData, const void* pToken)
{
	xtaskpool* pPool = (xtaskpool*)pData;
	if (!pToken || pPool->OwnershipClaim != pToken || pPool->OwnershipCleared) abort();
	pPool->OwnershipClaim = NULL;
}
static bool __xrtTaskPoolPreparationReady(const void* pData)
{
	const xtaskpool* pPool = pData;
	return pPool->Closed && pPool->Joined && !pPool->Joining && !pPool->Destroying &&
		!pPool->Retiring && !pPool->Entries && !pPool->Resources && __xrtTaskPoolIdleLocked(pPool);
}
static xrtownershipprepareresult __xrtTaskPoolPrepare(const void* pData, const void* pToken)
{
	xwaitresult Result = __xrtTaskPoolTryJoin((xtaskpool*)pData, 0, pToken, true);
	return Result == XWAIT_ERROR ? XRT_OWNERSHIP_PREPARE_FAILED : Result == XWAIT_OK ?
		XRT_OWNERSHIP_PREPARE_READY : XRT_OWNERSHIP_PREPARE_BUSY;
}
static void __xrtTaskPoolClear(const void* pData, const void* pToken)
{
	xtaskpool* pPool = (xtaskpool*)pData;
	if (!pToken || pPool->OwnershipClaim != pToken || pPool->OwnershipCleared || !__xrtTaskPoolPreparationReady(pData)) abort();
	pPool->OwnershipCleared = true;
}
static bool __xrtTaskPoolFinish(const void* pData, const void* pToken)
{
	xtaskpool* pPool = (xtaskpool*)pData;
	if (!pToken || pPool->OwnershipClaim != pToken || !pPool->OwnershipCleared) abort();
	return __xrtTaskPoolRetire(pPool, 0);
}
XRT_API const xrtownershipadapterv1* xrtTaskPoolOwnershipAdapterV2(
	xrtownershipref Reference, const xtaskpoolworkerexitownershipv1* const* pPolicies,
	size_t iPolicyCount, const xrtownershippreparationv1** ppPreparation)
{
	static const xrtownershipadapterv1 Adapter = {sizeof(Adapter), __xrtTaskPoolHold, __xrtTaskPoolRelease,
		__xrtTaskPoolClaim, __xrtTaskPoolRestore, NULL, __xrtTaskPoolClear, __xrtTaskPoolFinish};
	static const xrtownershippreparationv1 Preparation = {sizeof(Preparation), &Adapter,
		__xrtTaskPoolPreparationReady, __xrtTaskPoolPrepare};
	size_t iCount;
	if (!ppPreparation || !Reference.Data || Reference.Ops != &__xrtTaskPoolOwnershipOps ||
		(iPolicyCount && !pPolicies)) return NULL;
	const xtaskpool* pPool = Reference.Data;
	if (pPool->ExitPolicy) {
		bool bKnown = false;
		for (size_t i = 0; i < iPolicyCount; ++i) if (pPolicies[i] == pPool->ExitPolicy) { bKnown = true; break; }
		if (!bKnown) return NULL;
	}
	if (!__xrtTaskPoolOwnershipCount(Reference.Data, &iCount)) return NULL;
	*ppPreparation = &Preparation; return &Adapter;
}
XRT_API const xrtownershipadapterv1* xrtTaskPoolOwnershipAdapterV1(
	xrtownershipref Reference, const xrtownershippreparationv1** ppPreparation)
{ return xrtTaskPoolOwnershipAdapterV2(Reference, NULL, 0, ppPreparation); }

#endif
