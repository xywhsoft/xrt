#include <xrt/detail/wait.h>
#include "../internal/xrt_executor.h"



#if defined(XRT_FEATURE_EXECUTOR)

#if defined(XRT_THREAD_LOCAL)
static XRT_THREAD_LOCAL xrt_executor_worker* __xrtExecutorCurrentWorker;
#endif



static void __xrtExecutorCallbackBegin(xexecutor*, xrt_executor_callback*);
static void __xrtExecutorCallbackEnd(xexecutor*, xrt_executor_callback*);

/* 先确认提交已收口，再读剩余工作数，避免把发布前的短暂无任务当成排空。 */
static bool __xrtExecutorDrained(const xexecutor* pExecutor)
{
	return xrtAtomic32Load(&pExecutor->Submitters, XMEMORY_ACQUIRE) == XRT_EXECUTOR_CLOSED &&
		__xrtExecutorIdle(pExecutor);
}
static bool __xrtExecutorStopping(const xexecutor* pExecutor)
{
	return xrtAtomic32Load(&pExecutor->Shutdown, XMEMORY_ACQUIRE) ||
		(pExecutor->ExitPolicy && __xrtExecutorDrained(pExecutor));
}
static bool __xrtExecutorWaitReady(const xexecutor* pExecutor)
{
	return __xrtExecutorDrained(pExecutor) && (!pExecutor->ExitPolicy ||
		xrtAtomic32Load(&pExecutor->ExitedWorkers, XMEMORY_ACQUIRE) == pExecutor->ThreadCount);
}

/* 返回当前线程是否属于指定执行器，并按需返回本地 Worker。 */
static xrt_executor_worker* __xrtExecutorCurrent(xexecutor* pExecutor)
{
	#if defined(XRT_THREAD_LOCAL)
		xrt_executor_worker* pWorker = __xrtExecutorCurrentWorker;

		return (pWorker != NULL) &&
			(pWorker->Executor == pExecutor) ? pWorker : NULL;
	#else
		xthread* pCurrent = xrtThreadCurrent();

		if ( pCurrent == NULL ) {
			return NULL;
		}
		for ( uint32 i = 0; i < pExecutor->StartedThreads; i++ ) {
			if ( pExecutor->Workers[i].Thread == pCurrent ) {
				return &pExecutor->Workers[i];
			}
		}
		return NULL;
	#endif
}



/* 本地 Worker 从队尾取工作，保持嵌套提交的缓存局部性。 */
static xrt_executor_job* __xrtExecutorPopLocal(
	xrt_executor_worker* pWorker
)
{
	xrt_executor_job* pJob;

	__xrtSpinLock(&pWorker->Lock);
	pJob = pWorker->Tail;
	if ( pJob != NULL ) {
		pWorker->Tail = pJob->Previous;
		if ( pWorker->Tail == NULL ) {
			pWorker->Head = NULL;
		} else {
			pWorker->Tail->Next = NULL;
		}
		pJob->Previous = NULL;
		pJob->Next = NULL;
		pWorker->Queued--;
	}
	__xrtSpinUnlock(&pWorker->Lock);
	return pJob;
}



/* 空闲 Worker 从其他队列的最旧端窃取，避免与所有者竞争同一端。 */
static xrt_executor_job* __xrtExecutorSteal(
	xrt_executor_worker* pWorker
)
{
	xexecutor* pExecutor = pWorker->Executor;

	for ( uint32 i = 1; i < pExecutor->ThreadCount; i++ ) {
		uint32 iIndex = (pWorker->Index + i) % pExecutor->ThreadCount;
		xrt_executor_worker* pVictim = &pExecutor->Workers[iIndex];
		xrt_executor_job* pJob;

		__xrtSpinLock(&pVictim->Lock);
		pJob = pVictim->Head;
		if ( pJob != NULL ) {
			pVictim->Head = pJob->Next;
			if ( pVictim->Head == NULL ) {
				pVictim->Tail = NULL;
			} else {
				pVictim->Head->Previous = NULL;
			}
			pJob->Previous = NULL;
			pJob->Next = NULL;
			pVictim->Queued--;
		}
		__xrtSpinUnlock(&pVictim->Lock);
		if ( pJob != NULL ) {
			return pJob;
		}
	}
	return NULL;
}



/* 入睡前与发布、Sleepers 共用同一全序。并发出队时多探测一次无害。 */
static inline bool __xrtExecutorHasWork(const xexecutor* pExecutor)
{
	uint64 iSubmitted = xrtAtomic64Load(&pExecutor->Submitted, XMEMORY_SEQ_CST);
	return __xrtExecutorQueued(iSubmitted, xrtAtomic64Load(&pExecutor->Load, XMEMORY_ACQUIRE)) != 0;
}



/* 从队列转入运行，取消项直到清理完成才离开运行状态。 */
static inline void __xrtExecutorStartJobs(xexecutor* pExecutor, uint32 iCount)
{
	(void)xrtAtomic64FetchAdd(&pExecutor->Load, ((uint64)iCount << 32) + iCount, XMEMORY_ACQ_REL);
}



/* 优先取得本地工作，本地为空时再遍历其他 Worker。 */
static xrt_executor_job* __xrtExecutorTake(
	xrt_executor_worker* pWorker
)
{
	xrt_executor_job* pJob = __xrtExecutorPopLocal(pWorker);

	if ( pJob == NULL ) {
		pJob = __xrtExecutorSteal(pWorker);
	}
	if ( pJob != NULL ) {
		if (pJob->Active || pJob->Finished || __xrtAtomicRefLoad(&pJob->RefCount) <= 0) abort();
		pJob->Active = true;
	}
	return pJob;
}



/* 关闭、最后一个工作完成和最后一个 Worker 退出时，在同一把锁下检查并通知。 */
static void __xrtExecutorNotifyDrain(xexecutor* pExecutor, bool bClosing)
{
	(void)xrtMutexLock(&pExecutor->SleepLock);
	if ( bClosing || (pExecutor->ExitPolicy && __xrtExecutorDrained(pExecutor)) ) {
		(void)xrtCondBroadcast(&pExecutor->Work);
	}
	if ( __xrtExecutorWaitReady(pExecutor) ) {
		(void)xrtCondBroadcast(&pExecutor->Idle);
	}
	(void)xrtMutexUnlock(&pExecutor->SleepLock);
}



/* 唤醒一个或全部休眠 Worker；批量工作允许多个 Worker 立即窃取。 */
void __xrtExecutorWake(xexecutor* pExecutor, bool bBatch)
{
	/* 关闭和销毁必须无条件取得休眠锁，防止在检查停止条件和入睡之间丢失通知。 */
	(void)xrtMutexLock(&pExecutor->SleepLock);
	if ( bBatch ) {
		(void)xrtCondBroadcast(&pExecutor->Work);
	} else if ( __xrtExecutorHasWork(pExecutor) ) {
		/* 等锁期间任务可能已被取走，队列为空时无需再唤醒一个线程。 */
		(void)xrtCondSignal(&pExecutor->Work);
	}
	(void)xrtMutexUnlock(&pExecutor->SleepLock);
}



/* 用户清理完成后归还槽位。工作线程可直接接手下一项，取消路径只结算当前项。 */
static xrt_executor_job* __xrtExecutorComplete(
	xexecutor* pExecutor, xrt_executor_job* pJob, xrt_executor_worker* pWorker
)
{
	xrtownershipscope Mutation = {0}; __xrtExecutorMutationBegin(&Mutation);
	if (!pJob->Active || pJob->Finished) abort();
	pJob->Data = NULL; pJob->Destroy = NULL; pJob->DestroyContext = NULL;
	pJob->Active = false; pJob->Finished = true;
	__xrtExecutorJobReleaseInMutation(pJob);
	xrt_executor_job* pNext = NULL;
	if ( pWorker && __xrtExecutorHasWork(pExecutor) ) {
		pNext = __xrtExecutorTake(pWorker);
	}
	if ( !pWorker ) {
		(void)xrtMutexLock(&pExecutor->SleepLock);
		++pExecutor->Cancelled;
	}
	/* 接手下一项只增加出队数，否则只减少运行数。 */
	uint64 iPrevious = xrtAtomic64FetchAdd(&pExecutor->Load,
		pNext ? (UINT64_C(1) << 32) : UINT64_MAX, XMEMORY_RELEASE);
	if ( !pWorker ) (void)xrtMutexUnlock(&pExecutor->SleepLock);
	__xrtExecutorMutationEnd(&Mutation);
	if ( !pNext && (uint32)iPrevious == 1 ) __xrtExecutorNotifyDrain(pExecutor, false);
	return pNext;
}

/* No mutation scope or native lock encloses Proc, Drop or thread-local cleanup. */
static xrt_executor_job* __xrtExecutorRun(xrt_executor_worker* pWorker, xrt_executor_job* pJob)
{
	if ( pJob->Owner != pWorker ) {
		(void)xrtAtomic64FetchAdd(&pWorker->Executor->Stolen, 1, XMEMORY_RELEASE);
	}
	pJob->Proc(pJob->Data);
	if (pJob->Destroy) pJob->Destroy(pJob->Data, pJob->DestroyContext);
	xrtClearError();
	(void)xrtTempClear();
	return __xrtExecutorComplete(pWorker->Executor, pJob, pWorker);
}



/* Worker 持续消费本地或窃取工作，只在所有队列为空时进入条件等待。 */
static int32 __xrtExecutorWorker(ptr pData)
{
	xrt_executor_worker* pWorker = (xrt_executor_worker*)pData;
	xexecutor* pExecutor = pWorker->Executor;

	#if defined(XRT_THREAD_LOCAL)
		__xrtExecutorCurrentWorker = pWorker;
	#endif
	for ( ;; ) {
		xrtownershipscope Mutation = {0};
		__xrtExecutorMutationBegin(&Mutation);
		xrt_executor_job* pJob = NULL;
		(void)xrtMutexLock(&pExecutor->SleepLock);
		/* 先登记 Sleepers 再查排队数，提交方先增加排队数再查 Sleepers。
		 * 四步使用同一全序，避免入睡和发布双方都读到零而丢失通知。 */
		(void)xrtAtomic32FetchAdd(&pExecutor->Sleepers, 1, XMEMORY_SEQ_CST);
		while ( !__xrtExecutorStopping(pExecutor) ) {
			if ( __xrtExecutorHasWork(pExecutor) ) {
				pJob = __xrtExecutorTake(pWorker);
				if ( pJob != NULL ) break;
			}
			pWorker->Parked = true;
			/* 先释放休眠锁再重新进入 mutation，避免与独占冻结形成锁反转。 */
			__xrtExecutorMutationEnd(&Mutation);
			(void)xrtCondWait(&pExecutor->Work, &pExecutor->SleepLock);
			(void)xrtMutexUnlock(&pExecutor->SleepLock);
			__xrtExecutorMutationBegin(&Mutation);
			(void)xrtMutexLock(&pExecutor->SleepLock);
			pWorker->Parked = false;
		}
		(void)xrtAtomic32FetchSub(&pExecutor->Sleepers, 1, XMEMORY_SEQ_CST);
		(void)xrtMutexUnlock(&pExecutor->SleepLock);
		if ( pJob != NULL ) __xrtExecutorStartJobs(pExecutor, 1);
		__xrtExecutorMutationEnd(&Mutation);
		if ( pJob == NULL ) break;
		do { pJob = __xrtExecutorRun(pWorker, pJob); } while ( pJob != NULL );
	}
	xrtownershipscope ExitMutation = {0};
	__xrtExecutorOwnershipBegin(pExecutor, &ExitMutation);
	const xexecutorworkerexitownershipv1* pPolicy = pExecutor->Initialized ? pExecutor->ExitPolicy : NULL;
	ptr pExitData = pExecutor->ExitData;
	__xrtExecutorOwnershipEnd(pExecutor, &ExitMutation);
	if (pPolicy) {
		xrt_executor_callback Callback = {0}; __xrtExecutorCallbackBegin(pExecutor, &Callback);
		pPolicy->Exit(pExitData);
		__xrtExecutorCallbackEnd(pExecutor, &Callback);
	}
	__xrtExecutorOwnershipBegin(pExecutor, &ExitMutation);
	pWorker->Exited = true;
	uint32 iExited = xrtAtomic32FetchAdd(&pExecutor->ExitedWorkers, 1, XMEMORY_RELEASE) + 1u;
	__xrtExecutorOwnershipEnd(pExecutor, &ExitMutation);
	if ( pPolicy && iExited == pExecutor->ThreadCount ) __xrtExecutorNotifyDrain(pExecutor, false);
	#if defined(XRT_THREAD_LOCAL)
		__xrtExecutorCurrentWorker = NULL;
	#endif
	return 0;
}



/* 停止并回收创建失败的半成品执行器。 */
static void __xrtExecutorCreateCleanup(xexecutor* pExecutor)
{
	xrtAtomic32Store(
		&pExecutor->Shutdown,
		1,
		XMEMORY_RELEASE
	);
	__xrtExecutorWake(pExecutor, true);
	for ( uint32 i = 0; i < pExecutor->StartedThreads; i++ ) {
		(void)xrtThreadWait(pExecutor->Workers[i].Thread);
		xrtThreadDestroy(pExecutor->Workers[i].Thread);
	}
	for ( uint32 i = 0; i < pExecutor->ThreadCount; i++ ) {
		__xrtSpinUnit(&pExecutor->Workers[i].Lock);
	}
	(void)xrtCondUnit(&pExecutor->Idle);
	(void)xrtCondUnit(&pExecutor->Work);
	(void)xrtMutexUnit(&pExecutor->SleepLock);
	(void)xrtMutexUnit(&pExecutor->OwnershipLock);
	xrtFree(pExecutor);
}



/* 创建预分配作业槽、Worker 本地队列和工作窃取线程。 */
static xexecutor* __xrtExecutorCreate(const xexecutorconfig* pConfig,
	ptr pExitData, const xexecutorworkerexitownershipv1* pExitPolicy)
{
	xexecutorconfig Config;
	xexecutor* pExecutor;
	size_t iWorkerBytes;
	size_t iSlotsPerWorker;
	size_t iJobCount;
	size_t iJobBytes;
	size_t iTotal;

	memset(&Config, 0, sizeof(Config));
	if ( pConfig != NULL ) {
		Config = *pConfig;
	}
	if ( Config.Threads == 0 ) {
		Config.Threads = __xrtProcessorCount();
	}
	if ( Config.QueueLimit == 0 ) {
		Config.QueueLimit = XRT_EXECUTOR_QUEUE_LIMIT_DEFAULT;
	}
	if ( (Config.Threads == 0) ||
		(Config.Threads > XRT_EXECUTOR_THREAD_LIMIT) ||
		(Config.QueueLimit > UINT32_MAX) ||
		(Config.QueueLimit > (SIZE_MAX / Config.Threads)) ||
		(Config.QueueLimit > ((UINT32_MAX - Config.Threads) / Config.Threads)) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( Config.QueueLimit > (SIZE_MAX - Config.Threads) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	iSlotsPerWorker = Config.QueueLimit + Config.Threads;
	if ( iSlotsPerWorker > (SIZE_MAX / Config.Threads) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	iJobCount = iSlotsPerWorker * Config.Threads;
	if ( iJobCount > (SIZE_MAX / sizeof(xrt_executor_job)) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	iWorkerBytes = Config.Threads * sizeof(xrt_executor_worker);
	iJobBytes = iJobCount * sizeof(xrt_executor_job);
	if ( (iWorkerBytes > (SIZE_MAX - sizeof(*pExecutor))) ||
		(iJobBytes > (SIZE_MAX - sizeof(*pExecutor) - iWorkerBytes)) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	iTotal = sizeof(*pExecutor) + iWorkerBytes + iJobBytes;
	pExecutor = (xexecutor*)xrtCalloc(1, iTotal);
	if ( pExecutor == NULL ) {
		return NULL;
	}
	pExecutor->Workers = (xrt_executor_worker*)(pExecutor + 1);
	pExecutor->Jobs = (xrt_executor_job*)(
		(uint8*)pExecutor->Workers + iWorkerBytes
	);
	pExecutor->ThreadCount = Config.Threads;
	pExecutor->QueueLimit = Config.QueueLimit;
	pExecutor->StackSize = Config.StackSize;
	pExecutor->SlotCount = iJobCount;
	pExecutor->References = 1;
	pExecutor->OwnerHeld = true;
	pExecutor->ExitData = pExitData;
	pExecutor->ExitPolicy = pExitPolicy;
	xrtAtomic32Init(&pExecutor->ExitedWorkers, 0);
	xrtAtomic32Init(&pExecutor->Cancelling, 0);
	xrtAtomic32Init(&pExecutor->Shutdown, 0);
	xrtAtomic32Init(&pExecutor->Submitters, 0);
	xrtAtomic32Init(&pExecutor->Sleepers, 0);
	xrtAtomic64Init(&pExecutor->Load, 0);
	xrtAtomic64Init(&pExecutor->NextWorker, 0);
	xrtAtomic64Init(&pExecutor->Submitted, 0);
	xrtAtomic64Init(&pExecutor->Stolen, 0);
	xrtAtomic64Init(&pExecutor->Rejected, 0);
	if ( !xrtMutexInit(&pExecutor->OwnershipLock) ) {
		xrtFree(pExecutor);
		return NULL;
	}
	if ( !xrtMutexInit(&pExecutor->SleepLock) ) {
		(void)xrtMutexUnit(&pExecutor->OwnershipLock);
		xrtFree(pExecutor);
		return NULL;
	}
	if ( !xrtCondInit(&pExecutor->Work) ) {
		(void)xrtMutexUnit(&pExecutor->SleepLock);
		(void)xrtMutexUnit(&pExecutor->OwnershipLock);
		xrtFree(pExecutor);
		return NULL;
	}
	if ( !xrtCondInit(&pExecutor->Idle) ) {
		(void)xrtCondUnit(&pExecutor->Work);
		(void)xrtMutexUnit(&pExecutor->SleepLock);
		(void)xrtMutexUnit(&pExecutor->OwnershipLock);
		xrtFree(pExecutor);
		return NULL;
	}

	/* 每个 Worker 只管理自己的固定槽，避免提交热路径争用全局空闲表。 */
	for ( uint32 i = 0; i < Config.Threads; i++ ) {
		xrt_executor_worker* pWorker = &pExecutor->Workers[i];

		pWorker->Executor = pExecutor;
		pWorker->Index = i;
		pWorker->FreeCount = iSlotsPerWorker;
		__xrtSpinInit(&pWorker->Lock);
		for ( size_t j = 0; j < iSlotsPerWorker; j++ ) {
			xrt_executor_job* pJob = &pExecutor->Jobs[
				((size_t)i * iSlotsPerWorker) + j
			];

			pJob->Owner = pWorker;
			pJob->Next = pWorker->Free;
			pWorker->Free = pJob;
		}
	}

	/* 全部同步对象和槽位发布后再启动线程。 */
	for ( uint32 i = 0; i < Config.Threads; i++ ) {
		xrt_executor_worker* pWorker = &pExecutor->Workers[i];

		pWorker->Thread = xrtThreadCreate(
			__xrtExecutorWorker,
			pWorker,
			Config.StackSize
		);
		if ( pWorker->Thread == NULL ) {
			xerror* pFailure = xrtTakeError();
			__xrtExecutorCreateCleanup(pExecutor);
			__xrtErrorRestoreOwned(pFailure);
			return NULL;
		}
		pExecutor->StartedThreads++;
	}
	xrtownershipscope Mutation = {0}; __xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	pExecutor->Initialized = true; __xrtExecutorOwnershipEnd(pExecutor, &Mutation);
	return pExecutor;
}

XRT_API xexecutor* xrtExecutorCreate(const xexecutorconfig* pConfig)
{ return __xrtExecutorCreate(pConfig, NULL, NULL); }
XRT_API xexecutor* xrtExecutorCreateOwnedExitV1(const xexecutorconfig* pConfig,
	ptr pData, const xexecutorworkerexitownershipv1* pPolicy)
{
	if (!pData || !pPolicy || pPolicy->size != sizeof(*pPolicy) || !pPolicy->Exit || !pPolicy->Drop ||
		!pPolicy->Ops || !pPolicy->Ops->Count || !pPolicy->Ops->Trace) {
		__xrtErrorSetInvalidArgument(); return NULL;
	}
	return __xrtExecutorCreate(pConfig, pData, pPolicy);
}



/* 尝试把一组工作原子放入指定 Worker 的本地队列。 */
static bool __xrtExecutorSubmitTo(
	xexecutor* pExecutor,
	xrt_executor_worker* pWorker,
	const xexecutoritem* pItems,
	const xexecutorowneditemv1* pOwned,
	size_t iCount
)
{
	xrt_executor_job* pFirst = NULL;
	xrt_executor_job* pLast = NULL;

	__xrtSpinLock(&pWorker->Lock);
	if ( (pWorker->Queued >
		(pExecutor->QueueLimit - iCount)) ||
		(pWorker->FreeCount < iCount) ) {
		__xrtSpinUnlock(&pWorker->Lock);
		return false;
	}
	for ( size_t i = 0; i < iCount; i++ ) {
		xrt_executor_job* pJob = pWorker->Free;
		if (!pJob || __xrtAtomicRefLoad(&pJob->RefCount) != 0) abort();
		pWorker->Free = pJob->Next;
		pJob->RefCount = 1;
		pJob->DataPolicy = pOwned ? pOwned[i].Policy : NULL;
		pJob->Proc = pOwned ? pOwned[i].Policy->Proc : pItems[i].Proc;
		pJob->Data = pOwned ? pOwned[i].Data : pItems[i].Data;
		pJob->Destroy = pOwned ? pOwned[i].Policy->Drop : pItems[i].Destroy;
		pJob->DestroyContext = pOwned ? NULL : pItems[i].DestroyContext;
		pJob->Previous = pLast;
		if ( pLast == NULL ) {
			pFirst = pJob;
		} else {
			pLast->Next = pJob;
		}
		pLast = pJob;
	}
	pLast->Next = NULL;
	if ( pWorker->Tail == NULL ) {
		pWorker->Head = pFirst;
	} else {
		pFirst->Previous = pWorker->Tail;
		pWorker->Tail->Next = pFirst;
	}
	pWorker->Tail = pLast;
	pWorker->FreeCount -= iCount;
	pWorker->Queued += iCount;
	(void)xrtAtomic64FetchAdd(&pExecutor->Submitted, iCount, XMEMORY_SEQ_CST);
	__xrtSpinUnlock(&pWorker->Lock);
	return true;
}



/* 验证批量描述符并选择本地或轮转起始 Worker。 */
static xerrkind __xrtExecutorSubmitItemsBody(
	xexecutor* pExecutor,
	const xexecutoritem* pItems,
	const xexecutorowneditemv1* pOwned,
	size_t iCount,
	bool bOpen
)
{
	uint32 iIndex = 0;

	for ( size_t i = 0; i < iCount; i++ ) {
		const xexecutordataownershipv1* pPolicy = pOwned ? pOwned[i].Policy : NULL;
		if ( pOwned ? (!pOwned[i].Data || !pPolicy || pPolicy->size != sizeof(*pPolicy) ||
			!pPolicy->Proc || !pPolicy->Drop || !pPolicy->Ops || !pPolicy->Ops->Count || !pPolicy->Ops->Trace) :
			pItems[i].Proc == NULL ) {
			return XERR_ARGUMENT;
		}
	}
	if ( iCount > pExecutor->QueueLimit ) return XERR_AGAIN;
	if ( !bOpen ) return XERR_CLOSED;

	/* 单线程执行器只有一个队列，无须查询当前线程或递增轮转计数。 */
	if ( pExecutor->ThreadCount > 1 ) {
		xrt_executor_worker* pCurrent = __xrtExecutorCurrent(pExecutor);
		iIndex = pCurrent ? pCurrent->Index : (uint32)(xrtAtomic64FetchAdd(
			&pExecutor->NextWorker, 1, XMEMORY_RELAXED) % pExecutor->ThreadCount);
	}
	for ( uint32 i = 0; i < pExecutor->ThreadCount; i++ ) {
		xrt_executor_worker* pWorker = &pExecutor->Workers[iIndex];
		if ( __xrtExecutorSubmitTo(pExecutor, pWorker, pItems, pOwned, iCount) ) {
			/* 只在发布工作时检查休眠数，关闭和销毁仍无条件广播。 */
			if ( xrtAtomic32Load(&pExecutor->Sleepers, XMEMORY_SEQ_CST) ) {
				__xrtExecutorWake(pExecutor, iCount > 1);
			}
			return XERR_NONE;
		}
		if ( ++iIndex == pExecutor->ThreadCount ) iIndex = 0;
	}
	return XERR_AGAIN;
}



static bool __xrtExecutorSubmitItems(xexecutor* pExecutor, const xexecutoritem* pItems,
	const xexecutorowneditemv1* pOwned, size_t iCount)
{
	size_t iItemSize = pOwned ? sizeof(*pOwned) : sizeof(*pItems);
	if ( !pExecutor || ((pItems == NULL) == (pOwned == NULL)) ||
		(iCount == 0) || (iCount > UINT32_MAX) ||
		(iCount > (SIZE_MAX / iItemSize)) ||
		!__xrtRangeValid(pOwned ? (const void*)pOwned : (const void*)pItems, iCount * iItemSize) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}

	/* 受理和关闭在同一原子量上排序。计数覆盖最后一次访问（包括唤醒），
	 * 归零前关闭无法完成。整个提交都在 mutation 中，冻结不会漏掉在途提交。 */
	xrtownershipscope Mutation = {0};
	__xrtExecutorMutationBegin(&Mutation);
	uint32 iState = xrtAtomic32Load(&pExecutor->Submitters, XMEMORY_ACQUIRE);
	while ( iState < XRT_EXECUTOR_SUBMIT_COUNT ) {
		if ( xrtAtomic32CompareExchange(&pExecutor->Submitters, &iState, iState + 1u,
			XMEMORY_ACQ_REL, XMEMORY_ACQUIRE) ) break;
	}
	if ( iState == XRT_EXECUTOR_SUBMIT_COUNT ) {
		__xrtExecutorMutationEnd(&Mutation);
		__xrtErrorSetSizeOverflow();
		return false;
	}

	/* 已关闭时先检查生命周期。开放时只在失败路径转为普通 API 引用，
	 * 使错误处理器能重入 Close，又不能在通知期间销毁执行器。 */
	bool bOpen = !(iState & XRT_EXECUTOR_CLOSED);
	bool bHeld = !bOpen && __xrtExecutorTryEnterInMutation(pExecutor, false);
	xerrkind Error = (bOpen || bHeld) ?
		__xrtExecutorSubmitItemsBody(pExecutor, pItems, pOwned, iCount, bOpen) : XERR_STATE;
	if ( bOpen ) {
		if ( Error != XERR_NONE ) bHeld = __xrtExecutorTryEnterInMutation(pExecutor, false);
		(void)xrtAtomic32FetchSub(&pExecutor->Submitters, 1, XMEMORY_RELEASE);
	}
	__xrtExecutorMutationEnd(&Mutation);
	if ( Error == XERR_NONE ) return true;
	if ( !bHeld ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if ( Error != XERR_ARGUMENT ) {
		(void)xrtAtomic64FetchAdd(&pExecutor->Rejected, (uint64)iCount, XMEMORY_RELAXED);
	}
	xrtSetErrorKind(Error);
	__xrtExecutorLeave(pExecutor);
	return false;
}



/* 提交一个 detached 工作。 */
XRT_API bool xrtExecutorSubmit(
	xexecutor* pExecutor,
	xexecutorproc pProc,
	ptr pData,
	xexecutorfreeproc pDestroy,
	ptr pDestroyContext
)
{
	const xexecutoritem Item = {
		pProc,
		pData,
		pDestroy,
		pDestroyContext
	};

	return __xrtExecutorSubmitItems(pExecutor, &Item, NULL, 1);
}



/* 原子提交一组 detached 工作。 */
XRT_API bool xrtExecutorSubmitBatch(
	xexecutor* pExecutor,
	const xexecutoritem* pItems,
	size_t iCount
)
{
	return __xrtExecutorSubmitItems(pExecutor, pItems, NULL, iCount);
}

XRT_API bool xrtExecutorSubmitOwnedV1(xexecutor* pExecutor, ptr pData,
	const xexecutordataownershipv1* pPolicy)
{
	const xexecutorowneditemv1 Item = {pData, pPolicy};
	return __xrtExecutorSubmitItems(pExecutor, NULL, &Item, 1);
}
XRT_API bool xrtExecutorSubmitOwnedBatchV1(xexecutor* pExecutor,
	const xexecutorowneditemv1* pItems, size_t iCount)
{ return __xrtExecutorSubmitItems(pExecutor, NULL, pItems, iCount); }



/* 停止受理新工作，并让已经受理的工作自然排空。 */
static void __xrtExecutorCloseBody(xexecutor* pExecutor)
{
	(void)xrtAtomic32FetchOr(&pExecutor->Submitters, XRT_EXECUTOR_CLOSED, XMEMORY_ACQ_REL);
	while ( xrtAtomic32Load(&pExecutor->Submitters, XMEMORY_ACQUIRE) != XRT_EXECUTOR_CLOSED ) {
		xrtThreadYield();
	}
	__xrtExecutorNotifyDrain(pExecutor, true);
}

XRT_API bool xrtExecutorClose(xexecutor* pExecutor)
{
	if (!__xrtExecutorEnter(pExecutor, false)) return false;
	__xrtExecutorCloseBody(pExecutor);
	__xrtExecutorLeave(pExecutor); return true;
}

static bool __xrtExecutorInCallback(xexecutor* pExecutor)
{
	if (__xrtExecutorCurrent(pExecutor)) return true;
	uint64 iThread = xrtThreadCurrentId(); bool bFound = false; xrtownershipscope Mutation = {0};
	__xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	for (const xrt_executor_callback* pCallback = pExecutor->Callbacks; pCallback; pCallback = pCallback->Next)
		if (pCallback->Thread == iThread) { bFound = true; break; }
	__xrtExecutorOwnershipEnd(pExecutor, &Mutation); return bFound;
}
XRT_API bool xrtExecutorIsCurrent(const xexecutor* pExecutor)
{
	return pExecutor != NULL && __xrtExecutorInCallback((xexecutor*)pExecutor);
}
static void __xrtExecutorCallbackBegin(xexecutor* pExecutor, xrt_executor_callback* pCallback)
{
	xrtownershipscope Mutation = {0}; pCallback->Thread = xrtThreadCurrentId();
	__xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	pCallback->Next = pExecutor->Callbacks; pExecutor->Callbacks = pCallback;
	__xrtExecutorOwnershipEnd(pExecutor, &Mutation);
}
static void __xrtExecutorCallbackEnd(xexecutor* pExecutor, xrt_executor_callback* pCallback)
{
	xrtownershipscope Mutation = {0}; __xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	xrt_executor_callback** ppCallback = &pExecutor->Callbacks;
	while (*ppCallback && *ppCallback != pCallback) ppCallback = &(*ppCallback)->Next;
	if (!*ppCallback) abort();
	*ppCallback = pCallback->Next; __xrtExecutorOwnershipEnd(pExecutor, &Mutation);
}



/* 在锁内摘除所有尚未开始的工作，锁外执行数据析构。 */
static bool __xrtExecutorCancelBody(xexecutor* pExecutor)
{
	xrt_executor_job* pHead = NULL;
	xrt_executor_job* pTail = NULL;
	uint32 iCancelled = 0;

	if ( pExecutor == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	__xrtExecutorCloseBody(pExecutor);
	xrtownershipscope Mutation = {0}; __xrtExecutorMutationBegin(&Mutation);
	xrtAtomic32Store(&pExecutor->Cancelling, 1, XMEMORY_RELEASE);
	for ( uint32 i = 0; i < pExecutor->ThreadCount; i++ ) {
		xrt_executor_worker* pWorker = &pExecutor->Workers[i];

		__xrtSpinLock(&pWorker->Lock);
		if ( pWorker->Head != NULL ) {
			if ( pTail == NULL ) {
				pHead = pWorker->Head;
			} else {
				pTail->Next = pWorker->Head;
				pWorker->Head->Previous = pTail;
			}
			pTail = pWorker->Tail;
			for ( xrt_executor_job* pJob = pWorker->Head;
				pJob != NULL; pJob = pJob->Next ) {
				if (pJob->Active || pJob->Finished) abort();
				pJob->Active = true;
				iCancelled++;
			}
			pWorker->Head = NULL;
			pWorker->Tail = NULL;
			pWorker->Queued = 0;
		}
		__xrtSpinUnlock(&pWorker->Lock);
	}
	if ( iCancelled != 0 ) {
		__xrtExecutorStartJobs(pExecutor, iCancelled);
	}
	__xrtExecutorMutationEnd(&Mutation);
	xrt_executor_callback Callback = {0}; __xrtExecutorCallbackBegin(pExecutor, &Callback);
	while ( pHead != NULL ) {
		xrt_executor_job* pJob = pHead;

		pHead = pJob->Next;
		if ( pJob->Destroy != NULL ) {
			pJob->Destroy(pJob->Data, pJob->DestroyContext);
		}
		(void)__xrtExecutorComplete(pExecutor, pJob, NULL);
	}
	__xrtExecutorCallbackEnd(pExecutor, &Callback);
	__xrtExecutorNotifyDrain(pExecutor, true);
	return true;
}

XRT_API bool xrtExecutorCancel(xexecutor* pExecutor)
{
	if (!__xrtExecutorEnter(pExecutor, false)) return false;
	bool bCancelled = __xrtExecutorCancelBody(pExecutor);
	__xrtExecutorLeave(pExecutor); return bCancelled;
}



/* 等待已经关闭的执行器排空到指定截止时间。 */
static xwaitresult __xrtExecutorWaitUntilBody(
	xexecutor* pExecutor,
	double iDeadline
)
{
    if ( !__xrtWaitValid(iDeadline) ) { return XWAIT_ERROR; }

	xwaitresult Result = XWAIT_OK;

	if ( pExecutor == NULL ) {
		__xrtErrorSetInvalidArgument();
		return XWAIT_ERROR;
	}
	if ( __xrtExecutorInCallback(pExecutor) ) {
		__xrtErrorSetInvalidState();
		return XWAIT_ERROR;
	}
	if ( !(xrtAtomic32Load(&pExecutor->Submitters, XMEMORY_ACQUIRE) & XRT_EXECUTOR_CLOSED) ) {
		__xrtErrorSetInvalidState();
		return XWAIT_ERROR;
	}
	(void)xrtMutexLock(&pExecutor->SleepLock);
	while ( !__xrtExecutorWaitReady(pExecutor) ) {
		if ( __xrtWaitExpired(iDeadline) ) {
			Result = XWAIT_TIMEOUT;
			break;
		}
		Result = __xrtCondWaitUntil(
			&pExecutor->Idle,
			&pExecutor->SleepLock,
			iDeadline
		);
		if ( Result == XWAIT_ERROR ) {
			break;
		}
		if ( Result == XWAIT_TIMEOUT ) {
			if ( __xrtExecutorWaitReady(pExecutor) ) {
				Result = XWAIT_OK;
			}
			break;
		}
	}
	(void)xrtMutexUnlock(&pExecutor->SleepLock);
	return Result;
}

XRT_API xwaitresult __xrtExecutorWaitUntil(xexecutor* pExecutor, double iDeadline)
{
	if (!__xrtWaitValid(iDeadline)) return XWAIT_ERROR;
	if (!__xrtExecutorEnter(pExecutor, false)) return XWAIT_ERROR;
	xwaitresult Result = __xrtExecutorWaitUntilBody(pExecutor, iDeadline);
	__xrtExecutorLeave(pExecutor); return Result;
}



/* 永久等待已经关闭的执行器排空。 */
XRT_API xwaitresult xrtExecutorWait(xexecutor* pExecutor)
{
	return __xrtExecutorWaitUntil(pExecutor, INFINITY);
}



/* 在相对超时内等待已经关闭的执行器排空。 */
XRT_API xwaitresult xrtExecutorWaitFor(
	xexecutor* pExecutor,
	int64 iTimeout
)
{
	return __xrtExecutorWaitUntil(
		pExecutor,
		__xrtWaitAfter(iTimeout)
	);
}



/* 复制当前负载和累计统计快照。 */
static bool __xrtExecutorGetBody(
	xexecutor* pExecutor,
	xexecutorstats* pStats
)
{
	if ( (pExecutor == NULL) ||
		!__xrtRangeValid(pStats, sizeof(*pStats)) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	pStats->Threads = pExecutor->ThreadCount;
	pStats->QueueLimit = pExecutor->QueueLimit;
	/* 先读窃取数，使本次快照的出队数涵盖已观察到的窃取。 */
	pStats->Stolen = xrtAtomic64Load(&pExecutor->Stolen, XMEMORY_ACQUIRE);
	uint64 iLoad;
	/* 两次读取之间没有发布时，出队和运行数来自同一时刻。持续发布时按序锁住队列兜底。 */
	for ( unsigned retry = 0; ; ++retry ) {
		pStats->Submitted = xrtAtomic64Load(&pExecutor->Submitted, XMEMORY_ACQUIRE);
		iLoad = xrtAtomic64Load(&pExecutor->Load, XMEMORY_ACQUIRE);
		if ( pStats->Submitted == xrtAtomic64Load(&pExecutor->Submitted, XMEMORY_ACQUIRE) ) break;
		if ( retry < 8 ) continue;
		for ( uint32 i = 0; i < pExecutor->ThreadCount; ++i ) __xrtSpinLock(&pExecutor->Workers[i].Lock);
		pStats->Submitted = xrtAtomic64Load(&pExecutor->Submitted, XMEMORY_ACQUIRE);
		iLoad = xrtAtomic64Load(&pExecutor->Load, XMEMORY_ACQUIRE);
		for ( uint32 i = pExecutor->ThreadCount; i; --i ) __xrtSpinUnlock(&pExecutor->Workers[i - 1].Lock);
		break;
	}
	pStats->Cancelling = xrtAtomic32Load(&pExecutor->Cancelling, XMEMORY_ACQUIRE) != 0;
	pStats->Cancelled = 0;
	if ( pStats->Cancelling ) {
		/* 取消前所有提交已经收口，剩余工作和取消数须在同一次清理的同一侧取样。 */
		(void)xrtMutexLock(&pExecutor->SleepLock);
		pStats->Submitted = xrtAtomic64Load(&pExecutor->Submitted, XMEMORY_ACQUIRE);
		iLoad = xrtAtomic64Load(&pExecutor->Load, XMEMORY_ACQUIRE);
		pStats->Cancelled = pExecutor->Cancelled;
		(void)xrtMutexUnlock(&pExecutor->SleepLock);
	}
	pStats->Queued = __xrtExecutorQueued(pStats->Submitted, iLoad);
	pStats->Running = (uint32)iLoad;
	pStats->Completed = pStats->Submitted - pStats->Queued - pStats->Running;
	pStats->Executed = pStats->Completed - pStats->Cancelled;
	pStats->Rejected = xrtAtomic64Load(&pExecutor->Rejected, XMEMORY_RELAXED);
	pStats->Closed = (xrtAtomic32Load(&pExecutor->Submitters, XMEMORY_ACQUIRE) & XRT_EXECUTOR_CLOSED) != 0;
	return true;
}

XRT_API bool xrtExecutorGet(const xexecutor* pExecutor, xexecutorstats* pStats)
{
	if (!__xrtExecutorEnter((xexecutor*)pExecutor, false)) return false;
	bool bGot = __xrtExecutorGetBody((xexecutor*)pExecutor, pStats);
	__xrtExecutorLeave((xexecutor*)pExecutor); return bGot;
}



/* 关闭、排空、停止 Worker 并释放执行器。 */
XRT_API bool xrtExecutorDestroy(xexecutor* pExecutor)
{
	if ( pExecutor == NULL ) {
		return true;
	}
	if (!__xrtExecutorEnter(pExecutor, true)) return false;
	xrtownershipscope Mutation = {0}; __xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	bool bReady = pExecutor->Entries == 1 &&
		!(xrtAtomic32Load(&pExecutor->Submitters, XMEMORY_ACQUIRE) & XRT_EXECUTOR_SUBMIT_COUNT) &&
		!pExecutor->Destroying && !pExecutor->Joining && !pExecutor->Retiring &&
		(!pExecutor->OwnershipClaim || pExecutor->OwnershipCleared) && !__xrtExecutorCurrent(pExecutor);
	bool bRetired = pExecutor->Retired;
	if (bReady) pExecutor->Destroying = true;
	__xrtExecutorOwnershipEnd(pExecutor, &Mutation);
	if (!bReady) { __xrtExecutorLeave(pExecutor); __xrtErrorSetInvalidState(); return false; }
	if (!bRetired) {
		__xrtExecutorCloseBody(pExecutor);
		bReady = __xrtExecutorWaitUntilBody(pExecutor, INFINITY) == XWAIT_OK;
		__xrtExecutorOwnershipBegin(pExecutor, &Mutation);
		bReady = bReady && pExecutor->Entries == 1;
		if (bReady) pExecutor->Joining = true;
		__xrtExecutorOwnershipEnd(pExecutor, &Mutation);
		if (bReady) {
			xrtAtomic32Store(&pExecutor->Shutdown, 1, XMEMORY_RELEASE);
			__xrtExecutorWake(pExecutor, true);
			for (uint32 i = 0; i < pExecutor->StartedThreads; ++i)
				if (xrtThreadWait(pExecutor->Workers[i].Thread) != XWAIT_OK) bReady = false;
			__xrtExecutorOwnershipBegin(pExecutor, &Mutation);
			pExecutor->Joining = false; pExecutor->Joined = bReady;
			__xrtExecutorOwnershipEnd(pExecutor, &Mutation);
			if (bReady) bReady = __xrtExecutorRetire(pExecutor, 1);
		}
	}
	__xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	bool bOwner = bReady && pExecutor->OwnerHeld;
	if (bOwner) pExecutor->OwnerHeld = false;
	pExecutor->Destroying = false;
	__xrtExecutorOwnershipEnd(pExecutor, &Mutation);
	if (bOwner) __xrtExecutorRelease(pExecutor);
	__xrtExecutorLeave(pExecutor); return bReady;
}

#endif
