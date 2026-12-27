#include "../internal/xrt_array.h"



#if defined(XRT_FEATURE_BUFFER)

/* 映射到字节数组，供扩容及数组操作复用。 */
static bool __xrtBufferAsArray(const xbuffer* pBuffer, xarray* pArray)
{
	if ( pBuffer == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}

	pArray->Data = pBuffer->Data;
	pArray->Allocation = pBuffer->Data;
	pArray->ItemSize = 1u;
	pArray->Count = pBuffer->Size;
	pArray->Capacity = pBuffer->Capacity;
	pArray->Alignment = XRT_ARRAY_ALIGNMENT_DEFAULT;
	return true;
}



/* 字节缓冲的分配起点就是数据起点，容量也就是字节数。 */
static bool __xrtBufferLayoutValid(bytes pData, size_t iSize, size_t iCapacity)
{
	if ( iSize > iCapacity ) return false;
	if ( !iCapacity ) return pData == NULL;
	return ((uintptr_t)pData & (XRT_ARRAY_ALIGNMENT_DEFAULT - 1u)) == 0 &&
		__xrtRangeValid(pData, iCapacity);
}



/* 直接检查公开布局，避免为已有容量内的操作构造数组。 */
static bool __xrtBufferValid(const xbuffer* pBuffer)
{
	if ( !pBuffer ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( !__xrtBufferLayoutValid(pBuffer->Data, pBuffer->Size, pBuffer->Capacity) ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	return true;
}



/* 把数组存储变更同步回公开缓冲布局。 */
static void __xrtBufferSync(xbuffer* pBuffer, const xarray* pArray)
{
	pBuffer->Data = pArray->Data;
	pBuffer->Size = pArray->Count;
	pBuffer->Capacity = pArray->Capacity;
}



/* 只有容量不足时才借用数组的增长策略，失败时不写回。 */
static bool __xrtBufferGrow(
	const xbuffer* pBuffer,
	size_t iNeed,
	bytes* pData,
	size_t* pCapacity
)
{
	xarray tArray;

	if ( !__xrtBufferAsArray(pBuffer, &tArray) ||
		 !__xrtArrayReserveValid(&tArray, iNeed) ) return false;
	*pData = tArray.Data;
	*pCapacity = tArray.Capacity;
	return true;
}



/* 初始化调用方持有的空缓冲。 */
XRT_API bool xrtBufferInit(xbuffer* pBuffer)
{
	if ( pBuffer == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}

	memset(pBuffer, 0, sizeof(xbuffer));
	return true;
}



/* 创建空缓冲。 */
XRT_API xbuffer* xrtBufferCreate(void)
{
	xbuffer* pBuffer = (xbuffer*)xrtMalloc(sizeof(xbuffer));

	if ( pBuffer == NULL ) {
		return NULL;
	}
	(void)xrtBufferInit(pBuffer);
	return pBuffer;
}



/* 释放缓冲持有的连续内存，但不释放缓冲结构。 */
XRT_API void xrtBufferUnit(xbuffer* pBuffer)
{
	if ( pBuffer == NULL ) {
		return;
	}

	xrtFree(pBuffer->Data);
	memset(pBuffer, 0, sizeof(xbuffer));
}



/* 释放缓冲持有的连续内存和缓冲结构。 */
XRT_API void xrtBufferDestroy(xbuffer* pBuffer)
{
	if ( pBuffer == NULL ) {
		return;
	}

	xrtBufferUnit(pBuffer);
	xrtFree(pBuffer);
}



/* 清空有效内容但保留容量。 */
XRT_API void xrtBufferClear(xbuffer* pBuffer)
{
	if ( __xrtBufferValid(pBuffer) ) pBuffer->Size = 0;
}



/* 返回当前有效内容的借用视图。 */
XRT_API xbytesview xrtBufferView(const xbuffer* pBuffer)
{
	if ( !__xrtBufferValid(pBuffer) ) return (xbytesview){ NULL, 0 };
	return (xbytesview){ pBuffer->Data, pBuffer->Size };
}



/* 保证缓冲至少具有指定容量，实际容量可以按几何策略增长。 */
XRT_API bool xrtBufferReserve(xbuffer* pBuffer, size_t iCapacity)
{
	return __xrtBufferValid(pBuffer) &&
		(iCapacity <= pBuffer->Capacity ||
		 __xrtBufferGrow(pBuffer, iCapacity, &pBuffer->Data, &pBuffer->Capacity));
}



/* 调整有效长度，扩展区域全部填零，缩小时保留容量。 */
XRT_API bool xrtBufferResize(xbuffer* pBuffer, size_t iSize)
{
	if ( !xrtBufferReserve(pBuffer, iSize) ) return false;
	if ( iSize > pBuffer->Size ) {
		memset(pBuffer->Data + pBuffer->Size, 0, iSize - pBuffer->Size);
	}
	pBuffer->Size = iSize;
	return true;
}



/* 把容量精确裁剪到有效长度，空缓冲会释放存储。 */
XRT_API bool xrtBufferTrim(xbuffer* pBuffer)
{
	xarray tArray;

	if ( !__xrtBufferAsArray(pBuffer, &tArray) ||
		 !xrtArrayTrim(&tArray) ) {
		return false;
	}
	__xrtBufferSync(pBuffer, &tArray);
	return true;
}



/* 在末尾增加未初始化字节并返回首地址。 */
XRT_API bytes xrtBufferAdd(xbuffer* pBuffer, size_t iSize)
{
	bytes pData;

	if ( !__xrtBufferValid(pBuffer) ) return NULL;
	if ( !iSize ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( iSize > pBuffer->Capacity - pBuffer->Size ) {
		if ( iSize > SIZE_MAX - pBuffer->Size ) {
			__xrtErrorSetSizeOverflow();
			return NULL;
		}
		if ( !__xrtBufferGrow(pBuffer, pBuffer->Size + iSize,
			&pBuffer->Data, &pBuffer->Capacity) ) return NULL;
	}
	pData = pBuffer->Data + pBuffer->Size;
	pBuffer->Size += iSize;
	return pData;
}



/* 在指定位点插入未初始化字节并返回首地址。 */
XRT_API bytes xrtBufferInsertSpace(
	xbuffer* pBuffer,
	size_t iOffset,
	size_t iSize
)
{
	xarray tArray;
	bytes pData;

	if ( !__xrtBufferAsArray(pBuffer, &tArray) ) {
		return NULL;
	}
	pData = (bytes)xrtArrayInsertSpace(&tArray, iOffset, iSize);
	if ( pData == NULL ) {
		return NULL;
	}
	__xrtBufferSync(pBuffer, &tArray);
	return pData;
}



/* 赋值、追加和随机写入共享来源校验与扩容。 */
static bool __xrtBufferWriteBytes(xbuffer* pBuffer, size_t iOffset, cbytes pSource, size_t iSize)
{
	bytes pTarget;
	size_t iEnd, iCapacity;
	uintptr_t iSource, iBase;
	bool bAlias;

	if ( !__xrtBufferValid(pBuffer) ) return false;
	if ( !iSize ) return true;
	if ( !__xrtRangeValid(pSource, iSize) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	pTarget = pBuffer->Data;
	iCapacity = pBuffer->Capacity;
	iSource = (uintptr_t)pSource;
	iBase = (uintptr_t)pTarget;
	/* 两个区间的末地址均已校验，可直接比较半开区间。 */
	bAlias = iCapacity && iSource < iBase + iCapacity && iSource + iSize > iBase;
	if ( bAlias && (iSource < iBase || iSource + iSize > iBase + pBuffer->Size) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( iSize > SIZE_MAX - iOffset ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}

	/* 来源也可能引用缓冲结构的字段，复制完成后再发布新布局。 */
	iEnd = iOffset + iSize;
	if ( iEnd > iCapacity ) {
		if ( !__xrtBufferGrow(pBuffer, iEnd, &pTarget, &iCapacity) ) return false;
		if ( bAlias ) pSource = pTarget + (iSource - iBase);
	}
	if ( iOffset > pBuffer->Size ) {
		memset(pTarget + pBuffer->Size, 0, iOffset - pBuffer->Size);
	}
	memmove(pTarget + iOffset, pSource, iSize);
	pBuffer->Data = pTarget;
	pBuffer->Capacity = iCapacity;
	if ( iEnd > pBuffer->Size ) pBuffer->Size = iEnd;
	return true;
}



/* 用字节视图替换全部有效内容，失败时保留原缓冲。 */
XRT_API bool xrtBufferAssign(xbuffer* pBuffer, xbytesview Data)
{
	if ( !__xrtBufferWriteBytes(pBuffer, 0, Data.Data, Data.Size) ) return false;
	pBuffer->Size = Data.Size;
	return true;
}



/* 复制追加字节视图，允许来源是缓冲自身的有效子视图。 */
XRT_API bool xrtBufferAppend(xbuffer* pBuffer, xbytesview Data)
{
	return __xrtBufferWriteBytes(pBuffer, pBuffer ? pBuffer->Size : 0, Data.Data, Data.Size);
}



/* 追加一个字节。 */
XRT_API bool xrtBufferAppendByte(xbuffer* pBuffer, uint8 iByte)
{
	bytes pTarget = xrtBufferAdd(pBuffer, 1);

	if ( pTarget == NULL ) return false;
	*pTarget = iByte;
	return true;
}



/* 在指定位点复制插入字节，允许来源是缓冲自身的有效子视图。 */
XRT_API bool xrtBufferInsert(
	xbuffer* pBuffer,
	size_t iOffset,
	xbytesview Data
)
{
	xarray tArray;

	if ( !__xrtBufferAsArray(pBuffer, &tArray) ||
		 !xrtArrayInsert(&tArray, iOffset, Data.Data, Data.Size) ) {
		return false;
	}
	__xrtBufferSync(pBuffer, &tArray);
	return true;
}



/* 覆盖或稀疏扩展字节，扩展产生的空洞全部填零。 */
XRT_API bool xrtBufferWrite(
	xbuffer* pBuffer,
	size_t iOffset,
	xbytesview Data
)
{
	return __xrtBufferWriteBytes(pBuffer, iOffset, Data.Data, Data.Size);
}



/* 删除完整有效区间，不会静默截断到末尾。 */
XRT_API bool xrtBufferRemove(
	xbuffer* pBuffer,
	size_t iOffset,
	size_t iSize
)
{
	xarray tArray;

	if ( !__xrtBufferAsArray(pBuffer, &tArray) ||
		 !xrtArrayRemove(&tArray, iOffset, iSize) ) {
		return false;
	}
	__xrtBufferSync(pBuffer, &tArray);
	return true;
}



/* 接管由 xrtMalloc 家族分配的连续内存。 */
XRT_API bool xrtBufferSetTake(
	xbuffer* pBuffer,
	bytes* pData,
	size_t iSize,
	size_t iCapacity
)
{
	bytes pOwned;
	bytes pOld;

	if ( !__xrtBufferValid(pBuffer) ) {
		return false;
	}
	if ( pData == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	pOwned = *pData;
	if (
		!__xrtBufferLayoutValid(pOwned, iSize, iCapacity) ||
		__xrtRangesOverlap(pBuffer, sizeof(*pBuffer), pOwned, iCapacity) ||
		__xrtRangesOverlap(pData, sizeof(*pData), pBuffer->Data, pBuffer->Capacity) ||
		__xrtRangesOverlap(pData, sizeof(*pData), pOwned, iCapacity) ||
		__xrtRangesOverlap(pBuffer->Data, pBuffer->Capacity, pOwned, iCapacity)
	) {
		__xrtErrorSetInvalidArgument();
		return false;
	}

	pOld = pBuffer->Data;
	pBuffer->Data = pOwned;
	pBuffer->Size = iSize;
	pBuffer->Capacity = iCapacity;
	*pData = NULL;
	xrtFree(pOld);
	return true;
}



/* 取走连续内存并把缓冲重置为空。 */
XRT_API bytes xrtBufferTake(
	xbuffer* pBuffer,
	size_t* pSize,
	size_t* pCapacity
)
{
	bytes pData;

	if ( !__xrtBufferValid(pBuffer) ) {
		return NULL;
	}
	if (
		((pSize != NULL) &&
		 (__xrtRangesOverlap(
			pSize,
			sizeof(*pSize),
			pBuffer,
			sizeof(*pBuffer)
		 ) || __xrtRangesOverlap(
			pSize,
			sizeof(*pSize),
			pBuffer->Data,
			pBuffer->Capacity
		 ))) ||
		((pCapacity != NULL) &&
		 (__xrtRangesOverlap(
			pCapacity,
			sizeof(*pCapacity),
			pBuffer,
			sizeof(*pBuffer)
		 ) || __xrtRangesOverlap(
			pCapacity,
			sizeof(*pCapacity),
			pBuffer->Data,
			pBuffer->Capacity
		 ))) ||
		((pSize != NULL) && (pCapacity != NULL) &&
		 __xrtRangesOverlap(
			pSize,
			sizeof(*pSize),
			pCapacity,
			sizeof(*pCapacity)
		))
	) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}

	pData = pBuffer->Data;
	if ( pSize != NULL ) {
		*pSize = pBuffer->Size;
	}
	if ( pCapacity != NULL ) {
		*pCapacity = pBuffer->Capacity;
	}
	memset(pBuffer, 0, sizeof(xbuffer));
	return pData;
}



/* 创建字节视图的独立副本。 */
XRT_API xbuffer* xrtBufferFrom(xbytesview Data)
{
	xbuffer* pBuffer = xrtBufferCreate();

	if ( pBuffer == NULL ) {
		return NULL;
	}
	if ( !xrtBufferAssign(pBuffer, Data) ) {
		xrtBufferDestroy(pBuffer);
		return NULL;
	}
	return pBuffer;
}



/* 创建缓冲并接管来源槽。 */
XRT_API xbuffer* xrtBufferCreateTake(
	bytes* pData,
	size_t iSize,
	size_t iCapacity
)
{
	xbuffer* pBuffer = xrtBufferCreate();

	if ( pBuffer == NULL ) {
		return NULL;
	}
	if ( !xrtBufferSetTake(pBuffer, pData, iSize, iCapacity) ) {
		xrtBufferDestroy(pBuffer);
		return NULL;
	}
	return pBuffer;
}

#endif
