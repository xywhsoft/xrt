#include <xrt/detail/wait.h>
#include "../internal/xrt_net_engine.h"



#if defined(XRT_FEATURE_NET_ENGINE)

#define XRT_NET_ENGINE_COMMAND_TASK 1u
#define XRT_NET_ENGINE_COMMAND_RUNTIME_TASK 4u
#define XRT_NET_ENGINE_COMMAND_TIMER_ADD 2u
#define XRT_NET_ENGINE_COMMAND_TIMER_CANCEL 3u

#define XRT_NET_ENGINE_WORKERS_MAX 256u
#define XRT_NET_ENGINE_AUTO_WORKERS_MAX 64u
#define XRT_NET_ENGINE_COMMAND_DEFAULT 4096u
#define XRT_NET_ENGINE_NODE_CACHE_DEFAULT (64u * 1024u)
#define XRT_NET_ENGINE_TIMER_DEFAULT 65536u
#define XRT_NET_ENGINE_EVENT_BATCH_DEFAULT 128u
#define XRT_NET_ENGINE_EVENT_BATCH_MAX 4096u
#define XRT_NET_ENGINE_COMMAND_BUDGET 256u
#define XRT_NET_ENGINE_SHUTDOWN_ROUNDS 1024u
#define XRT_NET_ENGINE_TIMER_INITIAL 16u
#define XRT_NET_ENGINE_IDLE_WAIT 1000
#define XRT_NET_ENGINE_SUBMIT_CLOSED UINT32_C(0x80000000)
#define XRT_NET_ENGINE_SUBMIT_COUNT UINT32_C(0x7fffffff)
#define XRT_NET_ENGINE_WAKE_RETRIES 3u

#define XRT_NET_ENGINE_SHUTDOWN_ACTIVE 0u
#define XRT_NET_ENGINE_SHUTDOWN_DRAINING 1u
#define XRT_NET_ENGINE_SHUTDOWN_SEALED 2u

static const size_t __xrtNetEngineNodeSizes[
	XRT_NET_ENGINE_NODE_CLASS_COUNT
] = { 64u, 128u, 256u, 512u, 1024u };



static void __xrtNetEngineWake(xnetworker* pWorker);

/* Enter the mutation domain BEFORE the lifecycle lock. Never carry either
 * across worker waits, callback dispatch or certified context Drop. */
static bool __xrtNetEngineLock(xnetengine* pEngine, xrtownershipscope* pScope)
{
	if (!xrtOwnershipMutationBegin(pScope)) return false;
	if (xrtMutexLock(&pEngine->Lifecycle)) return true;
	if (!xrtOwnershipScopeEnd(pScope)) abort();
	return false;
}
static void __xrtNetEngineUnlock(xnetengine* pEngine, xrtownershipscope* pScope)
{
	if (!xrtMutexUnlock(&pEngine->Lifecycle) || !xrtOwnershipScopeEnd(pScope)) abort();
}
static void __xrtNetEngineRelease(xnetengine* pEngine)
{
	xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	if (xrtRefRelease(&pEngine->RefCount) == 0) {
		if (pEngine->CreatorOwned || !pEngine->ResourcesRetired || pEngine->ExitData || pEngine->ExitPolicy ||
			pEngine->RuntimeOwners || pEngine->RuntimeOwnerCount ||
			xrtAtomic32Load(&pEngine->LiveObjects, XMEMORY_ACQUIRE)) abort();
		if (!xrtMutexUnit(&pEngine->Lifecycle)) abort();
		xrtFree(pEngine->Workers);
		xrtFree(pEngine);
	}
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
}
/* Physical storage ownership, separate from operational LiveObjects. Used
 * by outstanding pool leases and closed transport call tails; releasing the
 * creator may retire resources while these real shell references remain. */
bool __xrtNetEngineStorageRetain(xnetengine* pEngine)
{
	xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) return false;
	bool bHeld = xrtRefRetain(&pEngine->RefCount) >= 0;
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	return bHeld;
}
void __xrtNetEngineStorageRelease(xnetengine* pEngine) { __xrtNetEngineRelease(pEngine); }
bool __xrtNetEnginePoolRetain(xnetengine* pEngine) { return __xrtNetEngineStorageRetain(pEngine); }
void __xrtNetEnginePoolRelease(xnetengine* pEngine) { __xrtNetEngineStorageRelease(pEngine); }
static void __xrtNetEnginePark(xnetworker* pWorker, bool bParked)
{
	xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	pWorker->OwnershipParked = bParked;
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
}



/* 设置 Engine 子系统的结构化错误。 */
static void __xrtNetEngineError(xerrkind Kind, xneterror Code,
	cstr sOperation, cstr sMessage)
{
	__xrtNetSetError(Kind, Code, sOperation, sMessage, 0);
}



/* 保存清理过程的第一条错误，后续失败仍执行但不覆盖根因。 */
static void __xrtNetEngineErrorKeep(xerror** ppError)
{
	xerror* pError = xrtTakeError();

	if ( *ppError == NULL ) {
		*ppError = pError;
	} else if ( pError != NULL ) {
		xrtErrorFree(pError);
	}
}



/* 恢复保存的清理错误；无具体错误时建立统一内部错误。 */
static void __xrtNetEngineErrorRestore(
	xerror* pError,
	xneterror Code,
	cstr sOperation,
	cstr sMessage
)
{
	if ( pError != NULL ) {
		xrtSetError(pError);
		xrtErrorFree(pError);
	} else {
		__xrtNetEngineError(
			XERR_INTERNAL,
			Code,
			sOperation,
			sMessage
		);
	}
}



/* Engine 普通累计量只在 FULL 构建中产生原子写。 */
#define __xrtNetEngineStatAdd(pValue, iAmount) \
	__xrtNetStatFullAdd((pValue), (iAmount))



/* Engine 失败和拒绝计数从 BASIC 开始保留。 */
#define __xrtNetEngineStatError(pValue, iAmount) \
	__xrtNetStatBasicAdd((pValue), (iAmount))



/* 读取一个 Worker 统计计数。 */
static uint64 __xrtNetEngineStatLoad(const xatomic64* pValue)
{
	return xrtAtomic64Load(pValue, XMEMORY_RELAXED);
}



/* 在 Worker 发布前初始化全部并发统计量。 */
static void __xrtNetEngineStatsInit(__xrt_net_engine_atomic_stats* pStats)
{
	xrtAtomic64Init(&pStats->PostsAccepted, 0);
	xrtAtomic64Init(&pStats->PostsRejected, 0);
	xrtAtomic64Init(&pStats->PostsExecuted, 0);
	xrtAtomic64Init(&pStats->TimersAccepted, 0);
	xrtAtomic64Init(&pStats->TimersRejected, 0);
	xrtAtomic64Init(&pStats->TimersFired, 0);
	xrtAtomic64Init(&pStats->TimersCancelled, 0);
	xrtAtomic64Init(&pStats->TimersClosed, 0);
	xrtAtomic64Init(&pStats->TimerErrors, 0);
	xrtAtomic64Init(&pStats->Events, 0);
	xrtAtomic64Init(&pStats->WaitErrors, 0);
	xrtAtomic64Init(&pStats->WakeErrors, 0);
	xrtAtomic64Init(&pStats->ShutdownStalls, 0);
	xrtAtomic32Init(&pStats->LastWaitError, XNET_ERROR_NONE);
	xrtAtomic32Init(&pStats->LastWaitSystemCode, 0);
	xrtAtomic64Init(&pStats->NodeCacheHits, 0);
	xrtAtomic64Init(&pStats->NodeCacheMisses, 0);
}



/* 选择能够容纳内部节点的最小缓存尺寸类。 */
static uint32 __xrtNetWorkerNodeClass(size_t iSize)
{
	for ( uint32 i = 0; i < XRT_NET_ENGINE_NODE_CLASS_COUNT; i++ ) {
		if ( iSize <= __xrtNetEngineNodeSizes[i] ) {
			return i;
		}
	}
	return XRT_NET_ENGINE_NODE_CLASS_COUNT;
}



/* 从 Worker 的线程安全分级缓存分配并清零一个内部小节点。 */
ptr __xrtNetWorkerNodeAlloc(xnetworker* pWorker, size_t iSize)
{
	__xrt_net_engine_node* pNode = NULL;
	uint32 iClass;
	size_t iAllocation;

	if ( (pWorker == NULL) || (iSize == 0) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	iClass = __xrtNetWorkerNodeClass(iSize);
	iAllocation = iClass < XRT_NET_ENGINE_NODE_CLASS_COUNT ?
		__xrtNetEngineNodeSizes[iClass] : iSize;
	if ( (iClass < XRT_NET_ENGINE_NODE_CLASS_COUNT) &&
		 (pWorker->NodeCacheLimit != 0) && pWorker->CacheLockReady &&
		 xrtMutexLock(&pWorker->CacheLock) ) {
		pNode = pWorker->NodeCache[iClass];
		if ( pNode != NULL ) {
			pWorker->NodeCache[iClass] = pNode->Next;
			(void)xrtAtomic64FetchSub(
				&pWorker->NodeCachedBytes,
				iAllocation,
				XMEMORY_RELAXED
			);
		}
		(void)xrtMutexUnlock(&pWorker->CacheLock);
	}
	if ( pNode == NULL ) {
		__xrtNetEngineStatAdd(&pWorker->Stats.NodeCacheMisses, 1);
		pNode = (__xrt_net_engine_node*)xrtMalloc(iAllocation);
	} else {
		__xrtNetEngineStatAdd(&pWorker->Stats.NodeCacheHits, 1);
	}
	if ( pNode != NULL ) {
		memset(pNode, 0, iAllocation);
	}
	return pNode;
}



/* 清零并回收一个内部小节点，大节点和超预算节点直接释放。 */
void __xrtNetWorkerNodeRecycle(
	xnetworker* pWorker,
	ptr pMemory,
	size_t iSize
)
{
	__xrt_net_engine_node* pNode = (__xrt_net_engine_node*)pMemory;
	uint32 iClass;
	size_t iAllocation;
	bool bCached = false;

	if ( pMemory == NULL ) {
		return;
	}
	if ( (pWorker == NULL) || (iSize == 0) ) {
		xrtFree(pMemory);
		return;
	}
	iClass = __xrtNetWorkerNodeClass(iSize);
	iAllocation = iClass < XRT_NET_ENGINE_NODE_CLASS_COUNT ?
		__xrtNetEngineNodeSizes[iClass] : iSize;
	memset(pMemory, 0, iAllocation);
	if ( (iClass < XRT_NET_ENGINE_NODE_CLASS_COUNT) &&
		 pWorker->CacheLockReady && (iAllocation <= pWorker->NodeCacheLimit) &&
		 xrtMutexLock(&pWorker->CacheLock) ) {
		size_t iCachedBytes = (size_t)xrtAtomic64Load(
			&pWorker->NodeCachedBytes,
			XMEMORY_RELAXED
		);

		if ( iCachedBytes <=
			 (pWorker->NodeCacheLimit - iAllocation) ) {
			pNode->Next = pWorker->NodeCache[iClass];
			pWorker->NodeCache[iClass] = pNode;
			(void)xrtAtomic64FetchAdd(
				&pWorker->NodeCachedBytes,
				iAllocation,
				XMEMORY_RELAXED
			);
			bCached = true;
		}
		(void)xrtMutexUnlock(&pWorker->CacheLock);
	}
	if ( !bCached ) {
		xrtFree(pMemory);
	}
}



/* 向上层协议公开 Worker 小对象缓存，而不暴露缓存尺寸类和节点结构。 */
XRT_API ptr xrtNetWorkerAlloc(xnetworker* pWorker, size_t iSize)
{
	return __xrtNetWorkerNodeAlloc(pWorker, iSize);
}



/* 归还由同一 Worker 分配的内存，并沿用缓存预算和跨线程安全语义。 */
XRT_API void xrtNetWorkerFree(
	xnetworker* pWorker,
	ptr pMemory,
	size_t iSize
)
{
	__xrtNetWorkerNodeRecycle(pWorker, pMemory, iSize);
}



/* 在 Worker 仍由租约保护时归还节点，再允许 Engine 停止。 */
void __xrtNetWorkerNodeRecycleHeld(
	xnetworker* pWorker,
	ptr pMemory,
	size_t iSize
)
{
	xnetengine* pEngine = pWorker != NULL ? pWorker->Engine : NULL;

	__xrtNetWorkerNodeRecycle(pWorker, pMemory, iSize);
	__xrtNetEngineObjectRelease(pEngine);
}



/* 释放 Worker 的全部小节点缓存。 */
static void __xrtNetWorkerNodeCacheClear(xnetworker* pWorker)
{
	for ( uint32 i = 0; i < XRT_NET_ENGINE_NODE_CLASS_COUNT; i++ ) {
		__xrt_net_engine_node* pNode = pWorker->NodeCache[i];

		pWorker->NodeCache[i] = NULL;
		while ( pNode != NULL ) {
			__xrt_net_engine_node* pNext = pNode->Next;

			xrtFree(pNode);
			pNode = pNext;
		}
	}
	xrtAtomic64Store(&pWorker->NodeCachedBytes, 0, XMEMORY_RELAXED);
}



/* 从统一小节点缓存取得一个命令节点。 */
static __xrt_net_engine_command* __xrtNetEngineCommandAlloc(
	xnetworker* pWorker
)
{
	return (__xrt_net_engine_command*)__xrtNetWorkerNodeAlloc(
		pWorker,
		sizeof(__xrt_net_engine_command)
	);
}



/* 把命令节点放回统一小节点缓存。 */
static void __xrtNetEngineCommandRecycle(
	xnetworker* pWorker,
	__xrt_net_engine_command* pCommand
)
{
	__xrtNetWorkerNodeRecycle(pWorker, pCommand, sizeof(*pCommand));
}



/* 从统一小节点缓存取得一个 Timer 节点。 */
static __xrt_net_engine_timer* __xrtNetEngineTimerAlloc(
	xnetworker* pWorker
)
{
	return (__xrt_net_engine_timer*)__xrtNetWorkerNodeAlloc(
		pWorker,
		sizeof(__xrt_net_engine_timer)
	);
}



/* 把 Timer 节点放回统一小节点缓存。 */
static void __xrtNetEngineTimerRecycle(
	xnetworker* pWorker,
	__xrt_net_engine_timer* pTimer
)
{
	__xrtNetWorkerNodeRecycle(pWorker, pTimer, sizeof(*pTimer));
}



/* 为 Timer ID 生成稳定且分布均匀的桶索引。 */
static size_t __xrtNetEngineTimerHash(uint64 Id, size_t iBucketCount)
{
	Id ^= Id >> 30;
	Id *= UINT64_C(0xbf58476d1ce4e5b9);
	Id ^= Id >> 27;
	Id *= UINT64_C(0x94d049bb133111eb);
	Id ^= Id >> 31;
	return (size_t)Id & (iBucketCount - 1u);
}



/* 比较两个 Timer 的截止时间和稳定 ID。 */
static bool __xrtNetEngineTimerBefore(
	const __xrt_net_engine_timer* pLeft,
	const __xrt_net_engine_timer* pRight
)
{
	return (pLeft->Deadline < pRight->Deadline) ||
		((pLeft->Deadline == pRight->Deadline) && (pLeft->Id < pRight->Id));
}



/* 交换最小堆中的两个 Timer 并同步索引。 */
static void __xrtNetEngineTimerSwap(
	__xrt_net_engine_timers* pTimers,
	size_t iLeft,
	size_t iRight
)
{
	__xrt_net_engine_timer* pTimer = pTimers->Heap[iLeft];

	pTimers->Heap[iLeft] = pTimers->Heap[iRight];
	pTimers->Heap[iRight] = pTimer;
	pTimers->Heap[iLeft]->HeapIndex = (uint32)iLeft;
	pTimers->Heap[iRight]->HeapIndex = (uint32)iRight;
}



/* 从指定索引向上恢复 Timer 最小堆。 */
static void __xrtNetEngineTimerUp(
	__xrt_net_engine_timers* pTimers,
	size_t iIndex
)
{
	while ( iIndex != 0 ) {
		size_t iParent = (iIndex - 1u) / 2u;

		if ( !__xrtNetEngineTimerBefore(
			pTimers->Heap[iIndex],
			pTimers->Heap[iParent]
		) ) {
			break;
		}
		__xrtNetEngineTimerSwap(pTimers, iIndex, iParent);
		iIndex = iParent;
	}
}



/* 从指定索引向下恢复 Timer 最小堆。 */
static void __xrtNetEngineTimerDown(
	__xrt_net_engine_timers* pTimers,
	size_t iIndex
)
{
	for ( ;; ) {
		size_t iLeft = (iIndex * 2u) + 1u;
		size_t iRight = iLeft + 1u;
		size_t iSmallest = iIndex;

		if ( (iLeft < pTimers->Count) &&
			 __xrtNetEngineTimerBefore(
				pTimers->Heap[iLeft],
				pTimers->Heap[iSmallest]
			) ) {
			iSmallest = iLeft;
		}
		if ( (iRight < pTimers->Count) &&
			 __xrtNetEngineTimerBefore(
				pTimers->Heap[iRight],
				pTimers->Heap[iSmallest]
			) ) {
			iSmallest = iRight;
		}
		if ( iSmallest == iIndex ) {
			break;
		}
		__xrtNetEngineTimerSwap(pTimers, iIndex, iSmallest);
		iIndex = iSmallest;
	}
}



/* 按需扩展 Timer 最小堆，且永不超过配置硬上限。 */
static bool __xrtNetEngineTimerEnsure(xnetworker* pWorker, size_t iNeed)
{
	__xrt_net_engine_timers* pTimers = &pWorker->Timers;
	size_t iCapacity = pTimers->Capacity;
	__xrt_net_engine_timer** pHeap;

	if ( iNeed <= iCapacity ) {
		return true;
	}
	while ( iCapacity < iNeed ) {
		size_t iNext = iCapacity * 2u;

		if ( (iNext < iCapacity) ||
			 (iNext > pWorker->Engine->Config.TimerLimit) ) {
			iNext = pWorker->Engine->Config.TimerLimit;
		}
		if ( iNext <= iCapacity ) {
			return false;
		}
		iCapacity = iNext;
	}
	pHeap = (__xrt_net_engine_timer**)xrtRealloc(
		pTimers->Heap,
		iCapacity * sizeof(*pHeap)
	);
	if ( pHeap == NULL ) {
		return false;
	}
	pTimers->Heap = pHeap;
	pTimers->Capacity = iCapacity;
	return true;
}



/* 在 Timer 数量增长时低频扩展哈希桶，失败时保留原表继续工作。 */
static void __xrtNetEngineTimerRehash(xnetworker* pWorker)
{
	__xrt_net_engine_timers* pTimers = &pWorker->Timers;
	size_t iNewCount;
	__xrt_net_engine_timer** pBuckets;

	if ( (pTimers->Count <= (pTimers->BucketCount * 2u)) ||
		 (pTimers->BucketCount >= 65536u) ) {
		return;
	}
	iNewCount = pTimers->BucketCount * 2u;
	pBuckets = (__xrt_net_engine_timer**)xrtCalloc(
		iNewCount,
		sizeof(*pBuckets)
	);
	if ( pBuckets == NULL ) {
		xrtClearError();
		return;
	}
	for ( size_t i = 0; i < pTimers->Count; i++ ) {
		__xrt_net_engine_timer* pTimer = pTimers->Heap[i];
		size_t iBucket = __xrtNetEngineTimerHash(pTimer->Id, iNewCount);

		pTimer->HashNext = pBuckets[iBucket];
		pBuckets[iBucket] = pTimer;
	}
	xrtFree(pTimers->Buckets);
	pTimers->Buckets = pBuckets;
	pTimers->BucketCount = iNewCount;
}



/* 初始化一个 Worker 的自适应 Timer 表。 */
static bool __xrtNetEngineTimersInit(xnetworker* pWorker)
{
	__xrt_net_engine_timers* pTimers = &pWorker->Timers;
	size_t iCapacity = pWorker->Engine->Config.TimerLimit;

	memset(pTimers, 0, sizeof(*pTimers));
	if ( iCapacity > XRT_NET_ENGINE_TIMER_INITIAL ) {
		iCapacity = XRT_NET_ENGINE_TIMER_INITIAL;
	}
	pTimers->Heap = (__xrt_net_engine_timer**)xrtMalloc(
		iCapacity * sizeof(*pTimers->Heap)
	);
	pTimers->BucketCount = XRT_NET_ENGINE_TIMER_INITIAL;
	pTimers->Buckets = (__xrt_net_engine_timer**)xrtCalloc(
		pTimers->BucketCount,
		sizeof(*pTimers->Buckets)
	);
	if ( (pTimers->Heap == NULL) || (pTimers->Buckets == NULL) ) {
		xrtFree(pTimers->Heap);
		xrtFree(pTimers->Buckets);
		memset(pTimers, 0, sizeof(*pTimers));
		return false;
	}
	pTimers->Capacity = iCapacity;
	return true;
}



/* 从 ID 哈希表移除一个 Timer。 */
static void __xrtNetEngineTimerHashRemove(
	__xrt_net_engine_timers* pTimers,
	__xrt_net_engine_timer* pTimer
)
{
	size_t iBucket = __xrtNetEngineTimerHash(
		pTimer->Id,
		pTimers->BucketCount
	);
	__xrt_net_engine_timer** ppTimer = &pTimers->Buckets[iBucket];

	while ( (*ppTimer != NULL) && (*ppTimer != pTimer) ) {
		ppTimer = &(*ppTimer)->HashNext;
	}
	if ( *ppTimer == pTimer ) {
		*ppTimer = pTimer->HashNext;
	}
	pTimer->HashNext = NULL;
}



/* 从最小堆和哈希表同时摘除一个 Timer。 */
static __xrt_net_engine_timer* __xrtNetEngineTimerRemove(
	xnetworker* pWorker,
	size_t iIndex
)
{
	__xrt_net_engine_timers* pTimers = &pWorker->Timers;
	__xrt_net_engine_timer* pTimer = pTimers->Heap[iIndex];
	size_t iLast = --pTimers->Count;

	__xrtNetEngineTimerHashRemove(pTimers, pTimer);
	if ( iIndex != iLast ) {
		pTimers->Heap[iIndex] = pTimers->Heap[iLast];
		pTimers->Heap[iIndex]->HeapIndex = (uint32)iIndex;
		if ( (iIndex != 0) && __xrtNetEngineTimerBefore(
			pTimers->Heap[iIndex],
			pTimers->Heap[(iIndex - 1u) / 2u]
		) ) {
			__xrtNetEngineTimerUp(pTimers, iIndex);
		} else {
			__xrtNetEngineTimerDown(pTimers, iIndex);
		}
	}
	pTimer->HeapIndex = UINT32_MAX;
	return pTimer;
}



/* 按 ID 在 Worker 的哈希表中查找 Timer。 */
static __xrt_net_engine_timer* __xrtNetEngineTimerFind(
	xnetworker* pWorker,
	uint64 Id
)
{
	__xrt_net_engine_timers* pTimers = &pWorker->Timers;
	size_t iBucket = __xrtNetEngineTimerHash(Id, pTimers->BucketCount);
	__xrt_net_engine_timer* pTimer = pTimers->Buckets[iBucket];

	while ( (pTimer != NULL) && (pTimer->Id != Id) ) {
		pTimer = pTimer->HashNext;
	}
	return pTimer;
}



/* 终结一个已摘除的 Timer；回调前回收节点，允许周期回调立即复用。 */
static void __xrtNetEngineTimerFinish(
	xnetworker* pWorker,
	__xrt_net_engine_timer* pTimer,
	xnetresult Result
)
{
	xnettimerproc pProc = pTimer->Proc;
	ptr pData = pTimer->Data;
	uint64 Id = pTimer->Id;
	const xnettimerownershipv1* pPolicy = pTimer->OwnershipPolicy;

	if ( Result == XNET_RESULT_OK ) {
		__xrtNetEngineStatAdd(&pWorker->Stats.TimersFired, 1);
	} else if ( Result == XNET_RESULT_CANCELLED ) {
		__xrtNetEngineStatAdd(&pWorker->Stats.TimersCancelled, 1);
	} else if ( Result == XNET_RESULT_CLOSED ) {
		__xrtNetEngineStatAdd(&pWorker->Stats.TimersClosed, 1);
	} else {
		__xrtNetEngineStatError(&pWorker->Stats.TimerErrors, 1);
	}
	(void)xrtAtomic32FetchSub(
		&pWorker->TimerReserved,
		1,
		XMEMORY_ACQ_REL
	);
	__xrtNetEngineTimerRecycle(pWorker, pTimer);
	pProc(pWorker, Id, Result, pData);
	if (pPolicy) pPolicy->Drop(pData);
}



/* 把已经确保容量的 Timer 插入 Worker 的最小堆和 ID 哈希表。 */
static void __xrtNetEngineTimerInsert(
	xnetworker* pWorker,
	__xrt_net_engine_timer* pTimer
)
{
	__xrt_net_engine_timers* pTimers = &pWorker->Timers;
	size_t iBucket;

	pTimer->HeapIndex = (uint32)pTimers->Count;
	pTimers->Heap[pTimers->Count++] = pTimer;
	iBucket = __xrtNetEngineTimerHash(pTimer->Id, pTimers->BucketCount);
	pTimer->HashNext = pTimers->Buckets[iBucket];
	pTimers->Buckets[iBucket] = pTimer;
	__xrtNetEngineTimerUp(pTimers, pTimer->HeapIndex);
	__xrtNetEngineTimerRehash(pWorker);
}



/* 把跨线程提交且已经完整构造的 Timer 加入 Worker。 */
static void __xrtNetEngineTimerAdd(
	xnetworker* pWorker,
	__xrt_net_engine_timer* pTimer
)
{
	if ( !__xrtNetEngineTimerEnsure(
		pWorker,
		pWorker->Timers.Count + 1u
	) ) {
		__xrtNetEngineTimerFinish(
			pWorker,
			pTimer,
			XNET_RESULT_ERROR
		);
		return;
	}
	__xrtNetEngineTimerInsert(pWorker, pTimer);
}



/* 处理截止期限已到的 Timer。周期 Timer 保留同一额度和节点。 */
static void __xrtNetEngineTimersExpire(xnetworker* pWorker)
{
	__xrt_net_engine_timers* pTimers = &pWorker->Timers;
	double iNow = xrtTimer();

	while ( (pTimers->Count != 0) &&
			(pTimers->Heap[0]->Deadline <= iNow) ) {
		__xrt_net_engine_timer* pTimer = pTimers->Heap[0];
		if ( pTimer->PeriodMs != 0 ) {
			pTimer->Deadline = iNow + (double)pTimer->PeriodMs * 0.001;
			__xrtNetEngineTimerDown(pTimers, 0);
			__xrtNetEngineStatAdd(&pWorker->Stats.TimersFired, 1);
			/* The callback may cancel and recycle this timer in place. */
			pTimer->Proc(pWorker, pTimer->Id, XNET_RESULT_OK, pTimer->Data);
		} else {
			__xrtNetEngineTimerRemove(pWorker, 0);
			__xrtNetEngineTimerFinish(pWorker, pTimer, XNET_RESULT_OK);
		}
	}
}



/* 取消指定 Timer；已经终结的 ID 保持无副作用。 */
static void __xrtNetEngineTimerCancelOnWorker(
	xnetworker* pWorker,
	uint64 Id
)
{
	__xrt_net_engine_timer* pTimer = __xrtNetEngineTimerFind(pWorker, Id);

	if ( pTimer != NULL ) {
		pTimer = __xrtNetEngineTimerRemove(pWorker, pTimer->HeapIndex);
		__xrtNetEngineTimerFinish(
			pWorker,
			pTimer,
			XNET_RESULT_CANCELLED
		);
	}
}



/* 以 CLOSED 终结 Worker 停止时仍然等待的全部 Timer。 */
static void __xrtNetEngineTimersClose(xnetworker* pWorker)
{
	while ( pWorker->Timers.Count != 0 ) {
		__xrt_net_engine_timer* pTimer =
			__xrtNetEngineTimerRemove(pWorker, 0);

		__xrtNetEngineTimerFinish(pWorker, pTimer, XNET_RESULT_CLOSED);
	}
}



/* 释放已经排空的 Timer 表。 */
static void __xrtNetEngineTimersUnit(xnetworker* pWorker)
{
	xrtFree(pWorker->Timers.Heap);
	xrtFree(pWorker->Timers.Buckets);
	memset(&pWorker->Timers, 0, sizeof(pWorker->Timers));
	pWorker->TimersReady = false;
}



/* 返回下一次 Worker 等待使用的单调截止时间。 */
static double __xrtNetEngineNextDeadline(xnetworker* pWorker)
{
	if ( (xrtAtomic32Load(
		&pWorker->CommandPending,
		XMEMORY_ACQUIRE
	 ) != 0) ||
		 (xrtAtomic32Load(
			&pWorker->InternalPending,
			XMEMORY_ACQUIRE
		 ) != 0) ) {
		return xrtTimer();
	}
	if ( pWorker->Timers.Count != 0 ) {
		return pWorker->Timers.Heap[0]->Deadline;
	}
	return __xrtWaitAfter(pWorker->Engine->Config.IdleWait);
}



/* 在固定预算内按生产顺序消费内部命令，并由 owner 保留未消费尾部。 */
static size_t __xrtNetEngineInternalDrain(
	xnetworker* pWorker,
	size_t iBudget
)
{
	__xrt_net_engine_internal* pOrdered = pWorker->InternalReady;
	size_t iCount = 0;

	if ( pOrdered == NULL ) {
		__xrt_net_engine_internal* pCommand =
			(__xrt_net_engine_internal*)xrtAtomicPtrExchange(
				&pWorker->InternalCommands,
				NULL,
				XMEMORY_ACQ_REL
			);

		while ( pCommand != NULL ) {
			__xrt_net_engine_internal* pNext = pCommand->Next;

			pCommand->Next = pOrdered;
			pOrdered = pCommand;
			pCommand = pNext;
		}
	}
	while ( (pOrdered != NULL) && (iCount < iBudget) ) {
		__xrt_net_engine_internal* pNext = pOrdered->Next;
		xnettaskproc pTask = pOrdered->Task;
		ptr pData = pOrdered->Data;

		pOrdered->Next = NULL;
		pOrdered->Task = NULL;
		pOrdered->Data = NULL;
		(void)xrtAtomic32FetchSub(
			&pWorker->InternalPending,
			1,
			XMEMORY_ACQ_REL
		);
		pTask(pWorker, pData);
		pOrdered = pNext;
		iCount++;
	}
	pWorker->InternalReady = pOrdered;
	return iCount;
}



/* 在 Worker 线程内分发端口事件并转移 Accept 结果所有权。 */
static void __xrtNetEngineDispatch(
	xnetworker* pWorker,
	const xnetportevent* pEvents,
	size_t iCount
)
{
	for ( size_t i = 0; i < iCount; i++ ) {
		const xnetportevent* pEvent = &pEvents[i];
		xnetcompletion* pCompletion = (xnetcompletion*)pEvent->User;

		__xrtNetEngineStatAdd(&pWorker->Stats.Events, 1);
		if ( (pCompletion != NULL) && (pCompletion->Proc != NULL) ) {
			pCompletion->Proc(pWorker, pEvent, pCompletion->Data);
		} else if ( pEvent->Accepted != NULL ) {
			(void)xrtNetSocketClose(pEvent->Accepted);
		}
	}
}



/* 消费不超过预算的命令，返回实际消费数量。 */
static size_t __xrtNetEngineCommandsDrain(
	xnetworker* pWorker,
	size_t iBudget
)
{
	size_t iCount = 0;

	while ( iCount < iBudget ) {
		__xrt_net_engine_command* pCommand;
		ptr pItem = NULL;
		xqueueresult Result = xrtMPSCQueueTryPop(
			&pWorker->Commands,
			&pItem
		);

		if ( Result != XQUEUE_OK ) {
			break;
		}
		(void)xrtAtomic32FetchSub(
			&pWorker->CommandPending,
			1,
			XMEMORY_ACQ_REL
		);
		pCommand = (__xrt_net_engine_command*)pItem;
		if ( pCommand == NULL ) {
			continue;
		}
		if ( (pCommand->Type == XRT_NET_ENGINE_COMMAND_TASK) ||
			 (pCommand->Type == XRT_NET_ENGINE_COMMAND_RUNTIME_TASK) ) {
			pCommand->Task(pWorker, pCommand->Data);
			if (pCommand->OwnershipPolicy) pCommand->OwnershipPolicy->Drop(pCommand->Data);
			__xrtNetEngineStatAdd(&pWorker->Stats.PostsExecuted, 1);
		} else if ( pCommand->Type == XRT_NET_ENGINE_COMMAND_TIMER_ADD ) {
			__xrtNetEngineTimerAdd(pWorker, pCommand->Timer);
			pCommand->Timer = NULL;
		} else if ( pCommand->Type ==
			XRT_NET_ENGINE_COMMAND_TIMER_CANCEL ) {
			__xrtNetEngineTimerCancelOnWorker(
				pWorker,
				pCommand->TimerId
			);
		}
		__xrtNetEngineCommandRecycle(pWorker, pCommand);
		iCount++;
	}
	return iCount;
}



/* 按投递代排空停机任务，大批已受理任务只占一代。 */
static bool __xrtNetEngineShutdownDrain(xnetworker* pWorker)
{
	for ( uint32 i = 0; i < XRT_NET_ENGINE_SHUTDOWN_ROUNDS; i++ ) {
		size_t iInternal = __xrtNetEngineInternalDrain(
			pWorker,
			SIZE_MAX
		);
		size_t iCommands = __xrtNetEngineCommandsDrain(
			pWorker,
			SIZE_MAX
		);

		if ( (iInternal == 0) && (iCommands == 0) ) {
			return true;
		}
	}
	return false;
}



/* 记录一次不收敛停机并封闭后续内部投递。 */
static void __xrtNetEngineShutdownStall(xnetworker* pWorker)
{
	uint32 iExpected = 0;

	xrtAtomic32Store(
		&pWorker->ShutdownPhase,
		XRT_NET_ENGINE_SHUTDOWN_SEALED,
		XMEMORY_RELEASE
	);
	if ( xrtAtomic32CompareExchange(
		&pWorker->ShutdownFailed,
		&iExpected,
		1,
		XMEMORY_ACQ_REL,
		XMEMORY_ACQUIRE
	) ) {
		__xrtNetEngineStatError(&pWorker->Stats.ShutdownStalls, 1);
	}
}



/* 封口后不再产生新任务，因此剩余快照必然有限。 */
static void __xrtNetEngineShutdownDrainSealed(xnetworker* pWorker)
{
	for ( ;; ) {
		size_t iInternal = __xrtNetEngineInternalDrain(
			pWorker,
			SIZE_MAX
		);
		size_t iCommands = __xrtNetEngineCommandsDrain(
			pWorker,
			SIZE_MAX
		);

		if ( (iInternal == 0) && (iCommands == 0) ) {
			return;
		}
	}
}



/* Worker 主循环公平地交替处理命令、Timer 和端口事件。 */
static int32 __xrtNetEngineWorkerRun(ptr pData)
{
	xnetworker* pWorker = (xnetworker*)pData;

	xrtAtomic64Store(
		&pWorker->ThreadId,
		xrtThreadCurrentId(),
		XMEMORY_RELEASE
	);
	if ( !__xrtNetPortThreadClaim(pWorker->Port) ) {
		return 1;
	}
	xrtAtomic32Store(&pWorker->Running, 1, XMEMORY_RELEASE);
	while ( xrtAtomic32Load(&pWorker->Stop, XMEMORY_ACQUIRE) == 0 ) {
		size_t iEventCount = 0;
		xnetresult Result;

		(void)__xrtNetEngineInternalDrain(
			pWorker,
			XRT_NET_ENGINE_COMMAND_BUDGET
		);
		(void)__xrtNetEngineCommandsDrain(
			pWorker,
			XRT_NET_ENGINE_COMMAND_BUDGET
		);
		__xrtNetEngineTimersExpire(pWorker);
		double Deadline = __xrtNetEngineNextDeadline(pWorker);
		__xrtNetEnginePark(pWorker, true);
		Result = __xrtNetPortWait(
			pWorker->Port,
			pWorker->Events,
			pWorker->Engine->Config.EventBatch,
			Deadline,
			&iEventCount
		);
		__xrtNetEnginePark(pWorker, false);
		if ( Result == XNET_RESULT_OK ) {
			__xrtNetEngineDispatch(
				pWorker,
				pWorker->Events,
				iEventCount
			);
		} else if ( Result == XNET_RESULT_ERROR ) {
			int64 iDelay = pWorker->Engine->Config.IdleWait;

			#if XRT_NET_STATS_LEVEL >= XNET_STATS_BASIC
				const xerror* pError = xrtGetError();
				uint32 iCode = XNET_ERROR_PORT_WAIT;

				if ( (pError != NULL) &&
					 (strcmp(xrtErrorDomain(pError), "xrt.net") == 0) ) {
					iCode = (uint32)xrtErrorCode(pError);
				}
				__xrtNetStatBasicStore32(
					&pWorker->Stats.LastWaitError,
					iCode
				);
				__xrtNetStatBasicStore32(
					&pWorker->Stats.LastWaitSystemCode,
					(uint32)((pError != NULL) ?
						xrtErrorSystemCode(pError) : 0)
				);
			#endif
			__xrtNetEngineStatError(&pWorker->Stats.WaitErrors, 1);
			xrtClearError();
			if ( iDelay < 1 ) {
				iDelay = 1;
			} else if ( iDelay > 10 ) {
				iDelay = 10;
			}
			xrtSleep(iDelay);
		}
		__xrtNetEngineTimersExpire(pWorker);
	}
	xrtAtomic32Store(
		&pWorker->ShutdownPhase,
		XRT_NET_ENGINE_SHUTDOWN_DRAINING,
		XMEMORY_RELEASE
	);
	if ( !__xrtNetEngineShutdownDrain(pWorker) ) {
		__xrtNetEngineShutdownStall(pWorker);
		__xrtNetEngineShutdownDrainSealed(pWorker);
	}
	__xrtNetEngineTimersClose(pWorker);
	if ( (xrtAtomic32Load(
		&pWorker->ShutdownPhase,
		XMEMORY_ACQUIRE
	 ) != XRT_NET_ENGINE_SHUTDOWN_SEALED) &&
		 !__xrtNetEngineShutdownDrain(pWorker) ) {
		__xrtNetEngineShutdownStall(pWorker);
	}
	xrtAtomic32Store(
		&pWorker->ShutdownPhase,
		XRT_NET_ENGINE_SHUTDOWN_SEALED,
		XMEMORY_RELEASE
	);
	__xrtNetEngineShutdownDrainSealed(pWorker);
	xrtAtomic32Store(&pWorker->Running, 0, XMEMORY_RELEASE);
	if ( !__xrtNetPortThreadRelease(pWorker->Port) ) {
		return 1;
	}
	return 0;
}



/* Keep the worker identity through resident exit cleanup and real thread exit. */
static int32 __xrtNetEngineWorkerMain(ptr pData)
{
	xnetworker* pWorker = pData;
	int32 Result = __xrtNetEngineWorkerRun(pData);
	const xnetengineworkerexitownershipv1* pPolicy = pWorker->Engine->ExitPolicy;
	if (pPolicy) pPolicy->Exit(pWorker->Engine->ExitData);
	/* OwnershipWalk requires FINISHED when not parked. The real thread cannot
	 * publish that state until this exit callback AND XRT TLS cleanup return. */
	return Result;
}

#if defined(XRT_FEATURE_NET_TCP_RETIRE)
xnetworker* __xrtNetEngineCurrentThread(void)
{
	return __xrtThreadCurrentDataFor(__xrtNetEngineWorkerMain);
}
#endif

/* 释放尚未进入 Worker 的命令；正常停止时队列已经排空。 */
static void __xrtNetEngineCommandDiscard(ptr pItem, ptr pData)
{
	__xrt_net_engine_command* pCommand =
		(__xrt_net_engine_command*)pItem;
	xnetworker* pWorker = (xnetworker*)pData;

	if ( pCommand == NULL ) {
		return;
	}
	(void)xrtAtomic32FetchSub(
		&pWorker->CommandPending,
		1,
		XMEMORY_ACQ_REL
	);
	if ( pCommand->Timer != NULL ) {
		__xrtNetEngineTimerFinish(
			pWorker,
			pCommand->Timer,
			XNET_RESULT_CLOSED
		);
	}
	if (pCommand->OwnershipPolicy) pCommand->OwnershipPolicy->Drop(pCommand->Data);
	__xrtNetEngineCommandRecycle(pWorker, pCommand);
}



/* 释放 Worker 一次运行周期资源；Busy 缓冲池保留给重启或重试。 */
static bool __xrtNetEngineWorkerUnit(xnetworker* pWorker)
{
	xerror* pError = NULL;
	bool bResult = true;

	if ( pWorker->Port != NULL ) {
		if ( !xrtNetPortDestroy(pWorker->Port) ) {
			bResult = false;
			__xrtNetEngineErrorKeep(&pError);
		}
		pWorker->Port = NULL;
	}
	if ( pWorker->CommandsReady ) {
		xrtMPSCQueueClose(&pWorker->Commands);
		(void)xrtMPSCQueueDrain(
			&pWorker->Commands,
			__xrtNetEngineCommandDiscard,
			pWorker
		);
		xrtMPSCQueueUnit(&pWorker->Commands);
		pWorker->CommandsReady = false;
	}
	if ( pWorker->TimersReady ) {
		__xrtNetEngineTimersClose(pWorker);
		__xrtNetEngineTimersUnit(pWorker);
	}
	xrtFree(pWorker->Events);
	pWorker->Events = NULL;
	__xrtNetWorkerNodeCacheClear(pWorker);
	if ( pWorker->CacheLockReady ) {
		if ( xrtMutexUnit(&pWorker->CacheLock) ) {
			pWorker->CacheLockReady = false;
		} else {
			bResult = false;
			__xrtNetEngineErrorKeep(&pError);
		}
	}
	if ( pWorker->BufferPool != NULL ) {
		if ( xrtNetBufPoolDestroy(pWorker->BufferPool) ) {
			pWorker->BufferPool = NULL;
		} else {
			bResult = false;
			__xrtNetEngineErrorKeep(&pError);
		}
	}
	xrtAtomic32Store(&pWorker->TimerReserved, 0, XMEMORY_RELEASE);
	xrtAtomic32Store(&pWorker->CommandPending, 0, XMEMORY_RELEASE);
	if ( !bResult ) {
		__xrtNetEngineErrorRestore(
			pError,
			XNET_ERROR_ENGINE_STOP,
			"stop-worker",
			"network worker cleanup failed"
		);
	}
	return bResult;
}



/* 建立一个 Worker 的队列、Timer、端口和线程。 */
static bool __xrtNetEngineWorkerStart(xnetworker* pWorker)
{
	xnetengine* pEngine = pWorker->Engine;
	xnetportconfig PortConfig;

	if ( pWorker->Thread != NULL ) {
		__xrtNetEngineError(
			XERR_STATE,
			XNET_ERROR_ENGINE_START,
			"start-worker",
			"network worker still owns a previous thread"
		);
		return false;
	}
	xrtAtomic32Store(&pWorker->Stop, 0, XMEMORY_RELEASE);
	pWorker->OwnershipParked = false;
	pWorker->OwnershipPortExposed = false;
	xrtAtomic32Store(&pWorker->Running, 0, XMEMORY_RELEASE);
	xrtAtomic32Store(
		&pWorker->ShutdownPhase,
		XRT_NET_ENGINE_SHUTDOWN_ACTIVE,
		XMEMORY_RELEASE
	);
	xrtAtomic32Store(&pWorker->ShutdownFailed, 0, XMEMORY_RELEASE);
	xrtAtomic32Store(&pWorker->CommandPending, 0, XMEMORY_RELEASE);
	xrtAtomicPtrStore(
		&pWorker->InternalCommands,
		NULL,
		XMEMORY_RELEASE
	);
	pWorker->InternalReady = NULL;
	xrtAtomic32Store(
		&pWorker->InternalPending,
		0,
		XMEMORY_RELEASE
	);
	xrtAtomic64Store(&pWorker->ThreadId, 0, XMEMORY_RELEASE);
	pWorker->NodeCacheLimit = pEngine->Config.NodeCacheBytes;
	if ( pWorker->BufferPool == NULL ) {
		pWorker->BufferPool = xrtNetBufPoolCreate(&pEngine->BufferConfig);
		if ( pWorker->BufferPool == NULL ) {
			return false;
		}
		pWorker->BufferPool->ParentEngine = pEngine;
	}
	if ( !pWorker->CacheLockReady ) {
		if ( !xrtMutexInit(&pWorker->CacheLock) ) {
			(void)__xrtNetEngineWorkerUnit(pWorker);
			return false;
		}
		pWorker->CacheLockReady = true;
	}
	if ( !xrtMPSCQueueInit(
		&pWorker->Commands,
		pEngine->Config.CommandCapacity
	) ) {
		(void)__xrtNetEngineWorkerUnit(pWorker);
		return false;
	}
	pWorker->CommandsReady = true;
	if ( !__xrtNetEngineTimersInit(pWorker) ) {
		(void)__xrtNetEngineWorkerUnit(pWorker);
		return false;
	}
	pWorker->TimersReady = true;
	pWorker->Events = (xnetportevent*)xrtCalloc(
		pEngine->Config.EventBatch,
		sizeof(*pWorker->Events)
	);
	if ( pWorker->Events == NULL ) {
		(void)__xrtNetEngineWorkerUnit(pWorker);
		return false;
	}
	xrtNetPortConfigInit(&PortConfig);
	PortConfig.Backend = pEngine->Config.Backend;
	PortConfig.PostLimit = pEngine->Config.PortPostLimit;
	PortConfig.WatchLimit = pEngine->Config.PortWatchLimit;
	PortConfig.OperationLimit = pEngine->Config.PortOperationLimit;
	PortConfig.OperationCache = pEngine->Config.PortOperationCache;
	pWorker->Port = xrtNetPortCreate(&PortConfig);
	if ( pWorker->Port == NULL ) {
		(void)__xrtNetEngineWorkerUnit(pWorker);
		return false;
	}
	if ( !__xrtNetPortThreadRelease(pWorker->Port) ) {
		(void)__xrtNetEngineWorkerUnit(pWorker);
		return false;
	}
	pWorker->Thread = xrtThreadCreate(
		__xrtNetEngineWorkerMain,
		pWorker,
		pEngine->Config.ThreadStack
	);
	if ( pWorker->Thread == NULL ) {
		(void)__xrtNetPortThreadClaim(pWorker->Port);
		(void)__xrtNetEngineWorkerUnit(pWorker);
		return false;
	}
	while ( xrtAtomic32Load(&pWorker->Running, XMEMORY_ACQUIRE) == 0 ) {
		if ( xrtThreadState(pWorker->Thread) == XTHREAD_FINISHED ) {
			(void)xrtThreadWait(pWorker->Thread);
			xrtThreadDestroy(pWorker->Thread);
			pWorker->Thread = NULL;
			(void)__xrtNetPortThreadClaim(pWorker->Port);
			(void)__xrtNetEngineWorkerUnit(pWorker);
			__xrtNetEngineError(
				XERR_INTERNAL,
				XNET_ERROR_ENGINE_START,
				"start-worker",
				"network worker exited during startup"
			);
			return false;
		}
		xrtThreadYield();
	}
	return true;
}



/* 请求一个 Worker 停止；端口唤醒失败时仍可由有限空闲等待退出。 */
static void __xrtNetEngineWorkerStopRequest(xnetworker* pWorker)
{
	if ( pWorker->Thread == NULL ) {
		return;
	}
	xrtAtomic32Store(&pWorker->Stop, 1, XMEMORY_RELEASE);
	if ( pWorker->CommandsReady ) {
		xrtMPSCQueueClose(&pWorker->Commands);
	}
	if ( pWorker->Port != NULL ) {
		__xrtNetEngineWake(pWorker);
	}
}



/* 等待一个已请求停止的 Worker 排空任务并释放运行资源。 */
static bool __xrtNetEngineWorkerStop(xnetworker* pWorker)
{
	bool bResult;
	bool bShutdownFailed;

	if ( pWorker->Thread == NULL ) {
		/* A prior join may have failed to claim the port. Never discard that
		 * still-owned slot by calling Destroy from the wrong thread on retry. */
		if ( pWorker->Port != NULL && !__xrtNetPortThreadClaim(pWorker->Port) ) {
			return false;
		}
		return __xrtNetEngineWorkerUnit(pWorker);
	}
	if ( xrtThreadWait(pWorker->Thread) != XWAIT_OK ) {
		return false;
	}
	bShutdownFailed = xrtAtomic32Load(
		&pWorker->ShutdownFailed,
		XMEMORY_ACQUIRE
	) != 0;
	xrtThreadDestroy(pWorker->Thread);
	pWorker->Thread = NULL;
	xrtAtomic64Store(&pWorker->ThreadId, 0, XMEMORY_RELEASE);
	if ( !__xrtNetPortThreadClaim(pWorker->Port) ) {
		return false;
	}
	bResult = __xrtNetEngineWorkerUnit(pWorker);
	if ( bShutdownFailed ) {
		__xrtNetEngineError(
			XERR_STATE,
			XNET_ERROR_ENGINE_STOP,
			"stop-worker",
			"network worker shutdown tasks did not converge"
		);
		return false;
	}
	return bResult;
}



/* 同步停止与非等待退休共用提交关门、停机请求及真实线程 join。 */
static xnetretireresult __xrtNetEngineWorkersRetire(
	xnetengine* pEngine,
	uint32 iCount,
	bool bWait,
	bool bReleaseResources
)
{
	xerror* pError = NULL;
	bool bResult = true;

	/* 先同时关门，避免等待前一个 Worker 时后面的 Worker 继续受理。 */
	for ( uint32 i = 0; i < iCount; i++ ) {
		(void)xrtAtomic32FetchOr(
			&pEngine->Workers[i].Submitters,
			XRT_NET_ENGINE_SUBMIT_CLOSED,
			XMEMORY_ACQ_REL
		);
	}
	for ( uint32 i = 0; i < iCount; i++ ) {
		while ( xrtAtomic32Load(
			&pEngine->Workers[i].Submitters,
			XMEMORY_ACQUIRE
		) != XRT_NET_ENGINE_SUBMIT_CLOSED ) {
			if ( !bWait ) {
				return XNET_RETIRE_BUSY;
			}
			xrtThreadYield();
		}
	}
	for ( uint32 i = 0; i < iCount; i++ ) {
		__xrtNetEngineWorkerStopRequest(&pEngine->Workers[i]);
	}
	if ( !bWait ) {
		if ( xrtNetEngineCurrent(pEngine) != NULL ) {
			return XNET_RETIRE_BUSY;
		}
		for ( uint32 i = 0; i < iCount; i++ ) {
			xthread* pThread = pEngine->Workers[i].Thread;
			xwaitresult Result = pThread != NULL ?
				xrtThreadWaitFor(pThread, 0) : XWAIT_OK;
			if ( Result != XWAIT_OK ) {
				return Result == XWAIT_TIMEOUT ? XNET_RETIRE_BUSY : XNET_RETIRE_ERROR;
			}
		}
		/* 池的统计并非原子；只能在全部 Worker 真实退出后读取。 */
		for ( uint32 i = 0; i < iCount; i++ ) {
			xnetbufpoolinfo Info;
			xrtNetBufPoolGet(pEngine->Workers[i].BufferPool, &Info);
			if ( Info.LiveBlocks != 0 ) {
				return XNET_RETIRE_BUSY;
			}
		}
	}
	if (!bReleaseResources) {
		for (uint32 i = 0; i < iCount; ++i) {
			if (xrtAtomic32Load(&pEngine->Workers[i].ShutdownFailed, XMEMORY_ACQUIRE)) {
				__xrtNetEngineError(XERR_STATE, XNET_ERROR_ENGINE_STOP,
					"prepare-engine", "network worker shutdown tasks did not converge");
				return XNET_RETIRE_ERROR;
			}
		}
		return XNET_RETIRE_READY;
	}
	for ( uint32 i = 0; i < iCount; i++ ) {
		if ( !__xrtNetEngineWorkerStop(&pEngine->Workers[i]) ) {
			bResult = false;
			__xrtNetEngineErrorKeep(&pError);
		}
	}
	if ( !bResult ) {
		__xrtNetEngineErrorRestore(
			pError,
			XNET_ERROR_ENGINE_STOP,
			"stop-engine",
			"network worker shutdown failed"
		);
	}
	return bResult ? XNET_RETIRE_READY : XNET_RETIRE_ERROR;
}



/* 保留原同步停止合同；失败时仍由调用方持有 Engine。 */
static bool __xrtNetEngineWorkersStop(xnetengine* pEngine, uint32 iCount)
{
	return __xrtNetEngineWorkersRetire(pEngine, iCount, true, true) == XNET_RETIRE_READY;
}



/* 占用 Worker 提交侧，关门后不再允许新生产者进入。 */
static bool __xrtNetEngineSubmitGateEnter(xnetworker* pWorker)
{
	xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) return false;
	uint32 iGate = xrtAtomic32Load(
		&pWorker->Submitters,
		XMEMORY_ACQUIRE
	);

	for ( ;; ) {
		uint32 iExpected = iGate;

		if ( ((iGate & XRT_NET_ENGINE_SUBMIT_CLOSED) != 0) ||
			 ((iGate & XRT_NET_ENGINE_SUBMIT_COUNT) ==
			 XRT_NET_ENGINE_SUBMIT_COUNT) ) {
			if (!xrtOwnershipScopeEnd(&Mutation)) abort();
			return false;
		}
		if ( xrtAtomic32CompareExchange(
			&pWorker->Submitters,
			&iExpected,
			iGate + 1u,
			XMEMORY_ACQ_REL,
			XMEMORY_ACQUIRE
		) ) {
			break;
		}
		iGate = iExpected;
	}
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	return true;
}



/* 在 Engine 仍运行时占用 Worker 提交侧，防止 Stop 提前释放队列。 */
static void __xrtNetEngineSubmitLeave(xnetworker* pWorker);
static bool __xrtNetEngineSubmitEnter(xnetworker* pWorker)
{
	if ( xrtNetEngineState(pWorker->Engine) != XNET_ENGINE_RUNNING ) {
		return false;
	}
	if ( !__xrtNetEngineSubmitGateEnter(pWorker) ) {
		return false;
	}
	if ( xrtNetEngineState(pWorker->Engine) != XNET_ENGINE_RUNNING ||
		pWorker->Engine->OwnershipClaim || pWorker->Engine->OwnershipCleared ) {
		__xrtNetEngineSubmitLeave(pWorker);
		return false;
	}
	return true;
}



/* 释放 Worker 提交侧占用。 */
static void __xrtNetEngineSubmitLeave(xnetworker* pWorker)
{
	xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	(void)xrtAtomic32FetchSub(
		&pWorker->Submitters,
		1,
		XMEMORY_ACQ_REL
	);
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
}



/* 在硬上限内原子预留一个 Timer 槽。 */
static bool __xrtNetEngineTimerReserve(xnetworker* pWorker)
{
	uint32 iReserved = xrtAtomic32Load(
		&pWorker->TimerReserved,
		XMEMORY_ACQUIRE
	);
	uint32 iLimit = (uint32)pWorker->Engine->Config.TimerLimit;

	while ( iReserved < iLimit ) {
		uint32 iExpected = iReserved;

		if ( xrtAtomic32CompareExchange(
			&pWorker->TimerReserved,
			&iExpected,
			iReserved + 1u,
			XMEMORY_ACQ_REL,
			XMEMORY_ACQUIRE
		) ) {
			return true;
		}
		iReserved = iExpected;
	}
	return false;
}



/* 为指定 Worker 分配可反向定位的非零 Timer ID。 */
static uint64 __xrtNetEngineTimerId(xnetworker* pWorker)
{
	xnetengine* pEngine = pWorker->Engine;

	for ( uint32 i = 0; i < 8u; i++ ) {
		uint64 iSerial = xrtAtomic64FetchAdd(
			&pEngine->NextTimer,
			1,
			XMEMORY_RELAXED
		);
		uint64 Id = (iSerial * (uint64)pEngine->WorkerCount) +
			(uint64)pWorker->Index + 1u;

		if ( (Id != 0) &&
			 (((Id - 1u) % pEngine->WorkerCount) == pWorker->Index) ) {
			return Id;
		}
	}
	return 0;
}



/* 检查 Engine 配置的硬边界和平台无关枚举。 */
static bool __xrtNetEngineConfigValid(const xnetengineconfig* pConfig)
{
	if ( (pConfig->BufferPool != NULL) &&
		 !__xrtNetBufPoolConfigValid(pConfig->BufferPool) ) {
		return false;
	}
	if ( (pConfig->IdleWait < XRT_WAIT_FOREVER) ||
        (pConfig->Backend < XNET_PORT_AUTO) ||
		 (pConfig->Backend > XNET_PORT_SELECT) ||
		 (pConfig->Workers > XRT_NET_ENGINE_WORKERS_MAX) ||
		 (pConfig->CommandCapacity < 2u) ||
		 (pConfig->CommandCapacity > XRT_QUEUE_MAX_CAPACITY) ||
		 (pConfig->TimerLimit == 0) ||
		 (pConfig->TimerLimit > UINT32_MAX) ||
		 (pConfig->TimerLimit >
			(SIZE_MAX / sizeof(__xrt_net_engine_timer*))) ||
		 (pConfig->EventBatch == 0) ||
		 (pConfig->EventBatch > XRT_NET_ENGINE_EVENT_BATCH_MAX) ||
		 (pConfig->PortPostLimit == 0) ) {
		__xrtNetEngineError(
			XERR_ARGUMENT,
			XNET_ERROR_ENGINE_CREATE,
			"create-engine",
			"invalid network engine configuration"
		);
		return false;
	}
	return true;
}



XRT_API bool xrtNetEngineConfigValidate(const xnetengineconfig* pConfig)
{
	if (!pConfig) { __xrtErrorSetInvalidArgument(); return false; }
	return __xrtNetEngineConfigValid(pConfig);
}
/* 初始化兼顾吞吐与内存占用的 Engine 默认配置。 */
XRT_API void xrtNetEngineConfigInit(xnetengineconfig* pConfig)
{
	if ( pConfig == NULL ) {
		return;
	}
	memset(pConfig, 0, sizeof(*pConfig));
	pConfig->Backend = XNET_PORT_AUTO;
	pConfig->BufferPool = NULL;
	pConfig->CommandCapacity = XRT_NET_ENGINE_COMMAND_DEFAULT;
	pConfig->NodeCacheBytes = XRT_NET_ENGINE_NODE_CACHE_DEFAULT;
	pConfig->TimerLimit = XRT_NET_ENGINE_TIMER_DEFAULT;
	pConfig->EventBatch = XRT_NET_ENGINE_EVENT_BATCH_DEFAULT;
	pConfig->PortPostLimit = 4096u;
	pConfig->PortWatchLimit = 0;
	pConfig->PortOperationLimit = 0;
	pConfig->PortOperationCache = 64u;
	pConfig->IdleWait = XRT_NET_ENGINE_IDLE_WAIT;
}



/* 初始化一个借用过程和数据的端口 Completion。 */
XRT_API void xrtNetCompletionInit(
	xnetcompletion* pCompletion,
	xnetcompletionproc pProc,
	ptr pData
)
{
	if ( pCompletion == NULL ) {
		return;
	}
	pCompletion->Proc = pProc;
	pCompletion->Data = pData;
}



/* 创建停止状态的 Engine 和固定 Worker 描述数组。 */
static xnetengine* __xrtNetEngineCreate(const xnetengineconfig* pConfig,
	ptr pExitData, const xnetengineworkerexitownershipv1* pExitPolicy)
{
	xnetengineconfig Config;
	xnetbufpoolconfig BufferConfig;
	xnetengine* pEngine;
	uint32 iWorkers;

	xrtNetEngineConfigInit(&Config);
	xrtNetBufPoolConfigInit(&BufferConfig);
	if ( pConfig != NULL ) {
		Config = *pConfig;
		if ( pConfig->BufferPool != NULL ) {
			BufferConfig = *pConfig->BufferPool;
		}
	}
	if ( !__xrtNetEngineConfigValid(&Config) ) {
		return NULL;
	}
	iWorkers = Config.Workers;
	if ( iWorkers == 0 ) {
		iWorkers = __xrtProcessorCount();
		if ( iWorkers > XRT_NET_ENGINE_AUTO_WORKERS_MAX ) {
			iWorkers = XRT_NET_ENGINE_AUTO_WORKERS_MAX;
		}
		if ( iWorkers == 0 ) {
			iWorkers = 1;
		}
	}
	pEngine = (xnetengine*)xrtCalloc(1, sizeof(*pEngine));
	if ( pEngine == NULL ) {
		return NULL;
	}
	pEngine->Workers = (xnetworker*)xrtCalloc(
		iWorkers,
		sizeof(*pEngine->Workers)
	);
	if ( pEngine->Workers == NULL ) {
		xrtFree(pEngine);
		return NULL;
	}
	if ( !xrtMutexInit(&pEngine->Lifecycle) ) {
		xrtFree(pEngine->Workers);
		xrtFree(pEngine);
		return NULL;
	}
	pEngine->Config = Config;
	pEngine->Config.BufferPool = NULL;
	pEngine->BufferConfig = BufferConfig;
	pEngine->WorkerCount = iWorkers;
	pEngine->RefCount = 1;
	pEngine->CreatorOwned = true;
	pEngine->ExitData = pExitData;
	pEngine->ExitPolicy = pExitPolicy;
	xrtAtomic32Init(&pEngine->State, XNET_ENGINE_STOPPED);
	xrtAtomic32Init(&pEngine->LiveObjects, 0);
	xrtAtomic64Init(&pEngine->NextTimer, 0);
	xrtAtomic64Init(&pEngine->NextOperation, 0);
	xrtAtomic64Init(&pEngine->TcpSocketBuffers, 0);
	for ( uint32 i = 0; i < iWorkers; i++ ) {
		xnetworker* pWorker = &pEngine->Workers[i];

		pWorker->Engine = pEngine;
		pWorker->Index = i;
		xrtAtomic32Init(&pWorker->Running, 0);
		xrtAtomic32Init(&pWorker->Stop, 0);
		xrtAtomic32Init(
			&pWorker->ShutdownPhase,
			XRT_NET_ENGINE_SHUTDOWN_ACTIVE
		);
		xrtAtomic32Init(&pWorker->ShutdownFailed, 0);
		xrtAtomic32Init(
			&pWorker->Submitters,
			XRT_NET_ENGINE_SUBMIT_CLOSED
		);
		xrtAtomic32Init(&pWorker->CommandPending, 0);
		xrtAtomic32Init(&pWorker->TimerReserved, 0);
		xrtAtomic64Init(&pWorker->ThreadId, 0);
		xrtAtomicPtrInit(&pWorker->InternalCommands, NULL);
		xrtAtomic32Init(&pWorker->InternalPending, 0);
		xrtAtomic64Init(&pWorker->NodeCachedBytes, 0);
		__xrtNetEngineStatsInit(&pWorker->Stats);
	}
	return pEngine;
}
XRT_API xnetengine* xrtNetEngineCreate(const xnetengineconfig* pConfig)
{ return __xrtNetEngineCreate(pConfig, NULL, NULL); }
XRT_API xnetengine* xrtNetEngineCreateOwnedExitV1(const xnetengineconfig* pConfig,
	ptr pData, const xnetengineworkerexitownershipv1* pPolicy)
{
	if (!pData || !pPolicy || pPolicy->size != sizeof(*pPolicy) || !pPolicy->Exit || !pPolicy->Drop ||
		!pPolicy->Ops || !pPolicy->Ops->Count || !pPolicy->Ops->Trace) {
		__xrtErrorSetInvalidArgument(); return NULL;
	}
	return __xrtNetEngineCreate(pConfig, pData, pPolicy);
}
XRT_API bool xrtNetEngineGetConfig(const xnetengine* pInput,
	xnetengineconfig* pConfig, xnetbufpoolconfig* pBufferPool)
{
	if (!pInput || !pConfig || !pBufferPool) { __xrtErrorSetInvalidArgument(); return false; }
	xnetengine* pEngine = (xnetengine*)pInput; xrtownershipscope Mutation = {0};
	if (!__xrtNetEngineLock(pEngine, &Mutation)) return false;
	bool bValid = pEngine->CreatorOwned && !pEngine->ResourcesRetired && !pEngine->Retiring &&
		!pEngine->OwnershipClaim && !pEngine->OwnershipCleared;
	if (bValid) {
		xnetengineconfig Config = pEngine->Config; Config.BufferPool = pBufferPool;
		*pBufferPool = pEngine->BufferConfig; *pConfig = Config;
	}
	__xrtNetEngineUnlock(pEngine, &Mutation);
	if (!bValid) __xrtErrorSetInvalidState();
	return bValid;
}
XRT_API bool xrtNetEngineBackendInfo(const xnetengine* pInput,
	uint32 iWorker, xnetportbackendinfo* pInfo)
{
	if (!pInput || !pInfo) { __xrtErrorSetInvalidArgument(); return false; }
	xnetengine* pEngine = (xnetengine*)pInput; xrtownershipscope Mutation = {0};
	if (!__xrtNetEngineLock(pEngine, &Mutation)) return false;
	bool bRange = iWorker < pEngine->WorkerCount;
	bool bValid = bRange && pEngine->CreatorOwned && !pEngine->Retiring &&
		!pEngine->OwnershipClaim && !pEngine->OwnershipCleared && xrtNetEngineState(pEngine) == XNET_ENGINE_RUNNING;
	if (bValid) {
		const xnetport* pPort = pEngine->Workers[iWorker].Port;
		bValid = pPort != NULL;
		if (bValid) *pInfo = (xnetportbackendinfo){xrtNetPortBackend(pPort),xrtNetPortName(pPort),xrtNetPortCapabilities(pPort)};
	}
	__xrtNetEngineUnlock(pEngine, &Mutation);
	if (!bValid) xrtSetErrorKind(bRange ? XERR_STATE : XERR_RANGE);
	return bValid;
}

/* Retiring is already held by the caller. Keep that guard across arbitrary
 * resident Drop, but never the lifecycle lock or ownership mutation scope. */
static void __xrtNetEngineDropExitContext(xnetengine* pEngine)
{
	xrtownershipscope Mutation = {0};
	if (!__xrtNetEngineLock(pEngine, &Mutation)) abort();
	ptr pData = pEngine->ExitData;
	const xnetengineworkerexitownershipv1* pPolicy = pEngine->ExitPolicy;
	pEngine->ExitData = NULL; pEngine->ExitPolicy = NULL;
	__xrtNetEngineUnlock(pEngine, &Mutation);
	if (pPolicy) pPolicy->Drop(pData, NULL);
}

/* 成对更新后续 TCP 连接和监听器的内核收发缓冲区默认值。 */
XRT_API bool xrtNetEngineSetTcpSocketBuffersV1(
	xnetengine* pEngine, uint32 iSendBytes, uint32 iReceiveBytes
)
{
	if ( (pEngine == NULL) || (iSendBytes > INT_MAX) || (iReceiveBytes > INT_MAX) ) {
		__xrtNetEngineError(XERR_ARGUMENT, XNET_ERROR_STREAM_CONFIG,
			"set-tcp-socket-buffers", "TCP socket buffer size must be between 0 and INT_MAX");
		return false;
	}
	xrtAtomic64Store(&pEngine->TcpSocketBuffers,
		((uint64)iSendBytes << 32) | iReceiveBytes, XMEMORY_RELEASE);
	return true;
}



XRT_API bool xrtNetEngineStart(xnetengine* pEngine)
{
	xrtownershipscope Mutation = {0};
	if (!pEngine) { __xrtErrorSetInvalidArgument(); return false; }
	if (!__xrtNetEngineLock(pEngine, &Mutation)) return false;
	xnetenginestate State = xrtNetEngineState(pEngine);
	if (!pEngine->CreatorOwned || pEngine->ResourcesRetired || pEngine->OwnershipClaim ||
		pEngine->OwnershipCleared || (State != XNET_ENGINE_STOPPED && State != XNET_ENGINE_RUNNING)) {
		__xrtNetEngineUnlock(pEngine, &Mutation);
		__xrtNetEngineError(XERR_STATE, XNET_ERROR_ENGINE_START,
			"start-engine", "network engine is changing state or claimed");
		return false;
	}
	if (State == XNET_ENGINE_RUNNING) { __xrtNetEngineUnlock(pEngine, &Mutation); return true; }
	pEngine->Joined = false;
	xrtAtomic32Store(&pEngine->State, XNET_ENGINE_STARTING, XMEMORY_RELEASE);
	__xrtNetEngineUnlock(pEngine, &Mutation);
	for (uint32 i = 0; i < pEngine->WorkerCount; ++i) {
		if (!__xrtNetEngineWorkerStart(&pEngine->Workers[i])) {
			xerror* pError = xrtTakeError();
			(void)__xrtNetEngineWorkersStop(pEngine, i);
			if (!__xrtNetEngineLock(pEngine, &Mutation)) abort();
			xrtAtomic32Store(&pEngine->State, XNET_ENGINE_STOPPED, XMEMORY_RELEASE);
			__xrtNetEngineUnlock(pEngine, &Mutation);
			__xrtNetEngineErrorRestore(pError, XNET_ERROR_ENGINE_START,
				"start-engine", "network worker start failed");
			return false;
		}
	}
	if (!__xrtNetEngineLock(pEngine, &Mutation)) abort();
	for (uint32 i = 0; i < pEngine->WorkerCount; ++i)
		xrtAtomic32Store(&pEngine->Workers[i].Submitters, 0, XMEMORY_RELEASE);
	xrtAtomic32Store(&pEngine->State, XNET_ENGINE_RUNNING, XMEMORY_RELEASE);
	__xrtNetEngineUnlock(pEngine, &Mutation);
	return true;
}



/* 停止全部 Worker，排空任务并关闭 Timer。 */
XRT_API bool xrtNetEngineStop(xnetengine* pEngine)
{
	xrtownershipscope Mutation = {0};
	if (!pEngine) { __xrtErrorSetInvalidArgument(); return false; }
	if (xrtNetEngineCurrent(pEngine)) {
		__xrtNetEngineError(XERR_STATE, XNET_ERROR_ENGINE_STOP,
			"stop-engine", "a network worker cannot stop its own engine"); return false;
	}
	if (!__xrtNetEngineLock(pEngine, &Mutation)) return false;
	xnetenginestate State = xrtNetEngineState(pEngine);
	if (!pEngine->CreatorOwned || pEngine->ResourcesRetired || pEngine->OwnershipClaim ||
		pEngine->OwnershipCleared || pEngine->Joining || pEngine->Retiring ||
		(State != XNET_ENGINE_STOPPED && State != XNET_ENGINE_RUNNING && State != XNET_ENGINE_STOPPING) ||
		xrtAtomic32Load(&pEngine->LiveObjects, XMEMORY_ACQUIRE)) {
		__xrtNetEngineUnlock(pEngine, &Mutation);
		__xrtNetEngineError(XERR_STATE, XNET_ERROR_ENGINE_STOP,
			"stop-engine", "network engine is changing state, claimed or has live objects");
		return false;
	}
	pEngine->Joining = true;
	xrtAtomic32Store(&pEngine->State, XNET_ENGINE_STOPPING, XMEMORY_RELEASE);
	__xrtNetEngineUnlock(pEngine, &Mutation);
	bool bResult = __xrtNetEngineWorkersStop(pEngine, pEngine->WorkerCount);
	if (!__xrtNetEngineLock(pEngine, &Mutation)) abort();
	xrtAtomic32Store(&pEngine->State, XNET_ENGINE_STOPPED, XMEMORY_RELEASE);
	pEngine->Joining = false; pEngine->Joined = bResult;
	__xrtNetEngineUnlock(pEngine, &Mutation);
	return bResult;
}



/* Progress a restartable stop without consuming the creator or exit context. */
XRT_API xnetretireresult xrtNetEngineTryStop(xnetengine* pEngine)
{
	if (!pEngine) return XNET_RETIRE_READY;
	xerror* pPrevious = __xrtErrorSwapOwned(NULL);
	xrtownershipscope Mutation = {0};
	if (!__xrtNetEngineLock(pEngine, &Mutation)) { xrtErrorFree(pPrevious); return XNET_RETIRE_ERROR; }
	xnetenginestate State = xrtNetEngineState(pEngine);
	bool bValid = pEngine->CreatorOwned && !pEngine->ResourcesRetired && !pEngine->OwnershipClaim &&
		!pEngine->OwnershipCleared && (State == XNET_ENGINE_RUNNING || State == XNET_ENGINE_STOPPED || State == XNET_ENGINE_STOPPING);
	if (!bValid) {
		__xrtNetEngineUnlock(pEngine, &Mutation); xrtErrorFree(pPrevious); __xrtErrorSetInvalidState(); return XNET_RETIRE_ERROR;
	}
	if (pEngine->Joining || pEngine->Retiring || xrtAtomic32Load(&pEngine->LiveObjects, XMEMORY_ACQUIRE)) {
		__xrtNetEngineUnlock(pEngine, &Mutation); xrtErrorFree(__xrtErrorSwapOwned(pPrevious)); return XNET_RETIRE_BUSY;
	}
	pEngine->Joining = true;
	xrtAtomic32Store(&pEngine->State, XNET_ENGINE_STOPPING, XMEMORY_RELEASE);
	__xrtNetEngineUnlock(pEngine, &Mutation);
	xnetretireresult Result = __xrtNetEngineWorkersRetire(pEngine, pEngine->WorkerCount, false, true);
	if (!__xrtNetEngineLock(pEngine, &Mutation)) abort();
	pEngine->Joining = false; pEngine->Joined = Result == XNET_RETIRE_READY;
	if (Result == XNET_RETIRE_READY) xrtAtomic32Store(&pEngine->State, XNET_ENGINE_STOPPED, XMEMORY_RELEASE);
	__xrtNetEngineUnlock(pEngine, &Mutation);
	if (Result != XNET_RETIRE_ERROR) xrtErrorFree(__xrtErrorSwapOwned(pPrevious)); else xrtErrorFree(pPrevious);
	return Result;
}

/* 创建者拥有权只在全部运行资源退休成功后消费。 */
static xnetretireresult __xrtNetEngineRetire(xnetengine* pEngine, bool bWait)
{
	if (!pEngine) return XNET_RETIRE_READY;
	xrtownershipscope Mutation = {0};
	if (!__xrtNetEngineLock(pEngine, &Mutation)) return XNET_RETIRE_ERROR;
	xnetenginestate State = xrtNetEngineState(pEngine);
	bool bWorker = xrtNetEngineCurrent(pEngine) != NULL;
	if (pEngine->OwnershipClaim && !pEngine->OwnershipCleared) {
		__xrtNetEngineUnlock(pEngine, &Mutation);
		if (bWorker) return XNET_RETIRE_BUSY;
		__xrtNetEngineError(XERR_STATE, XNET_ERROR_ENGINE_STOP,
			"destroy-engine", "network engine is claimed by an ownership plan");
		return XNET_RETIRE_ERROR;
	}
	if (!pEngine->CreatorOwned || (State != XNET_ENGINE_STOPPED &&
		State != XNET_ENGINE_RUNNING && State != XNET_ENGINE_STOPPING && State != XNET_ENGINE_DESTROYING)) {
		__xrtNetEngineUnlock(pEngine, &Mutation);
		__xrtNetEngineError(XERR_STATE, XNET_ERROR_ENGINE_STOP,
			"destroy-engine", "network engine is changing state or has no creator owner");
		return XNET_RETIRE_ERROR;
	}
	if (pEngine->Retiring || pEngine->Joining) {
		__xrtNetEngineUnlock(pEngine, &Mutation); return XNET_RETIRE_BUSY;
	}
	if (xrtAtomic32Load(&pEngine->LiveObjects, XMEMORY_ACQUIRE)) {
		__xrtNetEngineUnlock(pEngine, &Mutation);
		if (!bWait) return XNET_RETIRE_BUSY;
		__xrtNetEngineError(XERR_STATE, XNET_ERROR_ENGINE_STOP,
			"destroy-engine", "network engine still has live network objects");
		return XNET_RETIRE_ERROR;
	}
	xrtAtomic32Store(&pEngine->State, XNET_ENGINE_DESTROYING, XMEMORY_RELEASE);
	pEngine->Retiring = true;
	bool bRetired = pEngine->ResourcesRetired;
	__xrtNetEngineUnlock(pEngine, &Mutation);
	xnetretireresult Result = bRetired ? XNET_RETIRE_READY :
		__xrtNetEngineWorkersRetire(pEngine, pEngine->WorkerCount, bWait, true);
	if (Result == XNET_RETIRE_READY && !bRetired) __xrtNetEngineDropExitContext(pEngine);
	if (!__xrtNetEngineLock(pEngine, &Mutation)) abort();
	pEngine->Retiring = false;
	if (Result == XNET_RETIRE_READY) {
		pEngine->ResourcesRetired = true; pEngine->Joined = true;
		pEngine->CreatorOwned = false;
	} else if (bWait && !pEngine->OwnershipCleared) {
		xrtAtomic32Store(&pEngine->State, XNET_ENGINE_STOPPED, XMEMORY_RELEASE);
	}
	__xrtNetEngineUnlock(pEngine, &Mutation);
	if (Result == XNET_RETIRE_READY) __xrtNetEngineRelease(pEngine);
	return Result;
}



/* 停止并销毁 Engine；活动高层对象会阻止该操作。 */
XRT_API bool xrtNetEngineDestroy(xnetengine* pEngine)
{
	if ( (pEngine != NULL) && (xrtNetEngineCurrent(pEngine) != NULL) ) {
		__xrtNetEngineError(XERR_STATE, XNET_ERROR_ENGINE_STOP,
			"destroy-engine", "a network worker cannot destroy its own engine");
		return false;
	}
	return __xrtNetEngineRetire(pEngine, true) == XNET_RETIRE_READY;
}



/* BUSY 是无错误的真实等待状态，不提前释放创建者拥有权。 */
XRT_API xnetretireresult xrtNetEngineTryDestroy(xnetengine* pEngine)
{
	xerror* pPrevious = __xrtErrorSwapOwned(NULL);
	xnetretireresult Result = __xrtNetEngineRetire(pEngine, false);

	if ( Result != XNET_RETIRE_ERROR ) {
		xrtErrorFree(__xrtErrorSwapOwned(pPrevious));
	} else {
		xrtErrorFree(pPrevious);
	}
	return Result;
}



/* 返回当前生命周期状态。 */
XRT_API xnetenginestate xrtNetEngineState(const xnetengine* pEngine)
{
	if ( pEngine == NULL ) {
		return XNET_ENGINE_DESTROYING;
	}
	return (xnetenginestate)xrtAtomic32Load(
		&pEngine->State,
		XMEMORY_ACQUIRE
	);
}



/* 返回 Engine 固定的 Worker 数量。 */
XRT_API uint32 xrtNetEngineWorkerCount(const xnetengine* pEngine)
{
	return pEngine != NULL ? pEngine->WorkerCount : 0;
}



/* 返回借用的指定 Worker。 */
XRT_API xnetworker* xrtNetEngineWorker(
	xnetengine* pEngine,
	uint32 iIndex
)
{
	if ( (pEngine == NULL) || (iIndex >= pEngine->WorkerCount) ) {
		__xrtErrorSetRange();
		return NULL;
	}
	return &pEngine->Workers[iIndex];
}



/* 返回当前线程所属的 Worker。 */
XRT_API xnetworker* xrtNetEngineCurrent(xnetengine* pEngine)
{
	uint64 iThreadId;

	if ( pEngine == NULL ) {
		return NULL;
	}
	iThreadId = xrtThreadCurrentId();
	for ( uint32 i = 0; i < pEngine->WorkerCount; i++ ) {
		xnetworker* pWorker = &pEngine->Workers[i];

		if ( (iThreadId != 0) && (iThreadId == xrtAtomic64Load(
			&pWorker->ThreadId,
			XMEMORY_ACQUIRE
		)) ) {
			return pWorker;
		}
	}
	return NULL;
}



/* 返回 Worker 所属的借用 Engine。 */
XRT_API xnetengine* xrtNetWorkerEngine(const xnetworker* pWorker)
{
	return pWorker != NULL ? pWorker->Engine : NULL;
}



/* 返回 Worker 在 Engine 内的稳定索引。 */
XRT_API uint32 xrtNetWorkerIndex(const xnetworker* pWorker)
{
	if ( pWorker == NULL ) {
		__xrtErrorSetInvalidArgument();
		return UINT32_MAX;
	}
	return pWorker->Index;
}



/* 判断调用线程是否正是指定 Worker。 */
XRT_API bool xrtNetWorkerIsCurrent(const xnetworker* pWorker)
{
	uint64 iThreadId;

	if ( pWorker == NULL ) {
		return false;
	}
	iThreadId = xrtAtomic64Load(&pWorker->ThreadId, XMEMORY_ACQUIRE);
	return (iThreadId != 0) && (iThreadId == xrtThreadCurrentId());
}



/* Internal transport borrow. Unlike the public capability boundary below,
 * this pointer is consumed immediately by code in the same XRT product. */
xnetport* __xrtNetWorkerPortBorrow(xnetworker* pWorker)
{
	if ( (pWorker == NULL) ||
		 (xrtAtomic32Load(&pWorker->Running, XMEMORY_ACQUIRE) == 0) ) {
		__xrtNetEngineError(
			XERR_STATE,
			XNET_ERROR_ENGINE_POST,
			"worker-port",
			"network worker is not running"
		);
		return NULL;
	}
	return pWorker->Port;
}



/* 返回运行期间借用的 Worker 端口。 */
XRT_API xnetport* xrtNetWorkerPort(xnetworker* pWorker)
{
	xnetport* pPort = __xrtNetWorkerPortBorrow(pWorker);
	if (!pPort) return NULL;
	xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) return NULL;
	pWorker->OwnershipPortExposed = true;
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	return pPort;
}



/* 返回仅能由所属 Worker 线程操作的共享自适应缓冲池。 */
XRT_API xnetbufpool* xrtNetWorkerBufPool(xnetworker* pWorker)
{
	if ( pWorker == NULL ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( !xrtNetWorkerIsCurrent(pWorker) ||
		 (pWorker->BufferPool == NULL) ) {
		__xrtNetEngineError(
			XERR_STATE,
			XNET_ERROR_ENGINE_POST,
			"worker-buffer-pool",
			"network worker buffer pool is only available on its worker"
		);
		return NULL;
	}
	return pWorker->BufferPool;
}



/* 分配跨协议共享的端口操作 ID，避免同一端口上的活动 ID 冲突。 */
XRT_API uint64 xrtNetWorkerOperationId(xnetworker* pWorker)
{
	if ( pWorker == NULL ) {
		__xrtErrorSetInvalidArgument();
		return 0;
	}
	for ( uint32 i = 0; i < 2u; i++ ) {
		uint64 Id = xrtAtomic64FetchAdd(
			&pWorker->Engine->NextOperation,
			1,
			XMEMORY_RELAXED
		) + 1u;

		if ( Id != 0 ) {
			return Id;
		}
	}
	__xrtNetEngineError(
		XERR_INTERNAL,
		XNET_ERROR_ENGINE_POST,
		"allocate-operation-id",
		"network operation identity space is exhausted"
	);
	return 0;
}



/* 有限重试端口唤醒；命令已经入队时失败只影响调度延迟。 */
static void __xrtNetEngineWake(xnetworker* pWorker)
{
	bool bFailed = false;

	for ( uint32 i = 0; i < XRT_NET_ENGINE_WAKE_RETRIES; i++ ) {
		if ( xrtNetPortWake(pWorker->Port) ) {
			if ( bFailed ) {
				xrtClearError();
			}
			return;
		}
		bFailed = true;
		if ( (i + 1u) < XRT_NET_ENGINE_WAKE_RETRIES ) {
			xrtThreadYield();
		}
	}
	__xrtNetEngineStatError(&pWorker->Stats.WakeErrors, 1);
	xrtClearError();
}



/* 把一个已构造命令提交到 Worker 的有界队列。 */
static bool __xrtNetEngineCommandPush(
	xnetworker* pWorker,
	__xrt_net_engine_command* pCommand,
	xneterror Code,
	cstr sOperation
)
{
	xqueueresult Result;

	(void)xrtAtomic32FetchAdd(
		&pWorker->CommandPending,
		1,
		XMEMORY_ACQ_REL
	);
	Result = xrtMPSCQueueTryPush(
		&pWorker->Commands,
		pCommand
	);

	if ( Result == XQUEUE_OK ) {
		__xrtNetEngineWake(pWorker);
		return true;
	}
	(void)xrtAtomic32FetchSub(
		&pWorker->CommandPending,
		1,
		XMEMORY_ACQ_REL
	);
	__xrtNetEngineCommandRecycle(pWorker, pCommand);
	if ( Result == XQUEUE_FULL ) {
		__xrtNetEngineError(
			XERR_AGAIN,
			Code,
			sOperation,
			"network worker command queue is full"
		);
	} else if ( Result == XQUEUE_CLOSED ) {
		__xrtNetEngineError(
			XERR_CLOSED,
			Code,
			sOperation,
			"network worker command queue is closed"
		);
	} else {
		__xrtNetEngineError(
			XERR_INTERNAL,
			Code,
			sOperation,
			"network worker command queue rejected the command"
		);
	}
	return false;
}



/* 有界投递任务；受理后必在亲和 Worker 上执行一次。 */
static bool __xrtNetEnginePost(
	xnetengine* pEngine,
	uint64 iAffinity,
	xnettaskproc pProc,
	ptr pData,
	const xnettaskownershipv1* pPolicy,
	bool bRuntime
)
{
	xnetworker* pWorker;
	__xrt_net_engine_command* pCommand;

	if ( (pEngine == NULL) || (pProc == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	pWorker = &pEngine->Workers[iAffinity % pEngine->WorkerCount];
	if ( !__xrtNetEngineSubmitEnter(pWorker) ) {
		__xrtNetEngineStatError(&pWorker->Stats.PostsRejected, 1);
		__xrtNetEngineError(
			XERR_CLOSED,
			XNET_ERROR_ENGINE_POST,
			"post-engine",
			"network engine is not running"
		);
		return false;
	}
	pCommand = __xrtNetEngineCommandAlloc(pWorker);
	if ( pCommand == NULL ) {
		__xrtNetEngineSubmitLeave(pWorker);
		__xrtNetEngineStatError(&pWorker->Stats.PostsRejected, 1);
		return false;
	}
	pCommand->Type = bRuntime ? XRT_NET_ENGINE_COMMAND_RUNTIME_TASK : XRT_NET_ENGINE_COMMAND_TASK;
	pCommand->Task = pProc;
	pCommand->Data = pData;
	pCommand->OwnershipPolicy = pPolicy;
	if ( !__xrtNetEngineCommandPush(
		pWorker,
		pCommand,
		XNET_ERROR_ENGINE_POST,
		"post-engine"
	) ) {
		__xrtNetEngineSubmitLeave(pWorker);
		__xrtNetEngineStatError(&pWorker->Stats.PostsRejected, 1);
		return false;
	}
	__xrtNetEngineSubmitLeave(pWorker);
	__xrtNetEngineStatAdd(&pWorker->Stats.PostsAccepted, 1);
	return true;
}

XRT_API bool xrtNetEnginePost(xnetengine* pEngine, uint64 iAffinity,
	xnettaskproc pProc, ptr pData)
{
	return __xrtNetEnginePost(pEngine, iAffinity, pProc, pData, NULL, false);
}
XRT_API bool xrtNetEnginePostOwnedV1(xnetengine* pEngine, uint64 iAffinity,
	ptr pData, const xnettaskownershipv1* pPolicy)
{
	if (!pData || !pPolicy || pPolicy->size != sizeof(*pPolicy) || !pPolicy->Task ||
		!pPolicy->Drop || !pPolicy->Ops || !pPolicy->Ops->Count || !pPolicy->Ops->Trace) {
		__xrtErrorSetInvalidArgument(); return false;
	}
	return __xrtNetEnginePost(pEngine, iAffinity, pPolicy->Task, pData, pPolicy, false);
}

bool __xrtNetEnginePostRuntime(xnetengine* pEngine, uint64 iAffinity,
	xnettaskproc pProc, ptr pData)
{
	return __xrtNetEnginePost(pEngine, iAffinity, pProc, pData, NULL, true);
}



/* 投递一个不受公开命令容量和分配器影响的内部生命周期命令。 */
bool __xrtNetEnginePostInternal(
	xnetworker* pWorker,
	__xrt_net_engine_internal* pCommand,
	xnettaskproc pProc,
	ptr pData
)
{
	ptr pHead;
	bool bCurrent;
	bool bEntered = false;

	if ( (pWorker == NULL) || (pCommand == NULL) || (pProc == NULL) ) {
		return false;
	}
	bCurrent = xrtNetWorkerIsCurrent(pWorker);
	if ( !bCurrent ) {
		bEntered = __xrtNetEngineSubmitGateEnter(pWorker);
		if ( !bEntered ) {
			return false;
		}
	}
	if ( (xrtAtomic32Load(
		&pWorker->Running,
		XMEMORY_ACQUIRE
	 ) == 0) || (xrtAtomic32Load(
		&pWorker->ShutdownPhase,
		XMEMORY_ACQUIRE
	 ) == XRT_NET_ENGINE_SHUTDOWN_SEALED) ) {
		if ( bEntered ) {
			__xrtNetEngineSubmitLeave(pWorker);
		}
		return false;
	}
	pHead = xrtAtomicPtrLoad(
		&pWorker->InternalCommands,
		XMEMORY_ACQUIRE
	);

	pCommand->Task = pProc;
	pCommand->Data = pData;
	(void)xrtAtomic32FetchAdd(
		&pWorker->InternalPending,
		1,
		XMEMORY_ACQ_REL
	);
	for ( ;; ) {
		ptr pExpected = pHead;

		pCommand->Next = (__xrt_net_engine_internal*)pHead;
		if ( xrtAtomicPtrCompareExchange(
			&pWorker->InternalCommands,
			&pExpected,
			pCommand,
			XMEMORY_ACQ_REL,
			XMEMORY_ACQUIRE
		) ) {
			break;
		}
		pHead = pExpected;
	}
	__xrtNetEngineWake(pWorker);
	if ( bEntered ) {
		__xrtNetEngineSubmitLeave(pWorker);
	}
	return true;
}



/* 执行公开嵌入式 Post，并在进入用户过程前允许下一次投递。 */
static void __xrtNetPostTask(xnetworker* pWorker, ptr pData)
{
	xrt_net_post_impl* pImpl = (xrt_net_post_impl*)pData;
	xnettaskproc pTask = pImpl->Task;
	ptr pTaskData = pImpl->Data;

	pImpl->Task = NULL;
	pImpl->Data = NULL;
	xrtAtomic32Store(&pImpl->Pending, 0, XMEMORY_RELEASE);
	__xrtNetEngineStatAdd(&pWorker->Stats.PostsExecuted, 1);
	pTask(pWorker, pTaskData);
}



/* 初始化一个调用方持有的嵌入式 Post。 */
XRT_API bool xrtNetPostInit(xnetpost* pPost)
{
	xrt_net_post_impl* pImpl;

	if ( !__xrtRangeValid(pPost, sizeof(*pPost)) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	memset(pPost, 0, sizeof(*pPost));
	pImpl = __xrtNetPostImpl(pPost);
	xrtAtomic32Init(&pImpl->Pending, 0);
	pImpl->Magic = XRT_NET_POST_MAGIC;
	return true;
}



/* 返回嵌入式 Post 的排队状态。 */
XRT_API bool xrtNetPostPending(const xnetpost* pPost)
{
	const xrt_net_post_impl* pImpl;

	if ( !__xrtRangeValid(pPost, sizeof(*pPost)) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	pImpl = (const xrt_net_post_impl*)pPost;
	if ( pImpl->Magic != XRT_NET_POST_MAGIC ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	return xrtAtomic32Load(
		&pImpl->Pending,
		XMEMORY_ACQUIRE
	) != 0;
}



/* 无分配地把调用方嵌入节点投递到指定 Worker。 */
XRT_API bool xrtNetPost(
	xnetworker* pWorker,
	xnetpost* pPost,
	xnettaskproc pProc,
	ptr pData
)
{
	xrt_net_post_impl* pImpl;
	uint32 iExpected = 0;
	bool bCurrent;
	bool bEntered = false;

	if ( (pWorker == NULL) ||
		!__xrtRangeValid(pPost, sizeof(*pPost)) ||
		(pProc == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	pImpl = __xrtNetPostImpl(pPost);
	bCurrent = xrtNetWorkerIsCurrent(pWorker);
	if ( pImpl->Magic != XRT_NET_POST_MAGIC ) {
		__xrtNetEngineStatError(&pWorker->Stats.PostsRejected, 1);
		__xrtErrorSetInvalidState();
		return false;
	}
	if ( xrtAtomic32Load(
		&pWorker->Running,
		XMEMORY_ACQUIRE
	) == 0 ) {
		__xrtNetEngineStatError(&pWorker->Stats.PostsRejected, 1);
		__xrtNetEngineError(
			XERR_CLOSED,
			XNET_ERROR_ENGINE_POST,
			"post-worker",
			"network worker is not running"
		);
		return false;
	}
	if ( !bCurrent ) {
		bEntered = __xrtNetEngineSubmitEnter(pWorker);
		if ( !bEntered ) {
			__xrtNetEngineStatError(&pWorker->Stats.PostsRejected, 1);
			__xrtNetEngineError(
				XERR_CLOSED,
				XNET_ERROR_ENGINE_POST,
				"post-worker",
				"network worker is not accepting posts"
			);
			return false;
		}
	}
	if ( !xrtAtomic32CompareExchange(
		&pImpl->Pending,
		&iExpected,
		1,
		XMEMORY_ACQ_REL,
		XMEMORY_ACQUIRE
	) ) {
		if ( bEntered ) {
			__xrtNetEngineSubmitLeave(pWorker);
		}
		__xrtNetEngineStatError(&pWorker->Stats.PostsRejected, 1);
		__xrtNetEngineError(
			XERR_STATE,
			XNET_ERROR_ENGINE_POST,
			"post-worker",
			"embedded network Post is already pending"
		);
		return false;
	}
	pImpl->Task = pProc;
	pImpl->Data = pData;
	if ( !__xrtNetEnginePostInternal(
		pWorker,
		&pImpl->Internal,
		__xrtNetPostTask,
		pImpl
	) ) {
		pImpl->Task = NULL;
		pImpl->Data = NULL;
		xrtAtomic32Store(&pImpl->Pending, 0, XMEMORY_RELEASE);
		if ( bEntered ) {
			__xrtNetEngineSubmitLeave(pWorker);
		}
		__xrtNetEngineStatError(&pWorker->Stats.PostsRejected, 1);
		__xrtNetEngineError(
			XERR_CLOSED,
			XNET_ERROR_ENGINE_POST,
			"post-worker",
			"network worker shutdown is sealed"
		);
		return false;
	}
	if ( bEntered ) {
		__xrtNetEngineSubmitLeave(pWorker);
	}
	__xrtNetEngineStatAdd(&pWorker->Stats.PostsAccepted, 1);
	return true;
}



/* 按单调截止时间调度一个具有唯一终态的 Timer。 */
static uint64 __xrtNetEngineScheduleImpl(
	xnetengine* pEngine,
	uint64 iAffinity,
	double iDeadline,
	uint32 iPeriodMs,
	xnettimerproc pProc,
	ptr pData,
	const xnettimerownershipv1* pPolicy
)
{
	xnetworker* pWorker;
	__xrt_net_engine_timer* pTimer;
	__xrt_net_engine_command* pCommand;
	uint64 Id;
	bool bCurrent;

	/* Every timer must have a finite, ordered deadline before admission. */
	if ( !__xrtWaitValid(iDeadline) ) {
		return 0;
	}
	if ( (pEngine == NULL) || (pProc == NULL) ||
		 (iDeadline == INFINITY) ) {
		__xrtErrorSetInvalidArgument();
		return 0;
	}
	pWorker = &pEngine->Workers[iAffinity % pEngine->WorkerCount];
	if ( !__xrtNetEngineSubmitEnter(pWorker) ) {
		__xrtNetEngineStatError(&pWorker->Stats.TimersRejected, 1);
		__xrtNetEngineError(
			XERR_CLOSED,
			XNET_ERROR_ENGINE_TIMER,
			"schedule-timer",
			"network engine is not running"
		);
		return 0;
	}
	if ( !__xrtNetEngineTimerReserve(pWorker) ) {
		__xrtNetEngineSubmitLeave(pWorker);
		__xrtNetEngineStatError(&pWorker->Stats.TimersRejected, 1);
		__xrtNetEngineError(
			XERR_AGAIN,
			XNET_ERROR_ENGINE_TIMER,
			"schedule-timer",
			"network worker timer limit reached"
		);
		return 0;
	}
	pTimer = __xrtNetEngineTimerAlloc(pWorker);
	if ( pTimer == NULL ) {
		(void)xrtAtomic32FetchSub(
			&pWorker->TimerReserved,
			1,
			XMEMORY_ACQ_REL
		);
		__xrtNetEngineSubmitLeave(pWorker);
		__xrtNetEngineStatError(&pWorker->Stats.TimersRejected, 1);
		return 0;
	}
	Id = __xrtNetEngineTimerId(pWorker);
	if ( Id == 0 ) {
		__xrtNetEngineTimerRecycle(pWorker, pTimer);
		(void)xrtAtomic32FetchSub(
			&pWorker->TimerReserved,
			1,
			XMEMORY_ACQ_REL
		);
		__xrtNetEngineSubmitLeave(pWorker);
		__xrtNetEngineStatError(&pWorker->Stats.TimersRejected, 1);
		__xrtNetEngineError(
			XERR_RANGE,
			XNET_ERROR_ENGINE_TIMER,
			"schedule-timer",
			"network timer identifier space exhausted"
		);
		return 0;
	}
	memset(pTimer, 0, sizeof(*pTimer));
	pTimer->Id = Id;
	pTimer->Deadline = iDeadline;
	pTimer->PeriodMs = iPeriodMs;
	pTimer->Proc = pProc;
	pTimer->Data = pData;
	pTimer->OwnershipPolicy = pPolicy;
	pTimer->HeapIndex = UINT32_MAX;

	/*
		所属 Worker 可直接入堆，避免同一回调内完成后仍需分配
		取消命令。先确保容量，保证成功返回前不会内联失败回调。
	*/
	bCurrent = xrtNetWorkerIsCurrent(pWorker);
	if ( bCurrent ) {
		if ( !__xrtNetEngineTimerEnsure(
			pWorker,
			pWorker->Timers.Count + 1u
		) ) {
			__xrtNetEngineTimerRecycle(pWorker, pTimer);
			(void)xrtAtomic32FetchSub(
				&pWorker->TimerReserved,
				1,
				XMEMORY_ACQ_REL
			);
			__xrtNetEngineSubmitLeave(pWorker);
			__xrtNetEngineStatError(
				&pWorker->Stats.TimersRejected,
				1
			);
			return 0;
		}
		__xrtNetEngineTimerInsert(pWorker, pTimer);
		__xrtNetEngineSubmitLeave(pWorker);
		__xrtNetEngineStatAdd(
			&pWorker->Stats.TimersAccepted,
			1
		);
		return Id;
	}

	pCommand = __xrtNetEngineCommandAlloc(pWorker);
	if ( pCommand == NULL ) {
		__xrtNetEngineTimerRecycle(pWorker, pTimer);
		(void)xrtAtomic32FetchSub(
			&pWorker->TimerReserved,
			1,
			XMEMORY_ACQ_REL
		);
		__xrtNetEngineSubmitLeave(pWorker);
		__xrtNetEngineStatError(&pWorker->Stats.TimersRejected, 1);
		return 0;
	}
	pCommand->Type = XRT_NET_ENGINE_COMMAND_TIMER_ADD;
	pCommand->Timer = pTimer;
	if ( !__xrtNetEngineCommandPush(
		pWorker,
		pCommand,
		XNET_ERROR_ENGINE_TIMER,
		"schedule-timer"
	) ) {
		__xrtNetEngineTimerRecycle(pWorker, pTimer);
		(void)xrtAtomic32FetchSub(
			&pWorker->TimerReserved,
			1,
			XMEMORY_ACQ_REL
		);
		__xrtNetEngineSubmitLeave(pWorker);
		__xrtNetEngineStatError(&pWorker->Stats.TimersRejected, 1);
		return 0;
	}
	__xrtNetEngineSubmitLeave(pWorker);
	__xrtNetEngineStatAdd(&pWorker->Stats.TimersAccepted, 1);
	return Id;
}

XRT_API uint64 __xrtNetEngineSchedule(xnetengine* pEngine, uint64 iAffinity,
	double iDeadline, xnettimerproc pProc, ptr pData)
{
	return __xrtNetEngineScheduleImpl(pEngine, iAffinity, iDeadline, 0, pProc, pData, NULL);
}
XRT_API uint64 __xrtNetEngineScheduleOwnedV1(xnetengine* pEngine, uint64 iAffinity,
	double iDeadline, ptr pData, const xnettimerownershipv1* pPolicy)
{
	if (!pData || !pPolicy || pPolicy->size != sizeof(*pPolicy) || !pPolicy->Proc ||
		!pPolicy->Drop || !pPolicy->Ops || !pPolicy->Ops->Count || !pPolicy->Ops->Trace) {
		__xrtErrorSetInvalidArgument();
		return 0;
	}
	return __xrtNetEngineScheduleImpl(pEngine, iAffinity, iDeadline, 0, pPolicy->Proc, pData, pPolicy);
}



/* 按相对毫秒数调度 Timer。 */
XRT_API uint64 xrtNetEngineAfter(
	xnetengine* pEngine,
	uint64 iAffinity,
	int64 iTimeout,
	xnettimerproc pProc,
	ptr pData
)
{
	double iDeadline = __xrtWaitAfter(iTimeout);

	/* Conversion already supplied the timeout or clock diagnostic. */
	if ( isnan(iDeadline) ) {
		return 0;
	}
	return __xrtNetEngineSchedule(pEngine, iAffinity, iDeadline, pProc, pData);
}



/* 周期 Timer 在触发之间保留额度，直到取消或 Engine 停止。 */
XRT_API uint64 xrtNetEngineEvery(
	xnetengine* pEngine,
	uint64 iAffinity,
	int64 iPeriod,
	xnettimerproc pProc,
	ptr pData
)
{
	if ( (iPeriod <= 0) || (iPeriod > UINT32_MAX) ) {
		__xrtErrorSetInvalidArgument();
		return 0;
	}
	double iDeadline = __xrtWaitAfter(iPeriod);
	if ( isnan(iDeadline) ) {
		return 0;
	}
	return __xrtNetEngineScheduleImpl(pEngine, iAffinity, iDeadline,
		(uint32)iPeriod, pProc, pData, NULL);
}



/* 异步请求目标 Worker 取消 Timer。 */
XRT_API bool xrtNetEngineTimerCancel(xnetengine* pEngine, uint64 Id)
{
	xnetworker* pWorker;
	__xrt_net_engine_command* pCommand;
	uint32 iWorker;

	if ( (pEngine == NULL) || (Id == 0) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	iWorker = (uint32)((Id - 1u) % pEngine->WorkerCount);
	pWorker = &pEngine->Workers[iWorker];
	if ( !__xrtNetEngineSubmitEnter(pWorker) ) {
		__xrtNetEngineError(
			XERR_CLOSED,
			XNET_ERROR_ENGINE_TIMER,
			"cancel-timer",
			"network engine is not running"
		);
		return false;
	}
	pCommand = __xrtNetEngineCommandAlloc(pWorker);
	if ( pCommand == NULL ) {
		__xrtNetEngineSubmitLeave(pWorker);
		return false;
	}
	pCommand->Type = XRT_NET_ENGINE_COMMAND_TIMER_CANCEL;
	pCommand->TimerId = Id;
	{
		bool bResult = __xrtNetEngineCommandPush(
			pWorker,
			pCommand,
			XNET_ERROR_ENGINE_TIMER,
			"cancel-timer"
		);

		__xrtNetEngineSubmitLeave(pWorker);
		return bResult;
	}
}



/* 在所属 Worker 上无分配地立即移除已经入堆的 Timer。 */
XRT_API bool xrtNetEngineTimerCancelCurrent(
	xnetengine* pEngine,
	uint64 Id
)
{
	xnetworker* pWorker;
	__xrt_net_engine_timer* pTimer;
	uint32 iWorker;

	if ( (pEngine == NULL) || (Id == 0) ||
		(pEngine->WorkerCount == 0) ) {
		return false;
	}
	iWorker = (uint32)((Id - 1u) %
		pEngine->WorkerCount);
	pWorker = &pEngine->Workers[iWorker];
	if ( !xrtNetWorkerIsCurrent(pWorker) ) {
		return false;
	}
	pTimer = __xrtNetEngineTimerFind(pWorker, Id);
	if ( pTimer == NULL ) {
		return false;
	}
	pTimer = __xrtNetEngineTimerRemove(
		pWorker,
		pTimer->HeapIndex
	);
	__xrtNetEngineTimerFinish(
		pWorker,
		pTimer,
		XNET_RESULT_CANCELLED
	);
	return true;
}



/*
	优先从所属 Worker 无分配地终结生命周期 Timer，
	跨线程或尚未入堆时仍使用有序的公开取消命令。
*/
bool __xrtNetEngineTimerCancelLifecycle(
	xnetengine* pEngine,
	uint64 Id
)
{
	if ( xrtNetEngineTimerCancelCurrent(pEngine, Id) ) {
		return true;
	}
	return xrtNetEngineTimerCancel(pEngine, Id);
}



/* 读取一个 Worker 的统计快照。 */
XRT_API bool xrtNetWorkerStats(
	const xnetworker* pWorker,
	xnetworkerstats* pStats
)
{
	if ( (pWorker == NULL) || (pStats == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	memset(pStats, 0, sizeof(*pStats));
	pStats->PostsAccepted =
		__xrtNetEngineStatLoad(&pWorker->Stats.PostsAccepted);
	pStats->PostsRejected =
		__xrtNetEngineStatLoad(&pWorker->Stats.PostsRejected);
	pStats->PostsExecuted =
		__xrtNetEngineStatLoad(&pWorker->Stats.PostsExecuted);
	pStats->TimersAccepted =
		__xrtNetEngineStatLoad(&pWorker->Stats.TimersAccepted);
	pStats->TimersRejected =
		__xrtNetEngineStatLoad(&pWorker->Stats.TimersRejected);
	pStats->TimersFired =
		__xrtNetEngineStatLoad(&pWorker->Stats.TimersFired);
	pStats->TimersCancelled =
		__xrtNetEngineStatLoad(&pWorker->Stats.TimersCancelled);
	pStats->TimersClosed =
		__xrtNetEngineStatLoad(&pWorker->Stats.TimersClosed);
	pStats->TimerErrors =
		__xrtNetEngineStatLoad(&pWorker->Stats.TimerErrors);
	pStats->Events = __xrtNetEngineStatLoad(&pWorker->Stats.Events);
	pStats->WaitErrors =
		__xrtNetEngineStatLoad(&pWorker->Stats.WaitErrors);
	pStats->WakeErrors =
		__xrtNetEngineStatLoad(&pWorker->Stats.WakeErrors);
	pStats->ShutdownStalls =
		__xrtNetEngineStatLoad(&pWorker->Stats.ShutdownStalls);
	pStats->LastWaitError = (xneterror)xrtAtomic32Load(
		&pWorker->Stats.LastWaitError,
		XMEMORY_ACQUIRE
	);
	pStats->LastWaitSystemCode = (int32)xrtAtomic32Load(
		&pWorker->Stats.LastWaitSystemCode,
		XMEMORY_ACQUIRE
	);
	pStats->NodeCacheHits =
		__xrtNetEngineStatLoad(&pWorker->Stats.NodeCacheHits);
	pStats->NodeCacheMisses =
		__xrtNetEngineStatLoad(&pWorker->Stats.NodeCacheMisses);
	pStats->PendingCommands = xrtAtomic32Load(
		&pWorker->CommandPending,
		XMEMORY_ACQUIRE
	);
	pStats->PendingCommands += xrtAtomic32Load(
		&pWorker->InternalPending,
		XMEMORY_ACQUIRE
	);
	pStats->ActiveTimers = xrtAtomic32Load(
		&pWorker->TimerReserved,
		XMEMORY_ACQUIRE
	);
	pStats->NodeCachedBytes = (size_t)xrtAtomic64Load(
		&pWorker->NodeCachedBytes,
		XMEMORY_RELAXED
	);
	return true;
}



/* 聚合全部 Worker 的统计快照。 */
XRT_API bool xrtNetEngineStats(
	const xnetengine* pEngine,
	xnetenginestats* pStats
)
{
	if ( (pEngine == NULL) || (pStats == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	memset(pStats, 0, sizeof(*pStats));
	pStats->State = xrtNetEngineState(pEngine);
	pStats->Workers = pEngine->WorkerCount;
	for ( uint32 i = 0; i < pEngine->WorkerCount; i++ ) {
		xnetworkerstats WorkerStats;

		(void)xrtNetWorkerStats(&pEngine->Workers[i], &WorkerStats);
		pStats->PostsAccepted += WorkerStats.PostsAccepted;
		pStats->PostsRejected += WorkerStats.PostsRejected;
		pStats->PostsExecuted += WorkerStats.PostsExecuted;
		pStats->TimersAccepted += WorkerStats.TimersAccepted;
		pStats->TimersRejected += WorkerStats.TimersRejected;
		pStats->TimersFired += WorkerStats.TimersFired;
		pStats->TimersCancelled += WorkerStats.TimersCancelled;
		pStats->TimersClosed += WorkerStats.TimersClosed;
		pStats->TimerErrors += WorkerStats.TimerErrors;
		pStats->Events += WorkerStats.Events;
		pStats->WaitErrors += WorkerStats.WaitErrors;
		pStats->WakeErrors += WorkerStats.WakeErrors;
		pStats->ShutdownStalls += WorkerStats.ShutdownStalls;
		pStats->NodeCacheHits += WorkerStats.NodeCacheHits;
		pStats->NodeCacheMisses += WorkerStats.NodeCacheMisses;
		pStats->PendingCommands += WorkerStats.PendingCommands;
		pStats->ActiveTimers += WorkerStats.ActiveTimers;
		pStats->NodeCachedBytes += WorkerStats.NodeCachedBytes;
	}
	pStats->LiveObjects = (size_t)xrtAtomic32Load(
		&pEngine->LiveObjects,
		XMEMORY_ACQUIRE
	);
	return true;
}



/* 为扩展组合对象占用一个正在运行的 Engine 生命周期。 */
XRT_API bool xrtNetEnginePin(xnetengine* pEngine)
{
	return __xrtNetEngineObjectHold(pEngine);
}



/* 安全释放一份由公开 Pin 取得的 Engine 生命周期占用。 */
XRT_API bool xrtNetEngineUnpin(xnetengine* pEngine)
{
	if (!pEngine) { __xrtErrorSetInvalidArgument(); return false; }
	xrtownershipscope Mutation = {0};
	if (!__xrtNetEngineLock(pEngine, &Mutation)) return false;
	uint32 iObjects = xrtAtomic32Load(&pEngine->LiveObjects, XMEMORY_ACQUIRE);
	if (!iObjects) {
		__xrtNetEngineUnlock(pEngine, &Mutation);
		__xrtErrorSetInvalidState(); return false;
	}
	xrtAtomic32Store(&pEngine->LiveObjects, iObjects - 1u, XMEMORY_RELEASE);
	/* Live object admission cannot outlive the creator's operational duty. */
	__xrtNetEngineRelease(pEngine);
	__xrtNetEngineUnlock(pEngine, &Mutation);
	return true;
}



/* 高层网络对象占用 Engine 生命周期。 */
bool __xrtNetEngineObjectHold(xnetengine* pEngine)
{
	if (!pEngine) return false;
	xrtownershipscope Mutation = {0};
	if (!__xrtNetEngineLock(pEngine, &Mutation)) return false;
	if (xrtNetEngineState(pEngine) != XNET_ENGINE_RUNNING ||
		pEngine->OwnershipClaim || pEngine->OwnershipCleared) {
		__xrtNetEngineUnlock(pEngine, &Mutation);
		__xrtNetEngineError(XERR_CLOSED, XNET_ERROR_ENGINE_POST,
			"hold-engine", "network engine is not accepting object owners"); return false;
	}
	uint32 iObjects = xrtAtomic32Load(&pEngine->LiveObjects, XMEMORY_ACQUIRE);
	if (iObjects == UINT32_MAX || xrtRefRetain(&pEngine->RefCount) < 0) {
		__xrtNetEngineUnlock(pEngine, &Mutation);
		__xrtErrorSetSizeOverflow(); return false;
	}
	xrtAtomic32Store(&pEngine->LiveObjects, iObjects + 1u, XMEMORY_RELEASE);
	__xrtNetEngineUnlock(pEngine, &Mutation);
	return true;
}



/* 释放高层网络对象对 Engine 的生命周期占用。 */
void __xrtNetEngineObjectRelease(xnetengine* pEngine)
{
	if (pEngine && !xrtNetEngineUnpin(pEngine)) abort();
}

static bool __xrtNetRuntimePolicyShape(const xnetruntimeownershipv1* pPolicy)
{
	return pPolicy && pPolicy->size == sizeof(*pPolicy) && pPolicy->Release &&
		pPolicy->Ops && pPolicy->Ops->Count && pPolicy->Ops->Trace &&
		(!pPolicy->OwnedTimerCount || pPolicy->OwnedTimers);
}

bool __xrtNetEngineRuntimeAdopt(xnetengine* pEngine,
	__xrt_net_engine_runtime* pSlot, ptr pData, const xnetruntimeownershipv1* pPolicy)
{
	if (!pEngine || !pSlot || !pData || !__xrtNetRuntimePolicyShape(pPolicy)) {
		__xrtErrorSetInvalidArgument(); return false;
	}
	xrtownershipscope Mutation = {0};
	if (!__xrtNetEngineLock(pEngine, &Mutation)) return false;
	bool bValid = !pSlot->Engine && !pSlot->Previous && !pSlot->Next && !pSlot->Data && !pSlot->Policy &&
		!pEngine->OwnershipClaim && !pEngine->OwnershipCleared &&
		xrtNetEngineState(pEngine) == XNET_ENGINE_RUNNING && pEngine->RuntimeOwnerCount < SIZE_MAX;
	if (bValid) {
		pSlot->Engine = pEngine; pSlot->Data = pData; pSlot->Policy = pPolicy;
		pSlot->Next = pEngine->RuntimeOwners; pSlot->Previous = &pEngine->RuntimeOwners;
		if (pSlot->Next) pSlot->Next->Previous = &pSlot->Next;
		pEngine->RuntimeOwners = pSlot; ++pEngine->RuntimeOwnerCount;
	}
	__xrtNetEngineUnlock(pEngine, &Mutation);
	if (!bValid) __xrtErrorSetInvalidState();
	return bValid;
}

ptr __xrtNetEngineRuntimeTake(xnetengine* pEngine,
	__xrt_net_engine_runtime* pSlot, const xnetruntimeownershipv1** ppPolicy)
{
	if (!pEngine || !pSlot || !ppPolicy) { __xrtErrorSetInvalidArgument(); return NULL; }
	xrtownershipscope Mutation = {0};
	if (!__xrtNetEngineLock(pEngine, &Mutation)) return NULL;
	ptr pData = NULL;
	if (pSlot->Engine == pEngine && pSlot->Previous && *pSlot->Previous == pSlot && pSlot->Data && pSlot->Policy && pEngine->RuntimeOwnerCount) {
		*pSlot->Previous = pSlot->Next;
		if (pSlot->Next) pSlot->Next->Previous = pSlot->Previous;
		pData = pSlot->Data; *ppPolicy = pSlot->Policy;
		memset(pSlot, 0, sizeof(*pSlot)); --pEngine->RuntimeOwnerCount;
	}
	__xrtNetEngineUnlock(pEngine, &Mutation);
	if (!pData) __xrtErrorSetInvalidState();
	return pData;
}

bool __xrtNetEngineRuntimeTimer(xnetworker* pWorker, uint64 Id,
	const xnetruntimeownershipv1* pPolicy)
{
	if (!pWorker || !Id || !xrtNetWorkerIsCurrent(pWorker) || !__xrtNetRuntimePolicyShape(pPolicy)) return false;
	__xrt_net_engine_timer* pTimer = __xrtNetEngineTimerFind(pWorker, Id);
	if (!pTimer || !pTimer->Data || pTimer->OwnershipPolicy || pTimer->RuntimePolicy) return false;
	for (size_t i = 0; i < pPolicy->OwnedTimerCount; ++i) {
		if (pPolicy->OwnedTimers[i] == pTimer->Proc) { pTimer->RuntimePolicy = pPolicy; return true; }
	}
	return false;
}

/* Under freeze, producers are outside submission and each worker is either
 * parked in its callback-free port wait or has completed XRT thread cleanup.
 * Inspect the real queue slots and heap. Do not introduce a shadow owning list,
 * infer RC from counters, or count both timer heap and hash links as owners. */
static bool __xrtNetEngineTimerView(const __xrt_net_engine_timer* pTimer,
	const xnettimerownershipv1* const* pPolicies, size_t iPolicyCount,
	const xnetruntimeownershipv1* const* pRuntimes, size_t iRuntimeCount, bool bAdmit,
	xrtownershipvisitor pVisit, ptr pContext)
{
	if (pTimer && pTimer->RuntimePolicy) {
		const xnetruntimeownershipv1* pRuntime = pTimer->RuntimePolicy;
		if (bAdmit) {
			bool bKnown = false;
			for (size_t i = 0; i < iRuntimeCount; ++i) if (pRuntimes[i] == pRuntime) bKnown = true;
			if (!bKnown) return false;
		}
		if (pTimer->OwnershipPolicy || !pTimer->Data || !__xrtNetRuntimePolicyShape(pRuntime)) return false;
		bool bKnownProc = false;
		for (size_t i = 0; i < pRuntime->OwnedTimerCount; ++i) if (pRuntime->OwnedTimers[i] == pTimer->Proc) bKnownProc = true;
		return bKnownProc && (!pVisit || pVisit((xrtownershipref){pTimer->Data, pRuntime->Ops}, pContext));
	}
	if (!pTimer || !pTimer->OwnershipPolicy || !pTimer->Data) return false;
	const xnettimerownershipv1* pPolicy = pTimer->OwnershipPolicy;
	if (bAdmit) {
		bool bKnown = false;
		for (size_t i = 0; i < iPolicyCount; ++i) if (pPolicies[i] == pPolicy) bKnown = true;
		if (!bKnown) return false;
	}
	if (pPolicy->size != sizeof(*pPolicy) || pPolicy->Proc != pTimer->Proc ||
		!pPolicy->Drop || !pPolicy->Ops || !pPolicy->Ops->Count || !pPolicy->Ops->Trace) return false;
	return !pVisit || pVisit((xrtownershipref){pTimer->Data, pPolicy->Ops}, pContext);
}
static bool __xrtNetEngineOwnershipBusy(const void* pData)
{
	const xnetengine* pEngine = pData;
	if (!pEngine || pEngine->OwnershipCleared || __xrtAtomicRefLoad(&pEngine->RefCount) <= 0) return false;
	if (pEngine->Joining || pEngine->Retiring || xrtNetEngineState(pEngine) == XNET_ENGINE_STARTING) return true;
	for (uint32 i = 0; i < pEngine->WorkerCount; ++i) {
		const xnetworker* pWorker = &pEngine->Workers[i];
		/* Park admission precedes ANY traversal of worker-owned queues. Active
		 * callbacks run outside the mutation domain and may consume/free nodes. */
		if (pWorker->Thread && !pWorker->OwnershipParked) {
			xthreadstate State;
			if (xrtAtomic32Load(&pWorker->Running, XMEMORY_ACQUIRE) ||
				!xrtThreadStateTry(pWorker->Thread, &State) || State != XTHREAD_FINISHED) return true;
		}
		if ((xrtAtomic32Load(&pWorker->Submitters, XMEMORY_ACQUIRE) & XRT_NET_ENGINE_SUBMIT_COUNT) ||
			xrtAtomic32Load(&pWorker->InternalPending, XMEMORY_ACQUIRE)) return true;
		/* Native protocol transitions own/borrow real contexts, but their short
		 * in-flight frames are not yet stable graph nodes. Identify their actual
		 * queue tag, not their callback address or an invented strong count. */
		if (pWorker->CommandsReady) {
			const xmpscqueue* pQueue = &pWorker->Commands;
			uint32 iHead = xrtAtomic32Load(&pQueue->Head.Position, XMEMORY_ACQUIRE);
			uint32 iTail = xrtAtomic32Load(&pQueue->Tail.Position, XMEMORY_ACQUIRE);
			size_t iCount = (uint32)(iTail - iHead);
			if (iCount > pQueue->Capacity) return true;
			for (size_t j = 0; j < iCount; ++j) {
				uint32 iPosition = iHead + (uint32)j;
				const xqueueslot* pSlot = &pQueue->Slots[iPosition & pQueue->Mask];
				if (xrtAtomic32Load(&pSlot->Sequence, XMEMORY_ACQUIRE) != iPosition + 1u) return true;
				const __xrt_net_engine_command* pCommand = pSlot->Item;
				if (pCommand && pCommand->Type == XRT_NET_ENGINE_COMMAND_RUNTIME_TASK) return true;
			}
		}
	}
	return false;
}
static bool __xrtNetEngineOwnershipWalk(const xnetengine* pEngine,
	const xnettaskownershipv1* const* pTasks, size_t iTaskCount,
	const xnettimerownershipv1* const* pTimers, size_t iTimerCount,
	const xnetruntimeownershipv1* const* pRuntimes, size_t iRuntimeCount, bool bAdmit,
	xrtownershipvisitor pVisit, ptr pContext)
{
	if (!pEngine || pEngine->OwnershipCleared || __xrtNetEngineOwnershipBusy(pEngine) ||
		((pEngine->ExitData == NULL) != (pEngine->ExitPolicy == NULL))) return false;
	size_t iRuntimeSeen = 0;
	__xrt_net_engine_runtime* const* ppPrevious = &pEngine->RuntimeOwners;
	for (const __xrt_net_engine_runtime* pSlot = pEngine->RuntimeOwners; pSlot; pSlot = pSlot->Next) {
		if (++iRuntimeSeen > pEngine->RuntimeOwnerCount || pSlot->Engine != pEngine || pSlot->Previous != ppPrevious || !pSlot->Data || !pSlot->Policy) return false;
		if (bAdmit) {
			bool bKnown = false;
			for (size_t i = 0; i < iRuntimeCount; ++i) if (pRuntimes[i] == pSlot->Policy) bKnown = true;
			if (!bKnown) return false;
		}
		if (!__xrtNetRuntimePolicyShape(pSlot->Policy) ||
			(pVisit && !pVisit((xrtownershipref){pSlot->Data,pSlot->Policy->Ops}, pContext))) return false;
		ppPrevious = &pSlot->Next;
	}
	if (iRuntimeSeen != pEngine->RuntimeOwnerCount) return false;
	if (pEngine->ExitPolicy) {
		const xnetengineworkerexitownershipv1* pPolicy = pEngine->ExitPolicy;
		if (pPolicy->size != sizeof(*pPolicy) || !pPolicy->Exit || !pPolicy->Drop || !pPolicy->Ops ||
			!pPolicy->Ops->Count || !pPolicy->Ops->Trace) return false;
		if (pVisit && !pVisit((xrtownershipref){pEngine->ExitData,pPolicy->Ops},pContext)) return false;
	}
	/* A pending nonwaiting stop is stable BETWEEN exclusive joining steps.
	 * The same parked/FINISHED, queue, timer and pool checks below still apply.
	 * Synchronous Stop holds Joining while it releases native run resources. */
	for (uint32 i = 0; i < pEngine->WorkerCount; ++i) {
		const xnetworker* pWorker = &pEngine->Workers[i];
		if (pWorker->Port && pWorker->OwnershipPortExposed) return false;
		if (pWorker->BufferPool && pVisit &&
			!pVisit(xrtNetBufPoolOwnership(pWorker->BufferPool), pContext)) return false;
		size_t iQueued = 0, iReserved = pWorker->Timers.Count;
		if (pWorker->CommandsReady) {
			const xmpscqueue* pQueue = &pWorker->Commands;
			uint32 iHead = xrtAtomic32Load(&pQueue->Head.Position, XMEMORY_ACQUIRE);
			uint32 iTail = xrtAtomic32Load(&pQueue->Tail.Position, XMEMORY_ACQUIRE);
			iQueued = (uint32)(iTail - iHead);
			if (iQueued > pQueue->Capacity) return false;
			for (size_t j = 0; j < iQueued; ++j) {
				uint32 iPosition = iHead + (uint32)j;
				const xqueueslot* pSlot = &pQueue->Slots[iPosition & pQueue->Mask];
				if (xrtAtomic32Load(&pSlot->Sequence, XMEMORY_ACQUIRE) != iPosition + 1u) return false;
				const __xrt_net_engine_command* pCommand = pSlot->Item;
				if (!pCommand) return false;
				if (pCommand->Type == XRT_NET_ENGINE_COMMAND_TASK) {
					const xnettaskownershipv1* pPolicy = pCommand->OwnershipPolicy;
					if (!pPolicy || !pCommand->Data) return false;
					if (bAdmit) {
						bool bKnown = false;
						for (size_t k = 0; k < iTaskCount; ++k) if (pTasks[k] == pPolicy) bKnown = true;
						if (!bKnown) return false;
					}
					if (pPolicy->size != sizeof(*pPolicy) || pPolicy->Task != pCommand->Task ||
						!pPolicy->Drop || !pPolicy->Ops || !pPolicy->Ops->Count || !pPolicy->Ops->Trace) return false;
					if (pVisit && !pVisit((xrtownershipref){pCommand->Data, pPolicy->Ops}, pContext)) return false;
				} else if (pCommand->Type == XRT_NET_ENGINE_COMMAND_TIMER_ADD) {
					if (!__xrtNetEngineTimerView(pCommand->Timer, pTimers, iTimerCount, pRuntimes, iRuntimeCount, bAdmit, pVisit, pContext)) return false;
					++iReserved;
				} else if (pCommand->Type != XRT_NET_ENGINE_COMMAND_TIMER_CANCEL || !pCommand->TimerId) return false;
			}
		}
		if (iQueued != xrtAtomic32Load(&pWorker->CommandPending, XMEMORY_ACQUIRE) ||
			iReserved != xrtAtomic32Load(&pWorker->TimerReserved, XMEMORY_ACQUIRE) ||
			pWorker->Timers.Count > pWorker->Timers.Capacity) return false;
		for (size_t j = 0; j < pWorker->Timers.Count; ++j) {
			const __xrt_net_engine_timer* pTimer = pWorker->Timers.Heap[j];
			if (!pTimer || pTimer->HeapIndex != j ||
				!__xrtNetEngineTimerView(pTimer, pTimers, iTimerCount, pRuntimes, iRuntimeCount, bAdmit, pVisit, pContext)) return false;
		}
	}
	return true;
}
static bool __xrtNetEngineOwnershipCount(const void* pData, size_t* pCount)
{
	const xnetengine* pEngine = pData;
	if (!pCount || !__xrtNetEngineOwnershipWalk(pEngine, NULL, 0, NULL, 0, NULL, 0, false, NULL, NULL)) return false;
	int32 iReferences = __xrtAtomicRefLoad(&pEngine->RefCount);
	if (iReferences <= 0) return false;
	*pCount = (size_t)iReferences; return true;
}
static bool __xrtNetEngineOwnershipTrace(const void* pData, xrtownershipvisitor pVisit, ptr pContext)
{
	size_t iCount;
	return pVisit && __xrtNetEngineOwnershipCount(pData, &iCount) &&
		__xrtNetEngineOwnershipWalk(pData, NULL, 0, NULL, 0, NULL, 0, false, pVisit, pContext);
}
static const xrtownershipops __xrtNetEngineOwnershipOps = {__xrtNetEngineOwnershipCount, __xrtNetEngineOwnershipTrace};
XRT_API const xrtownershipquiescencev1* xrtNetEngineOwnershipQuiescenceV1Get(void)
{
	static const xrtownershipquiescencev1 Policy = {sizeof(Policy), &__xrtNetEngineOwnershipOps, __xrtNetEngineOwnershipBusy};
	return &Policy;
}
XRT_API xrtownershipref xrtNetEngineOwnership(const xnetengine* pEngine)
{
	return (xrtownershipref){pEngine, pEngine ? &__xrtNetEngineOwnershipOps : NULL};
}
static bool __xrtNetEngineHold(const void* pData)
{
	xnetengine* pEngine = (xnetengine*)pData; xrtownershipscope Mutation = {0};
	if (!__xrtNetEngineLock(pEngine, &Mutation)) return false;
	bool bHeld = !pEngine->OwnershipCleared && xrtRefRetain(&pEngine->RefCount) >= 0;
	__xrtNetEngineUnlock(pEngine, &Mutation); return bHeld;
}
static void __xrtNetEngineDrop(const void* pData) { __xrtNetEngineRelease((xnetengine*)pData); }
static bool __xrtNetEngineClaim(const void* pData, const void* pToken)
{
	xnetengine* pEngine = (xnetengine*)pData; size_t iCount;
	if (!pToken || !__xrtNetEngineOwnershipCount(pData, &iCount) ||
		(pEngine->OwnershipClaim && pEngine->OwnershipClaim != pToken)) return false;
	pEngine->OwnershipClaim = pToken; return true;
}
static void __xrtNetEngineRestore(const void* pData, const void* pToken)
{
	xnetengine* pEngine = (xnetengine*)pData;
	if (!pToken || pEngine->OwnershipClaim != pToken || pEngine->OwnershipCleared) abort();
	pEngine->OwnershipClaim = NULL;
}
static bool __xrtNetEnginePrepared(const void* pData)
{
	const xnetengine* pEngine = pData;
	if (!pEngine->Joined || pEngine->Joining || pEngine->Retiring || pEngine->RuntimeOwners || pEngine->RuntimeOwnerCount ||
		xrtAtomic32Load(&pEngine->LiveObjects, XMEMORY_ACQUIRE)) return false;
	for (uint32 i = 0; i < pEngine->WorkerCount; ++i) {
		const xnetworker* pWorker = &pEngine->Workers[i];
		if (xrtAtomic32Load(&pWorker->Running, XMEMORY_ACQUIRE) ||
			xrtAtomic32Load(&pWorker->TimerReserved, XMEMORY_ACQUIRE) ||
			xrtAtomic32Load(&pWorker->CommandPending, XMEMORY_ACQUIRE) ||
			xrtAtomic32Load(&pWorker->InternalPending, XMEMORY_ACQUIRE)) return false;
	}
	return true;
}
static xrtownershipprepareresult __xrtNetEnginePrepare(const void* pData, const void* pToken)
{
	xnetengine* pEngine = (xnetengine*)pData; xrtownershipscope Mutation = {0};
	if (!__xrtNetEngineLock(pEngine, &Mutation)) return XRT_OWNERSHIP_PREPARE_FAILED;
	if (!pToken || pEngine->OwnershipClaim != pToken || pEngine->OwnershipCleared) abort();
	if (__xrtNetEnginePrepared(pData)) { __xrtNetEngineUnlock(pEngine, &Mutation); return XRT_OWNERSHIP_PREPARE_READY; }
	if (pEngine->Joining || pEngine->Retiring || pEngine->RuntimeOwners || xrtAtomic32Load(&pEngine->LiveObjects, XMEMORY_ACQUIRE)) {
		__xrtNetEngineUnlock(pEngine, &Mutation); return XRT_OWNERSHIP_PREPARE_BUSY;
	}
	pEngine->Joining = true;
	xrtAtomic32Store(&pEngine->State, XNET_ENGINE_DESTROYING, XMEMORY_RELEASE);
	__xrtNetEngineUnlock(pEngine, &Mutation);
	xerror* pPrevious = __xrtErrorSwapOwned(NULL);
	xnetretireresult Result = __xrtNetEngineWorkersRetire(pEngine, pEngine->WorkerCount, false, false);
	if (!__xrtNetEngineLock(pEngine, &Mutation)) abort();
	pEngine->Joining = false;
	pEngine->Joined = Result == XNET_RETIRE_READY;
	__xrtNetEngineUnlock(pEngine, &Mutation);
	if (Result != XNET_RETIRE_ERROR) xrtErrorFree(__xrtErrorSwapOwned(pPrevious));
	else xrtErrorFree(pPrevious);
	return Result == XNET_RETIRE_READY ? XRT_OWNERSHIP_PREPARE_READY :
		Result == XNET_RETIRE_BUSY ? XRT_OWNERSHIP_PREPARE_BUSY : XRT_OWNERSHIP_PREPARE_FAILED;
}
static void __xrtNetEngineClearOwnership(const void* pData, const void* pToken)
{
	xnetengine* pEngine = (xnetengine*)pData;
	if (!pToken || pEngine->OwnershipClaim != pToken || pEngine->OwnershipCleared || !__xrtNetEnginePrepared(pData)) abort();
	pEngine->OwnershipCleared = true;
}
static bool __xrtNetEngineFinish(const void* pData, const void* pToken)
{
	xnetengine* pEngine = (xnetengine*)pData; xrtownershipscope Mutation = {0};
	if (!__xrtNetEngineLock(pEngine, &Mutation)) return false;
	if (!pToken || pEngine->OwnershipClaim != pToken || !pEngine->OwnershipCleared) abort();
	if (pEngine->ResourcesRetired) { __xrtNetEngineUnlock(pEngine, &Mutation); return true; }
	if (pEngine->Retiring) { __xrtNetEngineUnlock(pEngine, &Mutation); return false; }
	pEngine->Retiring = true;
	__xrtNetEngineUnlock(pEngine, &Mutation);
	xnetretireresult Result = __xrtNetEngineWorkersRetire(pEngine, pEngine->WorkerCount, false, true);
	if (Result == XNET_RETIRE_READY) __xrtNetEngineDropExitContext(pEngine);
	if (!__xrtNetEngineLock(pEngine, &Mutation)) abort();
	pEngine->Retiring = false;
	pEngine->ResourcesRetired = Result == XNET_RETIRE_READY;
	__xrtNetEngineUnlock(pEngine, &Mutation);
	return Result == XNET_RETIRE_READY;
}
XRT_API const xrtownershipadapterv1* xrtNetEngineOwnershipAdapterV3(xrtownershipref Reference,
	const xnettaskownershipv1* const* pTaskPolicies, size_t iTaskPolicyCount,
	const xnettimerownershipv1* const* pTimerPolicies, size_t iTimerPolicyCount,
	const xnetengineworkerexitownershipv1* const* pExitPolicies, size_t iExitPolicyCount,
	const xnetruntimeownershipv1* const* pRuntimePolicies, size_t iRuntimePolicyCount,
	const xrtownershippreparationv1** ppPreparation)
{
	static const xrtownershipadapterv1 Adapter = {sizeof(Adapter), __xrtNetEngineHold, __xrtNetEngineDrop,
		__xrtNetEngineClaim, __xrtNetEngineRestore, NULL, __xrtNetEngineClearOwnership, __xrtNetEngineFinish};
	static const xrtownershippreparationv1 Preparation = {sizeof(Preparation), &Adapter, __xrtNetEnginePrepared, __xrtNetEnginePrepare};
	if (!ppPreparation || !Reference.Data || Reference.Ops != &__xrtNetEngineOwnershipOps ||
		(iTaskPolicyCount && !pTaskPolicies) || (iTimerPolicyCount && !pTimerPolicies) || (iExitPolicyCount && !pExitPolicies) ||
		(iRuntimePolicyCount && !pRuntimePolicies)) return NULL;
	const xnetengine* pEngine = Reference.Data;
	if (pEngine->ExitPolicy) {
		bool bKnown = false;
		for (size_t i = 0; i < iExitPolicyCount; ++i) if (pExitPolicies[i] == pEngine->ExitPolicy) { bKnown = true; break; }
		if (!bKnown) return NULL;
	}
	size_t iCount;
	if (!__xrtNetEngineOwnershipWalk(Reference.Data, pTaskPolicies, iTaskPolicyCount,
			pTimerPolicies, iTimerPolicyCount, pRuntimePolicies, iRuntimePolicyCount, true, NULL, NULL) ||
		!__xrtNetEngineOwnershipCount(Reference.Data, &iCount)) return NULL;
	*ppPreparation = &Preparation; return &Adapter;
}
XRT_API const xrtownershipadapterv1* xrtNetEngineOwnershipAdapterV2(xrtownershipref Reference,
	const xnettaskownershipv1* const* pTaskPolicies, size_t iTaskPolicyCount,
	const xnettimerownershipv1* const* pTimerPolicies, size_t iTimerPolicyCount,
	const xnetengineworkerexitownershipv1* const* pExitPolicies, size_t iExitPolicyCount,
	const xrtownershippreparationv1** ppPreparation)
{ return xrtNetEngineOwnershipAdapterV3(Reference,pTaskPolicies,iTaskPolicyCount,pTimerPolicies,iTimerPolicyCount,pExitPolicies,iExitPolicyCount,NULL,0,ppPreparation); }
XRT_API const xrtownershipadapterv1* xrtNetEngineOwnershipAdapterV1(xrtownershipref Reference,
	const xnettaskownershipv1* const* pTaskPolicies, size_t iTaskPolicyCount,
	const xnettimerownershipv1* const* pTimerPolicies, size_t iTimerPolicyCount,
	const xrtownershippreparationv1** ppPreparation)
{ return xrtNetEngineOwnershipAdapterV2(Reference,pTaskPolicies,iTaskPolicyCount,pTimerPolicies,iTimerPolicyCount,NULL,0,ppPreparation); }

#endif

#if (defined(XRT_FEATURE_NET_ENGINE))
XRT_API uint64 xrtNetEngineScheduleOwnedV1(xnetengine* pEngine, uint64 iAffinity,
	int64 iTimeout, ptr pData, const xnettimerownershipv1* pPolicy)
{
	double iDeadline = __xrtWaitAfter(iTimeout);

	if ( isnan(iDeadline) ) {
		return 0;
	}
	return __xrtNetEngineScheduleOwnedV1(pEngine, iAffinity, iDeadline, pData, pPolicy);
}
#endif

#if (defined(XRT_FEATURE_NET_ENGINE))
XRT_API uint64 xrtNetEngineSchedule(xnetengine* pEngine,
	uint64 iAffinity, int64 iTimeout,
	xnettimerproc pProc, ptr pData)
{
	return xrtNetEngineAfter(pEngine, iAffinity, iTimeout, pProc, pData);
}
#endif
