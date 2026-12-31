#include "../internal/xrt_queue.h"



#if defined(XRT_FEATURE_QUEUE_SPSC)

#define XRT_SPSC_COPY_MIN 24u

/* 检查 SPSC 队列公开静态状态是否自洽。 */
static bool __xrtSPSCQueueValid(const xspscqueue* pQueue)
{
	if ( pQueue == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if (
		(pQueue->Items == NULL) ||
		!__xrtQueueCapacityValid(pQueue->Capacity, 1u) ||
		(pQueue->Mask != (pQueue->Capacity - 1u)) ||
		((pQueue->Allocation != NULL) && (pQueue->Allocation != pQueue->Items))
	) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if (
		(pQueue->Capacity > (SIZE_MAX / sizeof(ptr))) ||
		(((uintptr_t)pQueue->Items & (sizeof(ptr) - 1u)) != 0) ||
		!__xrtQueueStorageDisjoint(pQueue, sizeof(*pQueue), pQueue->Items,
			pQueue->Capacity * sizeof(ptr))
	) {
		__xrtErrorSetInvalidState();
		return false;
	}
	return true;
}



/* 使用已经确定的实际容量初始化 SPSC 队列。 */
static void __xrtSPSCQueueSetup(
	xspscqueue* pQueue,
	ptr* pItems,
	size_t iCapacity,
	ptr pAllocation
)
{
	memset(pQueue, 0, sizeof(xspscqueue));
	memset(pItems, 0, iCapacity * sizeof(ptr));
	pQueue->Items = pItems;
	pQueue->Allocation = pAllocation;
	pQueue->Capacity = iCapacity;
	pQueue->Mask = iCapacity - 1u;
}



/* 分配并初始化已经解析容量的拥有型指针环。 */
static bool __xrtSPSCQueueAllocate(
	xspscqueue* pQueue,
	size_t iCapacity
)
{
	ptr* pItems;

	if ( iCapacity > (SIZE_MAX / sizeof(ptr)) ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}
	pItems = (ptr*)xrtMalloc(iCapacity * sizeof(ptr));
	if ( pItems == NULL ) {
		return false;
	}

	__xrtSPSCQueueSetup(pQueue, pItems, iCapacity, pItems);
	return true;
}



/* 初始化拥有内部指针环的单生产者单消费者队列。 */
XRT_API bool xrtSPSCQueueInit(xspscqueue* pQueue, size_t iCapacity)
{
	size_t iActualCapacity;

	if ( pQueue == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	iActualCapacity = xrtQueueCapacity(iCapacity);
	if ( iActualCapacity != 0 && __xrtSPSCQueueAllocate(pQueue, iActualCapacity) ) {
		return true;
	}
	memset(pQueue, 0, sizeof(*pQueue));
	return false;
}



/* 在调用方提供的 2 次幂指针环上初始化 SPSC 队列。 */
XRT_API bool xrtSPSCQueueInitBuffer(
	xspscqueue* pQueue,
	ptr* pItems,
	size_t iCapacity
)
{
	if ( !__xrtQueuePrepareBuffer(pQueue, sizeof(*pQueue), pItems,
		 iCapacity, 1u, sizeof(ptr)) ) {
		return false;
	}
	__xrtSPSCQueueSetup(pQueue, pItems, iCapacity, NULL);
	return true;
}



/* 创建拥有结构和内部指针环的 SPSC 队列。 */
XRT_API xspscqueue* xrtSPSCQueueCreate(size_t iCapacity)
{
	xspscqueue* pQueue;
	size_t iActualCapacity;

	iActualCapacity = xrtQueueCapacity(iCapacity);
	if ( iActualCapacity == 0 ) {
		return NULL;
	}
	pQueue = (xspscqueue*)xrtMalloc(sizeof(xspscqueue));
	if ( pQueue == NULL ) {
		return NULL;
	}
	if ( !__xrtSPSCQueueAllocate(pQueue, iActualCapacity) ) {
		xrtFree(pQueue);
		return NULL;
	}

	return pQueue;
}



/* 释放拥有的指针环，但不释放队列结构或指针目标。 */
XRT_API void xrtSPSCQueueUnit(xspscqueue* pQueue)
{
	if ( pQueue == NULL ) {
		return;
	}

	xrtFree(pQueue->Allocation);
	memset(pQueue, 0, sizeof(xspscqueue));
}



/* 释放 Create 返回的队列结构和内部指针环。 */
XRT_API void xrtSPSCQueueDestroy(xspscqueue* pQueue)
{
	if ( pQueue == NULL ) {
		return;
	}

	xrtSPSCQueueUnit(pQueue);
	xrtFree(pQueue);
}



/* 尝试压入一个可为空的指针值。 */
XRT_API xqueueresult xrtSPSCQueueTryPush(xspscqueue* pQueue, ptr pItem)
{
	uint32 iHead;
	uint32 iTail;
	uint32 iUsed;

	if ( !__xrtSPSCQueueValid(pQueue) ) {
		return XQUEUE_ERROR;
	}
	if (
		__xrtAtomic32LoadValue(&pQueue->Closed.Value, XMEMORY_ACQUIRE) != 0u
	) {
		return XQUEUE_CLOSED;
	}

	iTail = __xrtAtomic32LoadValue(&pQueue->Tail.Position.Value, XMEMORY_RELAXED);
	iHead = __xrtAtomic32LoadValue(&pQueue->Head.Position.Value, XMEMORY_ACQUIRE);
	iUsed = (uint32)(iTail - iHead);
	if ( iUsed > pQueue->Capacity ) {
		__xrtErrorSetInvalidState();
		return XQUEUE_ERROR;
	}
	if ( iUsed == pQueue->Capacity ) {
		return XQUEUE_FULL;
	}
	pQueue->Items[iTail & pQueue->Mask] = pItem;
	__xrtAtomic32StoreValue(
		&pQueue->Tail.Position.Value,
		iTail + 1u,
		XMEMORY_RELEASE
	);
	return XQUEUE_OK;
}



/* 尝试批量压入连续指针值，允许部分成功。 */
XRT_API xqueuebatchresult xrtSPSCQueuePushBatch(
	xspscqueue* pQueue,
	ptr const* pItems,
	size_t iCount
)
{
	uint32 iHead;
	uint32 iTail;
	uint32 iUsed;
	size_t iAvailable;
	size_t iPushed;

	if ( !__xrtSPSCQueueValid(pQueue) ) {
		return __xrtQueueBatchResult(XQUEUE_ERROR, 0);
	}
	if ( iCount == 0 ) {
		return __xrtQueueBatchResult(XQUEUE_OK, 0);
	}
	if ( pItems == NULL ) {
		__xrtErrorSetInvalidArgument();
		return __xrtQueueBatchResult(XQUEUE_ERROR, 0);
	}
	if (
		__xrtAtomic32LoadValue(&pQueue->Closed.Value, XMEMORY_ACQUIRE) != 0u
	) {
		return __xrtQueueBatchResult(XQUEUE_CLOSED, 0);
	}

	iTail = __xrtAtomic32LoadValue(&pQueue->Tail.Position.Value, XMEMORY_RELAXED);
	iHead = __xrtAtomic32LoadValue(&pQueue->Head.Position.Value, XMEMORY_ACQUIRE);
	iUsed = (uint32)(iTail - iHead);
	if ( iUsed > pQueue->Capacity ) {
		__xrtErrorSetInvalidState();
		return __xrtQueueBatchResult(XQUEUE_ERROR, 0);
	}
	iAvailable = pQueue->Capacity - iUsed;
	if ( iAvailable == 0 ) {
		return __xrtQueueBatchResult(XQUEUE_FULL, 0);
	}
	iPushed = iCount < iAvailable ? iCount : iAvailable;
	if (
		!__xrtQueueItemsValid(
			pQueue,
			sizeof(xspscqueue),
			pQueue->Items,
			pQueue->Capacity * sizeof(ptr),
			pItems,
			iPushed
		)
	) {
		return __xrtQueueBatchResult(XQUEUE_ERROR, 0);
	}
	if ( iPushed >= XRT_SPSC_COPY_MIN ) {
		size_t iStart = iTail & pQueue->Mask;
		size_t iFirst = pQueue->Capacity - iStart;

		if ( iFirst > iPushed ) iFirst = iPushed;
		memcpy(pQueue->Items + iStart, pItems, iFirst * sizeof(ptr));
		if ( iFirst < iPushed ) {
			memcpy(pQueue->Items, pItems + iFirst, (iPushed - iFirst) * sizeof(ptr));
		}
	} else {
		for ( size_t i = 0; i < iPushed; i++ ) {
			pQueue->Items[(iTail + (uint32)i) & pQueue->Mask] = pItems[i];
		}
	}
	__xrtAtomic32StoreValue(
		&pQueue->Tail.Position.Value,
		iTail + (uint32)iPushed,
		XMEMORY_RELEASE
	);
	return __xrtQueueBatchResult(XQUEUE_OK, iPushed);
}



/* 尾游标发布后才能访问槽位。观察到关闭时必须再次读取，以免遗漏最后一批。 */
#define __xrtSPSCQueueAvailable(Queue, Head) \
	((uint32)(__xrtAtomic32LoadValue(&(Queue)->Tail.Position.Value, XMEMORY_ACQUIRE) - (Head)))



/* 尝试弹出一个指针值，空值通过结果状态消除歧义。 */
XRT_API xqueueresult xrtSPSCQueueTryPop(xspscqueue* pQueue, ptr* pItem)
{
	uint32 iHead;
	uint32 iAvailable;

	if ( pItem == NULL ) {
		__xrtErrorSetInvalidArgument();
		return XQUEUE_ERROR;
	}
	if ( !__xrtSPSCQueueValid(pQueue) ) {
		return XQUEUE_ERROR;
	}
	if (
		!__xrtQueueItemsValid(
			pQueue,
			sizeof(xspscqueue),
			pQueue->Items,
			pQueue->Capacity * sizeof(ptr),
			pItem,
			1u
		)
	) {
		return XQUEUE_ERROR;
	}

	iHead = __xrtAtomic32LoadValue(&pQueue->Head.Position.Value, XMEMORY_RELAXED);
	iAvailable = __xrtSPSCQueueAvailable(pQueue, iHead);
	if ( !iAvailable ) {
		if ( !__xrtAtomic32LoadValue(&pQueue->Closed.Value, XMEMORY_ACQUIRE) ) {
			*pItem = NULL;
			return XQUEUE_EMPTY;
		}
		iAvailable = __xrtSPSCQueueAvailable(pQueue, iHead);
		if ( !iAvailable ) {
			*pItem = NULL;
			return XQUEUE_CLOSED;
		}
	}
	if ( iAvailable > pQueue->Capacity ) {
		__xrtErrorSetInvalidState();
		return XQUEUE_ERROR;
	}
	*pItem = pQueue->Items[iHead & pQueue->Mask];
	pQueue->Items[iHead & pQueue->Mask] = NULL;
	__xrtAtomic32StoreValue(
		&pQueue->Head.Position.Value,
		iHead + 1u,
		XMEMORY_RELEASE
	);
	return XQUEUE_OK;
}



/* 尝试批量弹出连续指针值，允许部分成功。 */
XRT_API xqueuebatchresult xrtSPSCQueuePopBatch(
	xspscqueue* pQueue,
	ptr* pItems,
	size_t iCapacity
)
{
	uint32 iHead;
	uint32 iAvailable;
	size_t iPopped;

	if ( !__xrtSPSCQueueValid(pQueue) ) {
		return __xrtQueueBatchResult(XQUEUE_ERROR, 0);
	}
	if ( iCapacity == 0 ) {
		return __xrtQueueBatchResult(XQUEUE_OK, 0);
	}
	if ( pItems == NULL ) {
		__xrtErrorSetInvalidArgument();
		return __xrtQueueBatchResult(XQUEUE_ERROR, 0);
	}

	iHead = __xrtAtomic32LoadValue(&pQueue->Head.Position.Value, XMEMORY_RELAXED);
	iAvailable = __xrtSPSCQueueAvailable(pQueue, iHead);
	if ( !iAvailable ) {
		if ( !__xrtAtomic32LoadValue(&pQueue->Closed.Value, XMEMORY_ACQUIRE) ) {
			return __xrtQueueBatchResult(XQUEUE_EMPTY, 0);
		}
		iAvailable = __xrtSPSCQueueAvailable(pQueue, iHead);
		if ( !iAvailable ) return __xrtQueueBatchResult(XQUEUE_CLOSED, 0);
	}
	if ( iAvailable > pQueue->Capacity ) {
		__xrtErrorSetInvalidState();
		return __xrtQueueBatchResult(XQUEUE_ERROR, 0);
	}
	iPopped = iCapacity < iAvailable ? iCapacity : iAvailable;
	if (
		!__xrtQueueItemsValid(
			pQueue,
			sizeof(xspscqueue),
			pQueue->Items,
			pQueue->Capacity * sizeof(ptr),
			pItems,
			iPopped
		)
	) {
		return __xrtQueueBatchResult(XQUEUE_ERROR, 0);
	}
	if ( iPopped >= XRT_SPSC_COPY_MIN ) {
		size_t iStart = iHead & pQueue->Mask;
		size_t iFirst = pQueue->Capacity - iStart;

		if ( iFirst > iPopped ) iFirst = iPopped;
		memcpy(pItems, pQueue->Items + iStart, iFirst * sizeof(ptr));
		memset(pQueue->Items + iStart, 0, iFirst * sizeof(ptr));
		if ( iFirst < iPopped ) {
			size_t iRest = (iPopped - iFirst) * sizeof(ptr);
			memcpy(pItems + iFirst, pQueue->Items, iRest);
			memset(pQueue->Items, 0, iRest);
		}
	} else {
		for ( size_t i = 0; i < iPopped; i++ ) {
			size_t iSlot = (iHead + (uint32)i) & pQueue->Mask;

			pItems[i] = pQueue->Items[iSlot];
			pQueue->Items[iSlot] = NULL;
		}
	}
	__xrtAtomic32StoreValue(
		&pQueue->Head.Position.Value,
		iHead + (uint32)iPopped,
		XMEMORY_RELEASE
	);
	return __xrtQueueBatchResult(XQUEUE_OK, iPopped);
}



/* 返回并发快照下的近似元素数量。 */
XRT_API size_t xrtSPSCQueueCount(const xspscqueue* pQueue)
{
	if ( !__xrtSPSCQueueValid(pQueue) ) return 0;
	size_t iCount = __xrtQueueDistance(&pQueue->Head, &pQueue->Tail);
	return iCount < pQueue->Capacity ? iCount : pQueue->Capacity;
}



/* 幂等关闭写入端，并允许消费者继续排空已有元素。 */
XRT_API void xrtSPSCQueueClose(xspscqueue* pQueue)
{
	if ( !__xrtSPSCQueueValid(pQueue) ) {
		return;
	}

	__xrtAtomic32StoreValue(&pQueue->Closed.Value, 1u, XMEMORY_RELEASE);
}



/* 判断队列写入端是否已经关闭。 */
XRT_API bool xrtSPSCQueueIsClosed(const xspscqueue* pQueue)
{
	return
		__xrtSPSCQueueValid(pQueue) &&
		(__xrtAtomic32LoadValue(&pQueue->Closed.Value, XMEMORY_ACQUIRE) != 0u);
}



/* 判断队列是否已经关闭且排空。 */
XRT_API bool xrtSPSCQueueIsDrained(const xspscqueue* pQueue)
{
	return xrtSPSCQueueIsClosed(pQueue) &&
		__xrtQueueDistance(&pQueue->Head, &pQueue->Tail) == 0;
}



/* 排空当前可见元素；回调为空时直接丢弃指针值。 */
XRT_API size_t xrtSPSCQueueDrain(
	xspscqueue* pQueue,
	xqueuedrainfn pDrain,
	ptr pContext
)
{
	size_t iCount = 0;
	uint32 iHead, iAvailable;

	if ( pDrain ) {
		ptr pItem;
		while ( xrtSPSCQueueTryPop(pQueue, &pItem) == XQUEUE_OK ) {
			iCount++;
			pDrain(pItem, pContext);
		}
		return iCount;
	}
	if ( !__xrtSPSCQueueValid(pQueue) ) return 0;

	/* 丢弃时直接清零已发布区间。整段清空后再允许生产者复用。 */
	iHead = __xrtAtomic32LoadValue(&pQueue->Head.Position.Value, XMEMORY_RELAXED);
	for ( ;; ) {
		iAvailable = __xrtSPSCQueueAvailable(pQueue, iHead);
		if ( !iAvailable ) {
			if ( !__xrtAtomic32LoadValue(&pQueue->Closed.Value, XMEMORY_ACQUIRE) ) break;
			iAvailable = __xrtSPSCQueueAvailable(pQueue, iHead);
			if ( !iAvailable ) break;
		}
		if ( iAvailable > pQueue->Capacity ) {
			__xrtErrorSetInvalidState();
			break;
		}
		size_t iStart = iHead & pQueue->Mask;
		size_t iFirst = pQueue->Capacity - iStart;
		if ( iFirst > iAvailable ) iFirst = iAvailable;
		memset(pQueue->Items + iStart, 0, iFirst * sizeof(ptr));
		if ( iFirst < iAvailable ) {
			memset(pQueue->Items, 0, (iAvailable - iFirst) * sizeof(ptr));
		}
		iHead += iAvailable;
		iCount += iAvailable;
		__xrtAtomic32StoreValue(&pQueue->Head.Position.Value, iHead, XMEMORY_RELEASE);
	}
	return iCount;
}



/* 在调用方独占且队列为空时重置游标并重新开放。 */
XRT_API bool xrtSPSCQueueReset(xspscqueue* pQueue)
{
	if ( !__xrtSPSCQueueValid(pQueue) ) return false;

	uint32 iCount = (uint32)(pQueue->Tail.Position.Value - pQueue->Head.Position.Value);
	if ( iCount != 0 ) return __xrtQueueResetFailed(iCount, pQueue->Capacity);

	/* 自有环的已弹出槽位在发布头游标前已清空。外部数组维持原清零行为。 */
	if ( pQueue->Allocation == NULL ) {
		memset(pQueue->Items, 0, pQueue->Capacity * sizeof(ptr));
	}
	pQueue->Head.Position.Value = 0u;
	pQueue->Tail.Position.Value = 0u;
	pQueue->Closed.Value = 0u;
	return true;
}

#undef __xrtSPSCQueueAvailable
#undef XRT_SPSC_COPY_MIN

#endif
