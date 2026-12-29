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



/* 计算单个数据块的完整分配尺寸，失败时不修改错误状态。 */
static bool __xrtBlockStackAllocationSize(
	size_t iItemSize,
	size_t iAlignment,
	size_t iBlockItems,
	size_t* pAllocationSize
)
{
	size_t iBlockBytes;
	size_t iOverhead;

	if (
		(iItemSize == 0) ||
		(iAlignment == 0) ||
		(iBlockItems == 0)
	) {
		return false;
	}
	if ( iBlockItems > (SIZE_MAX / iItemSize) ) {
		return false;
	}
	iBlockBytes = iBlockItems * iItemSize;
	if ( (iAlignment - 1u) > (SIZE_MAX - sizeof(xblockstackblock)) ) {
		return false;
	}
	iOverhead = sizeof(xblockstackblock) + (iAlignment - 1u);
	if ( iBlockBytes > (SIZE_MAX - iOverhead) ) {
		return false;
	}
	if ( pAllocationSize != NULL ) {
		*pAllocationSize = iOverhead + iBlockBytes;
	}

	return true;
}



/* 验证每块布局可以安全分配并保持所有元素对齐。 */
static bool __xrtBlockStackLayoutValid(
	size_t iItemSize,
	size_t iAlignment,
	size_t iBlockItems
)
{
	if (
		(iItemSize == 0) ||
		(iAlignment == 0) ||
		((iAlignment & (iAlignment - 1u)) != 0) ||
		((iItemSize & (iAlignment - 1u)) != 0) ||
		(iBlockItems == 0)
	) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if (
		!__xrtBlockStackAllocationSize(
			iItemSize,
			iAlignment,
			iBlockItems,
			NULL
		)
	) {
		__xrtErrorSetSizeOverflow();
		return false;
	}

	return true;
}



/* 检查分块栈公开摘要和块索引数组是否自洽。 */
static bool __xrtBlockStackValid(const xblockstack* pStack)
{
	size_t iCapacity;

	if ( pStack == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if (
		(pStack->ItemSize == 0) ||
		(pStack->Alignment == 0) ||
		((pStack->Alignment & (pStack->Alignment - 1u)) != 0) ||
		((pStack->ItemSize & (pStack->Alignment - 1u)) != 0) ||
		(pStack->BlockItems == 0) ||
		(pStack->Blocks.ItemSize != sizeof(xblockstackblock*))
	) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if (
		!__xrtBlockStackAllocationSize(
			pStack->ItemSize,
			pStack->Alignment,
			pStack->BlockItems,
			NULL
		)
	) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if ( !__xrtArrayValid(&pStack->Blocks) ) {
		return false;
	}
	if ( pStack->Blocks.Count > (SIZE_MAX / pStack->BlockItems) ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	iCapacity = pStack->Blocks.Count * pStack->BlockItems;
	if ( (pStack->Capacity != iCapacity) || (pStack->Count > iCapacity) ) {
		__xrtErrorSetInvalidState();
		return false;
	}

	return true;
}



/* 验证一个块头和其过对齐数据地址仍然匹配分配布局。 */
static bool __xrtBlockStackBlockValid(
	const xblockstack* pStack,
	const xblockstackblock* pBlock
)
{
	uintptr_t iData;

	if ( pBlock == NULL ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if ( (uintptr_t)pBlock > (UINTPTR_MAX - sizeof(xblockstackblock)) ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	iData = (uintptr_t)pBlock + sizeof(xblockstackblock);
	if ( iData > (UINTPTR_MAX - (pStack->Alignment - 1u)) ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	iData = (iData + (pStack->Alignment - 1u)) &
		~((uintptr_t)pStack->Alignment - 1u);
	if ( (uintptr_t)pBlock->Data != iData ) {
		__xrtErrorSetInvalidState();
		return false;
	}

	return true;
}



/* 分配一个包含管理头和过对齐元素区的数据块。 */
static xblockstackblock* __xrtBlockStackBlockCreate(const xblockstack* pStack, size_t iAllocationSize)
{
	xblockstackblock* pBlock;
	uintptr_t iData;

	pBlock = (xblockstackblock*)xrtMalloc(iAllocationSize);
	if ( pBlock == NULL ) {
		return NULL;
	}
	if ( (uintptr_t)pBlock > (UINTPTR_MAX - sizeof(xblockstackblock)) ) {
		xrtFree(pBlock);
		__xrtErrorSetInvalidState();
		return NULL;
	}
	iData = (uintptr_t)pBlock + sizeof(xblockstackblock);
	if ( iData > (UINTPTR_MAX - (pStack->Alignment - 1u)) ) {
		xrtFree(pBlock);
		__xrtErrorSetInvalidState();
		return NULL;
	}
	iData = (iData + (pStack->Alignment - 1u)) &
		~((uintptr_t)pStack->Alignment - 1u);
	pBlock->Next = NULL;
	pBlock->Data = (bytes)iData;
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
	size_t iAllocationSize;

	/* 每块至少占用完整的分配大小和一个索引槽，先排除总字节数溢出。 */
	if ( !__xrtBlockStackAllocationSize(pStack->ItemSize, pStack->Alignment,
			pStack->BlockItems, &iAllocationSize) ||
		 iAllocationSize > SIZE_MAX - sizeof(*pSlots) ||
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
	size_t iOffset = iIndex % pStack->BlockItems;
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
		!__xrtBlockStackLayoutValid(iItemSize, iAlignment, iBlockItems)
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

	if ( !__xrtBlockStackLayoutValid(iItemSize, iAlignment, iBlockItems) ) {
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
