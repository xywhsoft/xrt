#include "../internal/xrt_block_stack.h"



#if defined(XRT_FEATURE_BLOCK_STACK)

/* 从元素大小推导不超过常规堆对齐的默认元素对齐。 */
static size_t __xrtBlockStackDefaultAlignment(size_t iItemSize)
{
	size_t iAlignment = 1;

	while (
		(iAlignment < XRT_ARRAY_ALIGNMENT_DEFAULT) &&
		((iItemSize & (iAlignment * 2u - 1u)) == 0)
	) {
		iAlignment *= 2u;
	}

	return iAlignment;
}



/* 按目标块字节数推导默认块元素数，并限制小元素的块深度。 */
static size_t __xrtBlockStackDefaultItems(size_t iItemSize)
{
	size_t iBlockItems = XRT_BLOCK_STACK_BYTES_DEFAULT / iItemSize;

	if ( iBlockItems == 0 ) {
		return 1;
	}
	if ( iBlockItems > XRT_BLOCK_STACK_ITEMS_MAX ) {
		return XRT_BLOCK_STACK_ITEMS_MAX;
	}

	return iBlockItems;
}



/* 初始化时区分参数和尺寸错误，运行时遇到相同问题表示公开状态损坏。 */
static bool __xrtBlockStackLayoutValid(
	size_t iItemSize,
	size_t iAlignment,
	size_t iBlockItems,
	bool bInit
)
{
	size_t iMask = iAlignment - 1u;

	if ( !iItemSize || !iBlockItems || !iAlignment ||
		 (iAlignment & iMask) || (iItemSize & iMask) ) {
		if ( bInit ) __xrtErrorSetInvalidArgument();
		else __xrtErrorSetInvalidState();
		return false;
	}

	/* 对齐值是二次幂，块头与最多 iMask 字节的填充相加不会回绕。 */
	if ( iBlockItems > SIZE_MAX / iItemSize ||
		 iBlockItems * iItemSize > SIZE_MAX - sizeof(xblockstackblock) - iMask ) {
		if ( bInit ) __xrtErrorSetSizeOverflow();
		else __xrtErrorSetInvalidState();
		return false;
	}
	return true;
}



/* 检查分块栈公开摘要和块索引数组是否自洽。 */
static bool __xrtBlockStackValid(const xblockstack* pStack)
{
	if ( pStack == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( !__xrtBlockStackLayoutValid(pStack->ItemSize, pStack->Alignment,
			pStack->BlockItems, false) ) return false;
	if ( pStack->Blocks.ItemSize != sizeof(xblockstackblock*) ||
		 pStack->Blocks.Count > SIZE_MAX / pStack->BlockItems ||
		 pStack->Capacity != pStack->Blocks.Count * pStack->BlockItems ||
		 pStack->Count > pStack->Capacity ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	return __xrtArrayValid(&pStack->Blocks);
}



/* 对已验证的布局，计算块头之后第一个满足对齐要求的数据地址。 */
static inline bytes __xrtBlockStackData(const xblockstackblock* pBlock, size_t iAlignment)
{
	uintptr_t iMask = iAlignment - 1u;
	uintptr_t iBase = (uintptr_t)pBlock;

	if ( !pBlock || iBase > UINTPTR_MAX - sizeof(*pBlock) - iMask ) return NULL;
	return (bytes)((iBase + sizeof(*pBlock) + iMask) & ~iMask);
}



/* 验证一个块头和其过对齐数据地址仍然匹配分配布局。 */
static bool __xrtBlockStackBlockValid(
	const xblockstack* pStack,
	const xblockstackblock* pBlock
)
{
	bytes pData = __xrtBlockStackData(pBlock, pStack->Alignment);

	if ( !pData || pBlock->Data != pData ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	return true;
}



/* 分配一个包含管理头和过对齐元素区的数据块。 */
static xblockstackblock* __xrtBlockStackBlockCreate(const xblockstack* pStack, size_t iAllocationSize)
{
	xblockstackblock* pBlock = (xblockstackblock*)xrtMalloc(iAllocationSize);
	bytes pData;

	if ( pBlock == NULL ) return NULL;
	pData = __xrtBlockStackData(pBlock, pStack->Alignment);
	if ( !pData ) {
		xrtFree(pBlock);
		__xrtErrorSetInvalidState();
		return NULL;
	}
	pBlock->Next = NULL;
	pBlock->Data = pData;
	return pBlock;
}



/* 释放尚未提交到块索引的临时块链。 */
static void __xrtBlockStackBlockListFree(xblockstackblock* pBlock)
{
	while ( pBlock != NULL ) {
		xblockstackblock* pNext = pBlock->Next;

		xrtFree(pBlock);
		pBlock = pNext;
	}
}



/* 向上取整，不在容量上叠加可能回绕的偏移。 */
static size_t __xrtBlockStackBlockCount(const xblockstack* pStack, size_t iCapacity)
{
	return iCapacity ? (iCapacity - 1u) / pStack->BlockItems + 1u : 0;
}



/* 一次提交所有新增块，返回第一个新槽。压栈扩容时可同时复制元素。 */
static ptr __xrtBlockStackGrow(xblockstack* pStack, size_t iTargetBlocks, const void* pItem)
{
	xblockstackblock* pHead = NULL;
	xblockstackblock** ppNext = &pHead;
	xblockstackblock** pSlots;
	size_t iAddBlocks = iTargetBlocks - pStack->Blocks.Count;
	size_t iAllocationSize = sizeof(xblockstackblock) + (pStack->Alignment - 1u) +
		pStack->BlockItems * pStack->ItemSize;

	/* 每块至少占用完整的分配大小和一个索引槽，先排除总字节数溢出。 */
	if ( iAllocationSize > SIZE_MAX - sizeof(*pSlots) ||
		 iTargetBlocks > SIZE_MAX / (iAllocationSize + sizeof(*pSlots)) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}

	/* 先取得所有数据块，任何失败都不会触及原栈。 */
	for ( size_t i = 0; i < iAddBlocks; i++ ) {
		xblockstackblock* pBlock = __xrtBlockStackBlockCreate(pStack, iAllocationSize);

		if ( pBlock == NULL ) {
			__xrtBlockStackBlockListFree(pHead);
			return NULL;
		}
		*ppNext = pBlock;
		ppNext = &pBlock->Next;
	}

	/* 来源可能是栈的容量或块数，扩展索引和更新容量前先复制。 */
	if ( pItem != NULL ) memcpy(pHead->Data, pItem, pStack->ItemSize);
	pSlots = (xblockstackblock**)__xrtArrayAddValid(&pStack->Blocks, iAddBlocks);
	if ( pSlots == NULL ) {
		__xrtBlockStackBlockListFree(pHead);
		return NULL;
	}

	/* 预留完成后只做不会失败的块链提交。 */
	for ( size_t i = 0; i < iAddBlocks; i++ ) {
		xblockstackblock* pBlock = pHead;

		pHead = pBlock->Next;
		pBlock->Next = NULL;
		pSlots[i] = pBlock;
	}
	pStack->Capacity = iTargetBlocks * pStack->BlockItems;
	return pSlots[0]->Data;
}



/* 在栈状态和索引已经验证后返回元素地址。 */
static ptr __xrtBlockStackAtValid(const xblockstack* pStack, size_t iIndex)
{
	xblockstackblock* const* pBlocks =
		(xblockstackblock* const*)pStack->Blocks.Data;
	size_t iBlock = iIndex / pStack->BlockItems;
	size_t iOffset = iIndex - iBlock * pStack->BlockItems;
	xblockstackblock* pBlock = pBlocks[iBlock];

	if ( !__xrtBlockStackBlockValid(pStack, pBlock) ) {
		return NULL;
	}

	return pBlock->Data + (iOffset * pStack->ItemSize);
}



/* 验证栈和索引后返回指定活动元素的只读借用地址。 */
static const void* __xrtBlockStackGet(
	const xblockstack* pStack,
	size_t iIndex
)
{
	if ( !__xrtBlockStackValid(pStack) ) {
		return NULL;
	}
	if ( iIndex >= pStack->Count ) {
		__xrtErrorSetRange();
		return NULL;
	}

	return __xrtBlockStackAtValid(pStack, iIndex);
}



/* 验证栈和深度后返回指定活动元素的只读借用地址。 */
static const void* __xrtBlockStackPeek(
	const xblockstack* pStack,
	size_t iDepth
)
{
	if ( !__xrtBlockStackValid(pStack) ) {
		return NULL;
	}
	if ( iDepth >= pStack->Count ) {
		__xrtErrorSetRange();
		return NULL;
	}

	return __xrtBlockStackAtValid(
		pStack,
		pStack->Count - iDepth - 1u
	);
}



/* 使用自动块尺寸初始化默认对齐分块栈。 */
XRT_API bool xrtBlockStackInit(xblockstack* pStack, size_t iItemSize)
{
	if ( iItemSize == 0 ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}

	return xrtBlockStackInitLayout(
		pStack,
		iItemSize,
		__xrtBlockStackDefaultAlignment(iItemSize),
		__xrtBlockStackDefaultItems(iItemSize)
	);
}



/* 使用指定元素对齐和每块元素数初始化分块栈。 */
XRT_API bool xrtBlockStackInitLayout(
	xblockstack* pStack,
	size_t iItemSize,
	size_t iAlignment,
	size_t iBlockItems
)
{
	if (
		(pStack == NULL) ||
		!__xrtBlockStackLayoutValid(iItemSize, iAlignment, iBlockItems, true)
	) {
		if ( pStack == NULL ) {
			__xrtErrorSetInvalidArgument();
		}
		return false;
	}

	memset(pStack, 0, sizeof(xblockstack));
	if ( !xrtArrayInit(&pStack->Blocks, sizeof(xblockstackblock*)) ) {
		return false;
	}
	pStack->ItemSize = iItemSize;
	pStack->BlockItems = iBlockItems;
	pStack->Alignment = iAlignment;
	return true;
}



/* 创建使用自动块尺寸的默认对齐分块栈。 */
XRT_API xblockstack* xrtBlockStackCreate(size_t iItemSize)
{
	if ( iItemSize == 0 ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}

	return xrtBlockStackCreateLayout(
		iItemSize,
		__xrtBlockStackDefaultAlignment(iItemSize),
		__xrtBlockStackDefaultItems(iItemSize)
	);
}



/* 创建使用指定元素对齐和每块元素数的分块栈。 */
XRT_API xblockstack* xrtBlockStackCreateLayout(
	size_t iItemSize,
	size_t iAlignment,
	size_t iBlockItems
)
{
	xblockstack* pStack;

	if ( !__xrtBlockStackLayoutValid(iItemSize, iAlignment, iBlockItems, true) ) {
		return NULL;
	}
	pStack = (xblockstack*)xrtMalloc(sizeof(xblockstack));
	if ( pStack == NULL ) {
		return NULL;
	}
	if (
		!xrtBlockStackInitLayout(
			pStack,
			iItemSize,
			iAlignment,
			iBlockItems
		)
	) {
		xrtFree(pStack);
		return NULL;
	}

	return pStack;
}



/* 释放全部数据块和块索引，但不释放栈结构。 */
XRT_API void xrtBlockStackUnit(xblockstack* pStack)
{
	xblockstackblock** pBlocks;

	if ( pStack == NULL ) {
		return;
	}
	pBlocks = (xblockstackblock**)pStack->Blocks.Data;
	for ( size_t i = 0; i < pStack->Blocks.Count; i++ ) {
		xrtFree(pBlocks[i]);
	}
	xrtArrayUnit(&pStack->Blocks);
	memset(pStack, 0, sizeof(xblockstack));
}



/* 释放分块栈全部资源和创建的栈结构。 */
XRT_API void xrtBlockStackDestroy(xblockstack* pStack)
{
	if ( pStack == NULL ) {
		return;
	}

	xrtBlockStackUnit(pStack);
	xrtFree(pStack);
}



/* 清空分块栈并保留已经分配的数据块。 */
XRT_API void xrtBlockStackClear(xblockstack* pStack)
{
	if ( !__xrtBlockStackValid(pStack) ) {
		return;
	}

	pStack->Count = 0;
}



/* 保证分块栈至少具有指定元素容量，失败时保持原状态。 */
XRT_API bool xrtBlockStackReserve(xblockstack* pStack, size_t iCapacity)
{
	if ( !__xrtBlockStackValid(pStack) ) {
		return false;
	}

	if ( iCapacity <= pStack->Capacity ) return true;
	return __xrtBlockStackGrow(pStack, __xrtBlockStackBlockCount(pStack, iCapacity), NULL) != NULL;
}



/* 释放当前深度不再需要的数据块，保留轻量块索引缓存。 */
XRT_API bool xrtBlockStackTrim(xblockstack* pStack)
{
	xblockstackblock** pBlocks;
	size_t iNeededBlocks;

	if ( !__xrtBlockStackValid(pStack) ) {
		return false;
	}
	iNeededBlocks = __xrtBlockStackBlockCount(pStack, pStack->Count);
	pBlocks = (xblockstackblock**)pStack->Blocks.Data;

	/* 先验证所有待释放块，避免损坏状态下释放部分资源。 */
	for ( size_t i = iNeededBlocks; i < pStack->Blocks.Count; i++ ) {
		if ( !__xrtBlockStackBlockValid(pStack, pBlocks[i]) ) {
			return false;
		}
	}
	for ( size_t i = iNeededBlocks; i < pStack->Blocks.Count; i++ ) {
		xrtFree(pBlocks[i]);
		pBlocks[i] = NULL;
	}
	pStack->Blocks.Count = iNeededBlocks;
	pStack->Capacity = iNeededBlocks * pStack->BlockItems;
	return true;
}



/* 返回指定 0 基位置的可写元素借用地址。 */
XRT_API ptr xrtBlockStackGet(xblockstack* pStack, size_t iIndex)
{
	return (ptr)__xrtBlockStackGet(pStack, iIndex);
}



/* 返回指定 0 基位置的只读元素借用地址。 */
XRT_API const void* xrtBlockStackConstGet(const xblockstack* pStack, size_t iIndex)
{
	return __xrtBlockStackGet(pStack, iIndex);
}



/* 满栈时只需新增一块。新槽已经定位，无需再按索引查找。 */
static ptr __xrtBlockStackGrowOne(xblockstack* pStack, const void* pItem)
{
	ptr pTarget;

	if ( pStack->Count == SIZE_MAX ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	pTarget = __xrtBlockStackGrow(pStack, pStack->Blocks.Count + 1u, pItem);
	if ( pTarget != NULL ) pStack->Count++;
	return pTarget;
}



/* 取得一个未初始化栈顶槽，既有活动元素地址保持稳定。 */
XRT_API ptr xrtBlockStackAdd(xblockstack* pStack)
{
	ptr pTarget;

	if ( !__xrtBlockStackValid(pStack) ) return NULL;
	if ( pStack->Count == pStack->Capacity ) return __xrtBlockStackGrowOne(pStack, NULL);

	pTarget = __xrtBlockStackAtValid(pStack, pStack->Count);
	if ( pTarget != NULL ) pStack->Count++;
	return pTarget;
}



/* 浅复制一个完整元素压入分块栈。 */
XRT_API bool xrtBlockStackPush(xblockstack* pStack, const void* pItem)
{
	ptr pTarget;

	if ( !__xrtBlockStackValid(pStack) ) return false;
	if ( pItem == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( pStack->Count == pStack->Capacity ) return __xrtBlockStackGrowOne(pStack, pItem) != NULL;

	pTarget = __xrtBlockStackAtValid(pStack, pStack->Count);
	if ( pTarget == NULL ) return false;
	memmove(pTarget, pItem, pStack->ItemSize);
	pStack->Count++;
	return true;
}



/* 弹出栈顶元素，并可把内容复制到外部输出缓冲。 */
XRT_API bool xrtBlockStackPop(xblockstack* pStack, ptr pItem)
{
	ptr pTop;

	if ( !__xrtBlockStackValid(pStack) ) {
		return false;
	}
	if ( pStack->Count == 0 ) {
		__xrtErrorSetRange();
		return false;
	}
	pTop = __xrtBlockStackAtValid(pStack, pStack->Count - 1u);
	if ( pTop == NULL ) {
		return false;
	}
	if ( pItem != NULL ) {
		/* 常数时间排除栈结构和块索引，数据块仍由调用方保证不重叠。 */
		uintptr_t iStart = (uintptr_t)pItem;
		uintptr_t iEnd = iStart + pStack->ItemSize;
		uintptr_t iIndex = (uintptr_t)pStack->Blocks.Data;

		if ( !__xrtRangeValid(pItem, pStack->ItemSize) ||
			 (iStart < (uintptr_t)(pStack + 1) && iEnd > (uintptr_t)pStack) ||
			 (iStart < iIndex + pStack->Blocks.Capacity * sizeof(xblockstackblock*) && iEnd > iIndex) ) {
			__xrtErrorSetInvalidArgument();
			return false;
		}
		memmove(pItem, pTop, pStack->ItemSize);
	}
	pStack->Count--;
	return true;
}



/* 返回距栈顶指定深度的可写元素，深度 0 表示栈顶。 */
XRT_API ptr xrtBlockStackPeek(xblockstack* pStack, size_t iDepth)
{
	return (ptr)__xrtBlockStackPeek(pStack, iDepth);
}



/* 返回距栈顶指定深度的只读元素，深度 0 表示栈顶。 */
XRT_API const void* xrtBlockStackConstPeek(const xblockstack* pStack, size_t iDepth)
{
	return __xrtBlockStackPeek(pStack, iDepth);
}



/* 返回可写栈顶元素借用地址。 */
XRT_API ptr xrtBlockStackTop(xblockstack* pStack)
{
	return xrtBlockStackPeek(pStack, 0);
}



/* 返回只读栈顶元素借用地址。 */
XRT_API const void* xrtBlockStackConstTop(const xblockstack* pStack)
{
	return xrtBlockStackConstPeek(pStack, 0);
}

#endif
