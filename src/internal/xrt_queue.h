#ifndef XRT_INTERNAL_QUEUE_H
#define XRT_INTERNAL_QUEUE_H

#include "xrt_atomic.h"



#if defined(XRT_FEATURE_QUEUE)

/* 仅传入无副作用的容量值，避免 TinyCC 在每次入队、出队时调用短函数。 */
#define __xrtQueueCapacityValid(Capacity, Minimum) \
	((Capacity) >= (Minimum) && (Capacity) <= XRT_QUEUE_MAX_CAPACITY && \
	 ((Capacity) & ((Capacity) - 1u)) == 0)



/* 检查队列和环形存储的地址范围均不回绕且互不重叠。 */
static inline bool __xrtQueueStorageDisjoint(
	const void* pQueue,
	size_t iQueueSize,
	const void* pStorage,
	size_t iBytes
)
{
	uintptr_t iQueue = (uintptr_t)pQueue;
	uintptr_t iStorage = (uintptr_t)pStorage;

	return
		(iQueue <= (UINTPTR_MAX - iQueueSize)) &&
		(iStorage <= (UINTPTR_MAX - iBytes)) &&
		((iQueue >= (iStorage + iBytes)) || (iStorage >= (iQueue + iQueueSize)));
}



/* 验证外部环，失败时清零队列对象。成功时由初始化函数清零。 */
bool __xrtQueuePrepareBuffer(
	void* pQueue,
	size_t iQueueSize,
	const void* pStorage,
	size_t iCapacity,
	size_t iMinimum,
	size_t iItemSize
);



/* 构造批量操作结果。 */
static inline xqueuebatchresult __xrtQueueBatchResult(
	xqueueresult iResult,
	size_t iCount
)
{
	xqueuebatchresult Result;

	Result.Result = iResult;
	Result.Count = iCount;
	return Result;
}



/* 队列与环形存储均已验证，实际读写的指针数不超过环容量。 */
static inline bool __xrtQueueItemsValid(
	const void* pQueue,
	size_t iQueueSize,
	const void* pStorage,
	size_t iStorageSize,
	const void* pItems,
	size_t iCount
)
{
	uintptr_t iItems = (uintptr_t)pItems;
	uintptr_t iEnd;
	uintptr_t iQueue = (uintptr_t)pQueue;
	uintptr_t iStorage = (uintptr_t)pStorage;
	size_t iBytes = iCount * sizeof(ptr);

	if (
		(pItems == NULL) ||
		((iItems & (sizeof(ptr) - 1u)) != 0) ||
		(iItems > (UINTPTR_MAX - iBytes))
	) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	iEnd = iItems + iBytes;
	if (
		((iItems < (iQueue + iQueueSize)) && (iQueue < iEnd)) ||
		((iItems < (iStorage + iStorageSize)) && (iStorage < iEnd))
	) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	return true;
}



#if defined(XRT_FEATURE_QUEUE_SPSC) || defined(XRT_FEATURE_QUEUE_MPSC) || defined(XRT_FEATURE_QUEUE_MPMC)

/* 按 32 位回绕计算游标差。并发读先取头游标，数量快照由调用方封顶。 */
static inline uint32 __xrtQueueDistance(const xqueuecursor32* pHead, const xqueuecursor32* pTail)
{
	uint32 iHead = __xrtAtomic32LoadValue(&pHead->Position.Value, XMEMORY_ACQUIRE);
	uint32 iTail = __xrtAtomic32LoadValue(&pTail->Position.Value, XMEMORY_ACQUIRE);

	return (uint32)(iTail - iHead);
}



/* 独占重置时保留完整游标差，区分状态损坏和仍有元素。 */
static inline bool __xrtQueueResetFailed(uint32 iCount, size_t iCapacity)
{
	if ( iCount > iCapacity ) {
		__xrtErrorSetInvalidState();
	} else {
		__xrtErrorSetAgain();
	}
	return false;
}

#endif



#if defined(XRT_FEATURE_QUEUE_MPSC) || defined(XRT_FEATURE_QUEUE_MPMC)

/* 初始化序列槽，使指定空环的每个逻辑位置都可由生产者预留。 */
void __xrtQueueSlotsSetup(xqueueslot* pSlots, size_t iCapacity);



/* 取得至少为二的序列槽环容量。 */
size_t __xrtQueueSequenceCapacity(size_t iCapacity);



/* 分配一个尚未初始化序列号的槽环。 */
xqueueslot* __xrtQueueSlotsAllocate(size_t iCapacity);



/* 调用方已确认队列非空。统一验证槽环布局和所有权，失败时报告状态错误。 */
static inline bool __xrtQueueSlotsValid(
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
		(((uintptr_t)pSlots & (sizeof(ptr) - 1u)) != 0) ||
		((pAllocation != NULL) && (pAllocation != pSlots)) ||
		!__xrtQueueCapacityValid(iCapacity, 2u) ||
		(iCapacity > (SIZE_MAX / sizeof(xqueueslot))) ||
		(iMask != (iCapacity - 1u)) ||
		!__xrtQueueStorageDisjoint(pQueue, iQueueSize, pSlots, iCapacity * sizeof(xqueueslot))
	) {
		__xrtErrorSetInvalidState();
		return false;
	}
	return true;
}



/* 用宏避免 TinyCC 扫描每个槽时额外调用函数。各参数只求值一次，代次差按 32 位回绕。 */
#define __xrtQueueSlotDiff(pSlot, iPosition, iOffset) \
	((int32)(__xrtAtomic32LoadValue(&(pSlot)->Sequence.Value, XMEMORY_ACQUIRE) - \
		((iPosition) + (iOffset))))



/* TinyCC 逐项调用开销较高，少一项即可摊平批量弹出的成本。 */
#if defined(__TINYC__)
	#define XRT_INTERNAL_QUEUE_DISCARD_MIN 3u
#else
	#define XRT_INTERNAL_QUEUE_DISCARD_MIN 4u
#endif



/* 首次弹出成功后丢弃余项。按槽序号判断发布，观察到关闭后重查槽和头游标。
 * 尾游标包含尚未发布的预留槽，只用来选择逐项或批量弹出。 */
#define __xrtQueueDefineDiscardRest(Name, QueueType, TryPop, PopBatch) \
	static size_t Name(QueueType* pQueue) \
	{ \
		ptr pItems[32]; \
		size_t iCount = 0; \
		size_t iBatch; \
		for ( ;; ) { \
			uint32 iHead = __xrtAtomic32LoadValue(&pQueue->Head.Position.Value, XMEMORY_RELAXED); \
			const xqueueslot* pSlot = &pQueue->Slots[iHead & pQueue->Mask]; \
			if ( __xrtQueueSlotDiff(pSlot, iHead, 1u) < 0 ) { \
				if ( !__xrtAtomic32LoadValue(&pQueue->Closed.Value, XMEMORY_ACQUIRE) ) return iCount; \
				if ( __xrtQueueSlotDiff(pSlot, iHead, 1u) < 0 && \
					 __xrtAtomic32LoadValue(&pQueue->Head.Position.Value, XMEMORY_ACQUIRE) == iHead ) return iCount; \
			} \
			uint32 iTail = __xrtAtomic32LoadValue(&pQueue->Tail.Position.Value, XMEMORY_RELAXED); \
			if ( (uint32)(iTail - iHead) >= XRT_INTERNAL_QUEUE_DISCARD_MIN ) break; \
			if ( TryPop(pQueue, pItems) != XQUEUE_OK ) return iCount; \
			iCount++; \
		} \
		while ( (iBatch = PopBatch(pQueue, pItems, sizeof(pItems) / sizeof(pItems[0])).Count) != 0 ) { \
			iCount += iBatch; \
		} \
		return iCount; \
	}



/* 首槽序号超前时，发布它的线程已先推进游标。若游标未变，再读一次
 * 槽和游标，避免将旧快照当作损坏，也避免在损坏的外部槽上永久自旋。 */
static inline bool __xrtQueueSequenceRetry(
	const volatile uint32* pCursor,
	const xqueueslot* pSlot,
	uint32 iPosition,
	uint32 iOffset
)
{
	if (
		__xrtAtomic32LoadValue(pCursor, XMEMORY_RELAXED) != iPosition ||
		__xrtQueueSlotDiff(pSlot, iPosition, iOffset) <= 0 ||
		__xrtAtomic32LoadValue(pCursor, XMEMORY_RELAXED) != iPosition
	) {
		return true;
	}
	__xrtErrorSetInvalidState();
	return false;
}



/* 从当前游标向前检查至多一圈。首槽不可用时，代次差决定流控或重试。 */
static inline size_t __xrtQueueSequenceReady(
	const xqueueslot* pSlots,
	size_t iMask,
	uint32 iStart,
	uint32 iOffset,
	size_t iCount,
	int32* pDiff
)
{
	size_t iLimit = iCount < (iMask + 1u) ? iCount : (iMask + 1u);

	for ( size_t i = 0; i < iLimit; i++ ) {
		uint32 iPosition = iStart + (uint32)i;
		int32 iDiff = __xrtQueueSlotDiff(&pSlots[iPosition & iMask], iPosition, iOffset);

		if ( iDiff != 0 ) {
			*pDiff = iDiff;
			return i;
		}
	}
	return iLimit;
}



/* 取走已独占的连续槽，逐个发布下一圈可用的序号。 */
static inline void __xrtQueueSequenceTake(
	xqueueslot* pSlots,
	size_t iCapacity,
	uint32 iHead,
	ptr* pItems,
	size_t iReady
)
{
	for ( size_t i = 0; i < iReady; i++ ) {
		uint32 iPosition = iHead + (uint32)i;
		xqueueslot* pSlot = &pSlots[iPosition & ((uint32)iCapacity - 1u)];

		pItems[i] = pSlot->Item;
		pSlot->Item = NULL;
		__xrtAtomic32StoreValue(
			&pSlot->Sequence.Value,
			iPosition + (uint32)iCapacity,
			XMEMORY_RELEASE
		);
	}
}



/* 在已经验证的序列槽环上由任意生产者尝试压入一个元素。 */
xqueueresult __xrtQueueSequenceTryPush(
	xqueueslot* pSlots,
	size_t iMask,
	volatile uint32* pClosed,
	volatile uint32* pTail,
	ptr pItem
);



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
);

#endif

#endif

#endif
