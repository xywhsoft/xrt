#include "../internal/xrt_stack.h"



#if defined(XRT_FEATURE_FIXED_STACK)

/* 检查固定栈公开状态是否自洽。 */
static bool __xrtFixedStackValid(const xfixedstack* pStack)
{
	if ( pStack == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( !pStack->Data || !pStack->ItemSize || !pStack->Capacity ||
		 pStack->Count > pStack->Capacity ||
		 (pStack->Allocation && pStack->Allocation != pStack->Data) ) goto invalid;

	/* TCC 已用除法判断乘法溢出，直接按剩余地址空间计算上限。 */
	#if defined(__TINYC__) && SIZE_MAX == UINTPTR_MAX
		if ( pStack->Capacity > (UINTPTR_MAX - (uintptr_t)pStack->Data) / pStack->ItemSize ) goto invalid;
	#else
		if ( pStack->Capacity > SIZE_MAX / pStack->ItemSize ||
			 pStack->Capacity * pStack->ItemSize > UINTPTR_MAX - (uintptr_t)pStack->Data ) goto invalid;
	#endif
	return true;

invalid:
	__xrtErrorSetInvalidState();
	return false;
}



/* 外部来源和完整活动元素都可压栈，输出还必须避开栈结构。 */
static inline bool __xrtFixedStackItemValid(const xfixedstack* pStack, const void* pItem, bool bOutput)
{
	uintptr_t iData = (uintptr_t)pStack->Data;
	uintptr_t iItem = (uintptr_t)pItem;
	size_t iSize = pStack->ItemSize;

	if ( !pItem || iSize > UINTPTR_MAX - iItem ) goto invalid;
	if ( bOutput && iItem < (uintptr_t)(pStack + 1) && iItem + iSize > (uintptr_t)pStack ) goto invalid;

	/* 栈外区间不重叠。内部来源只允许完整活动元素，必定位于新增槽之前。 */
	if ( iItem >= iData + pStack->Capacity * iSize || iItem + iSize <= iData ) return true;
	if ( !bOutput && iItem >= iData && iItem + iSize <= iData + pStack->Count * iSize &&
		 (iItem - iData) % iSize == 0 ) return true;

invalid:
	__xrtErrorSetInvalidArgument();
	return false;
}



/* 在调用方缓冲上初始化固定容量栈。 */
XRT_API bool xrtFixedStackInit(
	xfixedstack* pStack,
	ptr pMemory,
	size_t iMemorySize,
	size_t iItemSize
)
{
	uintptr_t iMemory = (uintptr_t)pMemory;
	uintptr_t iStack = (uintptr_t)pStack;

	/* 末尾不足一个元素的字节也属于调用方缓冲，先检查整个区间再计算容量。 */
	if ( !pStack || !pMemory || !iItemSize || iMemorySize < iItemSize ||
		 iMemorySize > UINTPTR_MAX - iMemory || iStack > UINTPTR_MAX - sizeof(*pStack) ||
		 (iMemory < iStack + sizeof(*pStack) && iStack < iMemory + iMemorySize) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}

	pStack->Data = (bytes)pMemory;
	pStack->Allocation = NULL;
	pStack->ItemSize = iItemSize;
	pStack->Count = 0;
	pStack->Capacity = iMemorySize / iItemSize;
	return true;
}



/* 创建拥有固定容量缓冲的栈。 */
XRT_API xfixedstack* xrtFixedStackCreate(size_t iCapacity, size_t iItemSize)
{
	xfixedstack* pStack;
	ptr pMemory;
	size_t iBytes;

	if ( (iCapacity == 0) || (iItemSize == 0) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( iCapacity > (SIZE_MAX / iItemSize) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	iBytes = iCapacity * iItemSize;
	pStack = (xfixedstack*)xrtMalloc(sizeof(xfixedstack));
	if ( pStack == NULL ) {
		return NULL;
	}
	pMemory = xrtMalloc(iBytes);
	if ( pMemory == NULL ) {
		xrtFree(pStack);
		return NULL;
	}
	if ( !xrtFixedStackInit(pStack, pMemory, iBytes, iItemSize) ) {
		xrtFree(pMemory);
		xrtFree(pStack);
		return NULL;
	}
	pStack->Allocation = pMemory;
	return pStack;
}



/* 释放创建时取得的固定缓冲，但不释放栈结构。 */
XRT_API void xrtFixedStackUnit(xfixedstack* pStack)
{
	if ( pStack == NULL ) {
		return;
	}

	xrtFree(pStack->Allocation);
	memset(pStack, 0, sizeof(xfixedstack));
}



/* 释放固定缓冲和创建的栈结构。 */
XRT_API void xrtFixedStackDestroy(xfixedstack* pStack)
{
	if ( pStack == NULL ) {
		return;
	}

	xrtFixedStackUnit(pStack);
	xrtFree(pStack);
}



/* 清空栈内容并保留固定容量。 */
XRT_API void xrtFixedStackClear(xfixedstack* pStack)
{
	if ( !__xrtFixedStackValid(pStack) ) {
		return;
	}

	pStack->Count = 0;
}



/* 返回剩余可压入元素数量。 */
XRT_API size_t xrtFixedStackSpace(const xfixedstack* pStack)
{
	return __xrtFixedStackValid(pStack) ? pStack->Capacity - pStack->Count : 0;
}



/* 返回指定 0 基位置的可写元素借用地址。 */
XRT_API ptr xrtFixedStackGet(xfixedstack* pStack, size_t iIndex)
{
	if ( !__xrtFixedStackValid(pStack) ) {
		return NULL;
	}
	if ( iIndex >= pStack->Count ) {
		__xrtErrorSetRange();
		return NULL;
	}

	return pStack->Data + (iIndex * pStack->ItemSize);
}



/* 返回指定 0 基位置的只读元素借用地址。 */
XRT_API const void* xrtFixedStackConstGet(const xfixedstack* pStack, size_t iIndex)
{
	if ( !__xrtFixedStackValid(pStack) ) {
		return NULL;
	}
	if ( iIndex >= pStack->Count ) {
		__xrtErrorSetRange();
		return NULL;
	}

	return pStack->Data + (iIndex * pStack->ItemSize);
}



/* 取得一个未初始化栈顶槽，栈满时失败。 */
XRT_API ptr xrtFixedStackAdd(xfixedstack* pStack)
{
	ptr pItem;

	if ( !__xrtFixedStackValid(pStack) ) {
		return NULL;
	}
	if ( pStack->Count == pStack->Capacity ) {
		__xrtErrorSetAgain();
		return NULL;
	}
	pItem = pStack->Data + (pStack->Count * pStack->ItemSize);
	pStack->Count++;
	return pItem;
}



/* 复制一个元素压入固定栈。 */
XRT_API bool xrtFixedStackPush(xfixedstack* pStack, const void* pItem)
{
	ptr pTarget;

	if ( !__xrtFixedStackValid(pStack) || !__xrtFixedStackItemValid(pStack, pItem, false) ) {
		return false;
	}
	if ( pStack->Count == pStack->Capacity ) {
		__xrtErrorSetAgain();
		return false;
	}
	pTarget = pStack->Data + (pStack->Count * pStack->ItemSize);
	memcpy(pTarget, pItem, pStack->ItemSize);
	pStack->Count++;
	return true;
}



/* 弹出栈顶元素，并可把内容复制到外部输出缓冲。 */
XRT_API bool xrtFixedStackPop(xfixedstack* pStack, ptr pItem)
{
	if ( !__xrtFixedStackValid(pStack) ) {
		return false;
	}
	if ( pStack->Count == 0 ) {
		__xrtErrorSetRange();
		return false;
	}
	if ( pItem != NULL ) {
		if ( !__xrtFixedStackItemValid(pStack, pItem, true) ) return false;
		memcpy(
			pItem,
			pStack->Data + ((pStack->Count - 1u) * pStack->ItemSize),
			pStack->ItemSize
		);
	}
	pStack->Count--;
	return true;
}



/* 返回距栈顶指定深度的可写元素，深度 0 表示栈顶。 */
XRT_API ptr xrtFixedStackPeek(xfixedstack* pStack, size_t iDepth)
{
	if ( !__xrtFixedStackValid(pStack) ) {
		return NULL;
	}
	if ( iDepth >= pStack->Count ) {
		__xrtErrorSetRange();
		return NULL;
	}

	return pStack->Data + ((pStack->Count - iDepth - 1u) * pStack->ItemSize);
}



/* 返回距栈顶指定深度的只读元素，深度 0 表示栈顶。 */
XRT_API const void* xrtFixedStackConstPeek(const xfixedstack* pStack, size_t iDepth)
{
	if ( !__xrtFixedStackValid(pStack) ) {
		return NULL;
	}
	if ( iDepth >= pStack->Count ) {
		__xrtErrorSetRange();
		return NULL;
	}

	return pStack->Data + ((pStack->Count - iDepth - 1u) * pStack->ItemSize);
}



/* 返回可写栈顶元素借用地址。 */
XRT_API ptr xrtFixedStackTop(xfixedstack* pStack)
{
	return xrtFixedStackPeek(pStack, 0);
}



/* 返回只读栈顶元素借用地址。 */
XRT_API const void* xrtFixedStackConstTop(const xfixedstack* pStack)
{
	return xrtFixedStackConstPeek(pStack, 0);
}

#endif
