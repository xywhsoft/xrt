#include "../internal/xrt_queue.h"



#if defined(XRT_FEATURE_QUEUE)

/* 把最小容量向上取整为队列可使用的 2 次幂容量。 */
XRT_API size_t xrtQueueCapacity(size_t iMinimum)
{
	size_t iCapacity;

	if ( iMinimum == 0 ) {
		__xrtErrorSetInvalidArgument();
		return 0;
	}
	if ( iMinimum > XRT_QUEUE_MAX_CAPACITY ) {
		__xrtErrorSetSizeOverflow();
		return 0;
	}

	iCapacity = 1u;
	while ( iCapacity < iMinimum ) {
		iCapacity <<= 1u;
	}
	return iCapacity;
}



/* 清空队列对象并验证调用方提供的环形存储。 */
bool __xrtQueuePrepareBuffer(
	void* pQueue,
	size_t iQueueSize,
	const void* pStorage,
	size_t iCapacity,
	size_t iMinimum,
	size_t iItemSize
)
{
	if ( pQueue == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	memset(pQueue, 0, iQueueSize);
	if (
		(pStorage == NULL) ||
		!__xrtQueueCapacityValid(iCapacity, iMinimum) ||
		(((uintptr_t)pStorage & (sizeof(ptr) - 1u)) != 0)
	) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( iCapacity > (SIZE_MAX / iItemSize) ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}
	if ( !__xrtQueueStorageDisjoint(pQueue, iQueueSize, pStorage, iCapacity * iItemSize) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	return true;
}



#if defined(XRT_FEATURE_QUEUE_MPSC) || defined(XRT_FEATURE_QUEUE_MPMC)

/* 初始化序列槽，使指定空环的每个逻辑位置都可由生产者预留。 */
void __xrtQueueSlotsSetup(xqueueslot* pSlots, size_t iCapacity)
{
	/* 序列槽容量至少为二且为 2 的幂。 */
	for ( uint32 i = 0; i < iCapacity; i += 2u, pSlots += 2 ) {
		pSlots[0].Sequence.Value = i;
		pSlots[0].Item = NULL;
		pSlots[1].Sequence.Value = i + 1u;
		pSlots[1].Item = NULL;
	}
}



/* 取得至少为二的序列槽环容量。 */
size_t __xrtQueueSequenceCapacity(size_t iCapacity)
{
	if ( iCapacity == 0 ) {
		return xrtQueueCapacity(0);
	}
	return xrtQueueCapacity(iCapacity < 2u ? 2u : iCapacity);
}



/* 分配一个尚未初始化序列号的槽环。 */
xqueueslot* __xrtQueueSlotsAllocate(size_t iCapacity)
{
	if ( iCapacity > (SIZE_MAX / sizeof(xqueueslot)) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	return (xqueueslot*)xrtMalloc(iCapacity * sizeof(xqueueslot));
}



/* 调用方已确认队列非空。统一验证槽环布局和所有权，失败时报告状态错误。 */
bool __xrtQueueSlotsValid(
	const void* pQueue,
	size_t iQueueSize,
	const xqueueslot* pSlots,
	ptr pAllocation,
	size_t iCapacity,
	size_t iMask
)
{
	if (
		(pSlots == NULL) ||
		!__xrtQueueCapacityValid(iCapacity, 2u) ||
		(iCapacity > (SIZE_MAX / sizeof(xqueueslot))) ||
		(iMask != (iCapacity - 1u)) ||
		(((uintptr_t)pSlots & (sizeof(ptr) - 1u)) != 0) ||
		((pAllocation != NULL) && (pAllocation != pSlots)) ||
		!__xrtQueueStorageDisjoint(pQueue, iQueueSize, pSlots, iCapacity * sizeof(xqueueslot))
	) {
		__xrtErrorSetInvalidState();
		return false;
	}
	return true;
}



/* 在已经验证的序列槽环上由任意生产者尝试压入一个元素。 */
xqueueresult __xrtQueueSequenceTryPush(
	xqueueslot* pSlots,
	size_t iMask,
	volatile uint32* pClosed,
	volatile uint32* pTail,
	ptr pItem
)
{
	for ( ;; ) {
		uint32 iTail;
		xqueueslot* pSlot;
		int32 iDiff;

		if ( __xrtAtomic32LoadValue(pClosed, XMEMORY_ACQUIRE) != 0u ) {
			return XQUEUE_CLOSED;
		}
		iTail = __xrtAtomic32LoadValue(pTail, XMEMORY_RELAXED);
		pSlot = &pSlots[iTail & iMask];
		iDiff = __xrtQueueSlotDiff(pSlot, iTail, 0u);
		if ( iDiff == 0 ) {
			if (
				__xrtAtomic32CompareValue(
					pTail,
					iTail,
					iTail + 1u,
					XMEMORY_RELAXED,
					XMEMORY_RELAXED
				) == iTail
			) {
				pSlot->Item = pItem;
				__xrtAtomic32StoreValue(
					&pSlot->Sequence.Value,
					iTail + 1u,
					XMEMORY_RELEASE
				);
				return XQUEUE_OK;
			}
			__xrtAtomicPause();
			continue;
		}
		if ( iDiff < 0 ) {
			return XQUEUE_FULL;
		}
		if ( !__xrtQueueSequenceRetry(pTail, pSlot, iTail, 0u) ) {
			return XQUEUE_ERROR;
		}
	}
}



/* 在已经验证的序列槽环上由任意生产者尝试批量预留和发布。 */
xqueuebatchresult __xrtQueueSequencePushBatch(
	const void* pQueue,
	size_t iQueueSize,
	xqueueslot* pSlots,
	size_t iCapacity,
	size_t iMask,
	volatile uint32* pClosed,
	volatile uint32* pTail,
	ptr const* pItems,
	size_t iCount
)
{
	for ( ;; ) {
		uint32 iTail;
		size_t iReady;
		int32 iDiff = 0;

		if ( __xrtAtomic32LoadValue(pClosed, XMEMORY_ACQUIRE) != 0u ) {
			return __xrtQueueBatchResult(XQUEUE_CLOSED, 0);
		}
		iTail = __xrtAtomic32LoadValue(pTail, XMEMORY_RELAXED);
		iReady = __xrtQueueSequenceReady(pSlots, iMask, iTail, 0u, iCount, &iDiff);
		if ( iReady == 0 ) {
			if ( iDiff < 0 ) {
				return __xrtQueueBatchResult(XQUEUE_FULL, 0);
			}
			if ( !__xrtQueueSequenceRetry(pTail, &pSlots[iTail & iMask], iTail, 0u) ) {
				return __xrtQueueBatchResult(XQUEUE_ERROR, 0);
			}
			continue;
		}
		if (
			!__xrtQueueItemsValid(
				pQueue,
				iQueueSize,
				pSlots,
				iCapacity * sizeof(xqueueslot),
				pItems,
				iReady
			)
		) {
			return __xrtQueueBatchResult(XQUEUE_ERROR, 0);
		}
		if (
			__xrtAtomic32CompareValue(
				pTail,
				iTail,
				iTail + (uint32)iReady,
				XMEMORY_RELAXED,
				XMEMORY_RELAXED
			) == iTail
		) {
			for ( size_t i = 0; i < iReady; i++ ) {
				uint32 iPosition = iTail + (uint32)i;
				xqueueslot* pSlot = &pSlots[iPosition & iMask];

				pSlot->Item = pItems[i];
				__xrtAtomic32StoreValue(
					&pSlot->Sequence.Value,
					iPosition + 1u,
					XMEMORY_RELEASE
				);
			}
			return __xrtQueueBatchResult(XQUEUE_OK, iReady);
		}
		__xrtAtomicPause();
	}
}



/* 按 32 位回绕计算游标差。并发查询以容量为限，独占重置保留完整差值。 */
size_t __xrtQueueSequenceCount(
	const xqueuecursor32* pHead,
	const xqueuecursor32* pTail,
	size_t iLimit
)
{
	uint32 iHead = __xrtAtomic32LoadValue(&pHead->Position.Value, XMEMORY_ACQUIRE);
	uint32 iTail = __xrtAtomic32LoadValue(&pTail->Position.Value, XMEMORY_ACQUIRE);
	size_t iCount = (uint32)(iTail - iHead);

	return iCount < iLimit ? iCount : iLimit;
}

#endif

#endif
