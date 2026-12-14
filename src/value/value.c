#include "../internal/xrt_value.h"

#include <math.h>



#if defined(XRT_FEATURE_VALUE)

/* null 和布尔值不分配内存，统一允许 Retain 和 Release。 */
enum {
	XRT_VALUE_SINGLETON_NULL,
	XRT_VALUE_SINGLETON_FALSE,
	XRT_VALUE_SINGLETON_TRUE
};
static xvalue __xrtValueSingletons[] = {
	[XRT_VALUE_SINGLETON_NULL] = {
		.RefCount = INT32_MAX, .WeakCount = INT32_MAX,
		.Type = XVALUE_NULL, .Flags = XRT_VALUE_FLAG_STATIC
	},
	[XRT_VALUE_SINGLETON_FALSE] = {
		.RefCount = INT32_MAX, .WeakCount = INT32_MAX,
		.Type = XVALUE_BOOL, .Flags = XRT_VALUE_FLAG_STATIC
	},
	[XRT_VALUE_SINGLETON_TRUE] = {
		.RefCount = INT32_MAX, .WeakCount = INT32_MAX,
		.Type = XVALUE_BOOL, .Flags = XRT_VALUE_FLAG_STATIC, .Data.Bool = true
	}
};


/* 混合整数位，避免数值哈希依赖主机字节序。 */
static uint64 __xrtValueMix(uint64 iValue)
{
	iValue ^= iValue >> 30u;
	iValue *= UINT64_C(0xBF58476D1CE4E5B9);
	iValue ^= iValue >> 27u;
	iValue *= UINT64_C(0x94D049BB133111EB);
	iValue ^= iValue >> 31u;
	return iValue;
}



/* 把类型和内容哈希组合成独立命名空间。 */
static uint64 __xrtValueTaggedHash(xvaluetype Type, uint64 iHash)
{
	return __xrtValueMix(iHash ^ ((uint64)(uint32)Type * UINT64_C(0x9E3779B97F4A7C15)));
}



/* 只在浮点数能够无损表示为 int64 时完成转换。 */
static bool __xrtValueFloatToInt(double fValue, int64* pValue)
{
	#if defined(__TINYC__)
		int64 iValue;

		if (
			!(fValue >= -9223372036854775808.0) ||
			!(fValue < 9223372036854775808.0)
		) {
			return false;
		}
		iValue = (int64)fValue;
		if ( (double)iValue != fValue ) {
			return false;
		}
		*pValue = iValue;
		return true;
	#else
		if (
			!isfinite(fValue) ||
			(fValue < -9223372036854775808.0) ||
			(fValue >= 9223372036854775808.0) ||
			(floor(fValue) != fValue)
		) {
			return false;
		}
		*pValue = (int64)fValue;
		return true;
	#endif
}



/* 只在浮点数能够无损表示为 uint64 时完成转换。 */
static bool __xrtValueFloatToUInt(double fValue, uint64* pValue)
{
	#if defined(__TINYC__)
		uint64 iValue;

		if ( !(fValue >= 0.0) || !(fValue < 18446744073709551616.0) ) {
			return false;
		}
		iValue = (uint64)fValue;
		if ( (double)iValue != fValue ) {
			return false;
		}
		*pValue = iValue;
		return true;
	#else
		if (
			!isfinite(fValue) || (fValue < 0.0) ||
			(fValue >= 18446744073709551616.0) || (floor(fValue) != fValue)
		) {
			return false;
		}
		*pValue = (uint64)fValue;
		return true;
	#endif
}



/* 检查借用视图的数据指针与长度是否一致。 */
static bool __xrtValueViewValid(const void* pData, size_t iSize)
{
	if ( (pData == NULL) && (iSize != 0) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	return true;
}



/* 检查值是否仍允许安全读取或增加引用。 */
static bool __xrtValueCanRead(const xvalue* pValue)
{
	if ( pValue == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( (pValue->Flags & XRT_VALUE_FLAG_BUSY) != 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	return true;
}



/* 保留动态 Value 外壳的弱控制引用。 */
static bool __xrtValueWeakRetain(xvalue* pValue)
{
	if ( pValue == NULL ) {
		return false;
	}
	if ( (pValue->Flags & XRT_VALUE_FLAG_STATIC) != 0 ) {
		return true;
	}
	return xrtRefRetain(&pValue->WeakCount) >= 0;
}



/* 释放弱控制引用；强生命周期已经结束时销毁最后的外壳分配。 */
static void __xrtValueWeakRelease(xvalue* pValue)
{
	int32 iReferences;

	if ( (pValue == NULL) ||
		 ((pValue->Flags & XRT_VALUE_FLAG_STATIC) != 0) ) {
		return;
	}
	iReferences = xrtRefRelease(&pValue->WeakCount);
	if ( iReferences == 0 ) {
		xrtFree(pValue);
	}
}



/* 深克隆弱引用句柄时复制一个弱控制引用。 */
static bool __xrtValueWeakHandleClone(
	ptr pHandle,
	ptr* pClone,
	ptr pUserData
)
{
	xvalue* pTarget = (xvalue*)pHandle;

	(void)pUserData;
	if ( (pClone == NULL) || !__xrtValueWeakRetain(pTarget) ) {
		return false;
	}
	*pClone = pTarget;
	return true;
}



/* 释放弱引用句柄持有的一个弱控制引用。 */
static void __xrtValueWeakHandleDrop(ptr pHandle, ptr pUserData)
{
	(void)pUserData;
	__xrtValueWeakRelease((xvalue*)pHandle);
}



static const xvaluehandleops __xrtValueWeakHandleOps = {
	__xrtValueWeakHandleClone,
	__xrtValueWeakHandleDrop,
	NULL,
	NULL
};



/* 判断当前项是否是保护列表中第一次出现的同一外壳。 */
static bool __xrtValueCallbackFirst(
	const xvalue* const* pValues,
	size_t iIndex
)
{
	for ( size_t i = 0; i < iIndex; i++ ) {
		if ( pValues[i] == pValues[iIndex] ) {
			return false;
		}
	}
	return true;
}



/* 在用户策略回调期间保护一组 Value 外壳。 */
bool __xrtValueCallbackProtect(
	const xvalue* const* pValues,
	size_t iCount
)
{
	if ( (pValues == NULL) && (iCount != 0) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	for ( size_t i = 0; i < iCount; i++ ) {
		const xvalue* pValue = pValues[i];

		if ( pValue == NULL ) {
			__xrtErrorSetInvalidArgument();
			return false;
		}
		if ( !__xrtValueCallbackFirst(pValues, i) ||
			 ((pValue->Flags & XRT_VALUE_FLAG_STATIC) != 0) ) {
			continue;
		}
		if ( (pValue->Flags & XRT_VALUE_FLAG_BUSY) != 0 ) {
			__xrtErrorSetInvalidState();
			return false;
		}
	}
	for ( size_t i = 0; i < iCount; i++ ) {
		xvalue* pValue = (xvalue*)pValues[i];

		if ( __xrtValueCallbackFirst(pValues, i) &&
			 ((pValue->Flags & XRT_VALUE_FLAG_STATIC) == 0) ) {
			pValue->Flags |= XRT_VALUE_FLAG_BUSY;
		}
	}
	return true;
}



/* 解除一组 Value 外壳的用户策略回调保护。 */
void __xrtValueCallbackUnprotect(
	const xvalue* const* pValues,
	size_t iCount
)
{
	if ( pValues == NULL ) {
		return;
	}
	for ( size_t i = 0; i < iCount; i++ ) {
		xvalue* pValue = (xvalue*)pValues[i];

		if ( (pValue != NULL) &&
			 __xrtValueCallbackFirst(pValues, i) &&
			 ((pValue->Flags & XRT_VALUE_FLAG_STATIC) == 0) ) {
			pValue->Flags &= ~XRT_VALUE_FLAG_BUSY;
		}
	}
}



static bool __xrtValueWideType(xvaluetype Type)
{
	return (Type >= XVALUE_INT128) && (Type <= XVALUE_LONG_CURRENCY);
}

static size_t __xrtValueWideTailSize(xvaluetype Type)
{
	const size_t Tail = sizeof(((xvalue*)0)->Data) < sizeof(xuint128) ? sizeof(xuint128) : 0;
	return __xrtValueWideType(Type) ? Tail : 0;
}

static xuint128 __xrtValueReadWide(const xvalue* pValue)
{
	xuint128 Words;
	const void* pPayload = sizeof(pValue->Data) >= sizeof(Words) ?
		(const void*)&pValue->Data : (const void*)(pValue + 1);
	memcpy(&Words, pPayload, sizeof(Words));
	return Words;
}

/* 判断输出区间是否会覆盖值外壳或值拥有的可见字节。 */
static bool __xrtValueOutputValid(
	const xvalue* pValue,
	const void* pOutput,
	size_t iOutputSize
)
{
	size_t iBlobSize;

	if ( pOutput == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( __xrtRangesOverlap(
		pOutput,
		iOutputSize,
		pValue,
		sizeof(xvalue) + __xrtValueWideTailSize((xvaluetype)pValue->Type)
	) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if (
		(pValue->Type != XVALUE_STRING) &&
		(pValue->Type != XVALUE_BYTES)
	) {
		if (
			(pValue->Type == XVALUE_HANDLE) &&
			(pValue->Data.Handle.Data != NULL) &&
			__xrtRangesOverlap(
				pOutput,
				iOutputSize,
				pValue->Data.Handle.Data,
				1u
			)
		) {
			__xrtErrorSetInvalidArgument();
			return false;
		}
		return true;
	}
	iBlobSize = pValue->Data.Blob.Size;
	if ( pValue->Type == XVALUE_STRING ) {
		iBlobSize++;
	}
	if ( __xrtRangesOverlap(
		pOutput,
		iOutputSize,
		pValue->Data.Blob.Data,
		iBlobSize
	) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	return true;
}



/* 检查 Take 来源槽不会被重分配或清空自身所破坏。 */
static bool __xrtValueTakeSlotValid(
	const void* pSlot,
	const void* pData,
	size_t iDataSize
)
{
	if (
		(pData != NULL) &&
		__xrtRangesOverlap(pSlot, sizeof(ptr), pData, iDataSize)
	) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	return true;
}



/* Keep blob allocation in the caller. TCC does not inline a shared allocator. */
#define XRT_VALUE_INIT_INLINE_BLOB(value, kind, copy, size) do { \
	memset((value), 0, sizeof(xvalue)); \
	(value)->RefCount = 1; \
	(value)->WeakCount = 1; \
	(value)->Type = (uint16)(kind); \
	(value)->Data.Blob.Data = (copy); \
	(value)->Data.Blob.Size = (size); \
	(copy)[size] = 0; \
} while (0)



/* 创建内联保存副本的字符串或二进制值。 */
static xvalue* __xrtValueBlob(
	xvaluetype Type,
	const void* pData,
	size_t iSize
)
{
	xvalue* pValue;
	bytes pCopy;

	if ( !__xrtValueViewValid(pData, iSize) ) {
		return NULL;
	}
	if ( iSize > (SIZE_MAX - sizeof(xvalue) - 1u) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	pValue = (xvalue*)xrtMalloc(sizeof(xvalue) + iSize + 1u);
	if ( pValue == NULL ) {
		return NULL;
	}
	pCopy = (bytes)(pValue + 1);
	XRT_VALUE_INIT_INLINE_BLOB(pValue, Type, pCopy, iSize);
	if ( iSize != 0 ) {
		memcpy(pCopy, pData, iSize);
	}
	return pValue;
}



/* 检查值与输出参数后精确匹配一个类型。 */
static bool __xrtValueGetValid(
	const xvalue* pValue,
	xvaluetype Type,
	const void* pResult,
	size_t iResultSize
)
{
	if ( !__xrtValueCanRead(pValue) ) {
		return false;
	}
	if ( pValue->Type != (uint16)Type ) {
		__xrtErrorSetType();
		return false;
	}
	return __xrtValueOutputValid(pValue, pResult, iResultSize);
}



/* 为内部模块创建指定类型的零初始化值外壳。 */
xvalue* __xrtValueCreate(xvaluetype Type)
{
	xvalue* pValue;

	if ( (Type <= XVALUE_INVALID) || (Type > XVALUE_LONG_CURRENCY) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	pValue = (xvalue*)xrtCalloc(1, sizeof(xvalue) + __xrtValueWideTailSize(Type));
	if ( pValue == NULL ) {
		return NULL;
	}
	pValue->RefCount = 1;
	pValue->WeakCount = 1;
	pValue->Type = (uint16)Type;
	return pValue;
}



/* 判断类型是否属于基础容器。 */
bool __xrtValueContainerType(xvaluetype Type)
{
	return (Type == XVALUE_ARRAY) || (Type == XVALUE_INT_MAP) ||
		(Type == XVALUE_SET) || (Type == XVALUE_OBJECT);
}



/* 返回进程期不可变的 null 单例。 */
XRT_API xvalue* xrtValueNull(void)
{
	return &__xrtValueSingletons[XRT_VALUE_SINGLETON_NULL];
}



/* 返回进程期不可变的布尔单例。 */
XRT_API xvalue* xrtValueBool(bool bValue)
{
	return &__xrtValueSingletons[bValue ? XRT_VALUE_SINGLETON_TRUE : XRT_VALUE_SINGLETON_FALSE];
}



/* 创建不可变的 64 位整数值。 */
XRT_API xvalue* xrtValueInt(int64 iValue)
{
	xvalue* pValue = __xrtValueCreate(XVALUE_INT);

	if ( pValue != NULL ) {
		pValue->Data.Int = iValue;
	}
	return pValue;
}



/* 创建不可变的金额值。 */
XRT_API xvalue* xrtValueCurrency(xcurrency Value)
{
	xvalue* pValue = __xrtValueCreate(XVALUE_CURRENCY);

	if ( pValue != NULL ) {
		pValue->Data.Currency = Value;
	}
	return pValue;
}

static xvalue* __xrtValueCreateWide(xvaluetype Type, const void* pWords)
{
	if ( !pWords ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	xvalue* pValue = __xrtValueCreate(Type);
	if ( pValue ) {
		void* pPayload = sizeof(pValue->Data) >= sizeof(xuint128) ?
			(void*)&pValue->Data : (void*)(pValue + 1);
		memcpy(pPayload, pWords, sizeof(xuint128));
	}
	return pValue;
}

XRT_API xvalue* xrtValueInt128(const xint128* pValue)
{
	return __xrtValueCreateWide(XVALUE_INT128, pValue);
}

XRT_API xvalue* xrtValueUInt128(const xuint128* pValue)
{
	return __xrtValueCreateWide(XVALUE_UINT128, pValue);
}

XRT_API xvalue* xrtValueLongCurrency(const xlongcurrency* pValue)
{
	return __xrtValueCreateWide(XVALUE_LONG_CURRENCY, pValue ? &pValue->Raw : NULL);
}


/* 创建不可变的 64 位无符号整数值。 */
XRT_API xvalue* xrtValueUInt(uint64 iValue)
{
	xvalue* pValue = __xrtValueCreate(XVALUE_UINT);

	if ( pValue != NULL ) {
		pValue->Data.UInt = iValue;
	}
	return pValue;
}



/* 创建经过标量范围验证的字符值。 */
XRT_API xvalue* xrtValueChar(uint32 iValue)
{
	xvalue* pValue;

	if ( (iValue > UINT32_C(0x10FFFF)) ||
		 ((iValue >= UINT32_C(0xD800)) && (iValue <= UINT32_C(0xDFFF))) ) {
		__xrtErrorSetValue();
		return NULL;
	}
	pValue = __xrtValueCreate(XVALUE_CHAR);
	if ( pValue != NULL ) {
		pValue->Data.UInt = iValue;
	}
	return pValue;
}



/* 创建不可变的双精度浮点值。 */
XRT_API xvalue* xrtValueFloat(double fValue)
{
	xvalue* pValue = __xrtValueCreate(XVALUE_FLOAT);

	if ( pValue != NULL ) {
		pValue->Data.Float = fValue;
	}
	return pValue;
}



/* 复制字节并创建带末尾零的字符串值。 */
XRT_API xvalue* xrtValueString(xstrview Text)
{
	return __xrtValueBlob(XVALUE_STRING, Text.Data, Text.Size);
}



/* 两段文本直接写入结果的行内负载。 */
XRT_API xvalue* xrtValueStringConcat(xstrview Left, xstrview Right)
{
	xvalue* pValue;
	bytes pCopy;
	size_t iSize;

	if ( !__xrtValueViewValid(Left.Data, Left.Size) ||
		 !__xrtValueViewValid(Right.Data, Right.Size) ) {
		return NULL;
	}
	if ( Left.Size > SIZE_MAX - Right.Size ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	iSize = Left.Size + Right.Size;
	if ( iSize > (SIZE_MAX - sizeof(xvalue) - 1u) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	pValue = (xvalue*)xrtMalloc(sizeof(xvalue) + iSize + 1u);
	if ( pValue == NULL ) {
		return NULL;
	}
	pCopy = (bytes)(pValue + 1);
	XRT_VALUE_INIT_INLINE_BLOB(pValue, XVALUE_STRING, pCopy, iSize);
	if ( Left.Size != 0 ) {
		memcpy(pCopy, Left.Data, Left.Size);
	}
	if ( Right.Size != 0 ) {
		memcpy(pCopy + Left.Size, Right.Data, Right.Size);
	}
	return pValue;
}



#undef XRT_VALUE_INIT_INLINE_BLOB



/* 接管 XRT 分配的字符串并保证末尾零。 */
static xvalue* __xrtOwnershipBody_ValueStringTake(str* pText, size_t iSize)
{
	xvalue* pValue;
	str sOwned;

	if ( (pText == NULL) || ((*pText == NULL) && (iSize != 0)) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( iSize == SIZE_MAX ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	if ( !__xrtValueTakeSlotValid(pText, *pText, iSize + 1u) ) {
		return NULL;
	}
	pValue = __xrtValueCreate(XVALUE_STRING);
	if ( pValue == NULL ) {
		return NULL;
	}
	sOwned = (str)xrtRealloc(*pText, iSize + 1u);
	if ( sOwned == NULL ) {
		xrtFree(pValue);
		return NULL;
	}
	sOwned[iSize] = '\0';
	pValue->Flags |= XRT_VALUE_FLAG_OWNED_DATA;
	pValue->Data.Blob.Data = (cbytes)sOwned;
	pValue->Data.Blob.Size = iSize;
	*pText = NULL;
	return pValue;
}

XRT_API xvalue* xrtValueStringTake(str* pText, size_t iSize)
{
	XRT_VALUE_MUTATION_RETURN(xvalue*, __xrtOwnershipBody_ValueStringTake(pText, iSize));
}

static xvalue* __xrtOwnershipBody_ValueStringTakeTerminated(str* pText, size_t iSize)
{
	xvalue* pValue;
	str sOwned;

	if ( (pText == NULL) || ((*pText == NULL) && (iSize != 0)) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( iSize == SIZE_MAX ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	sOwned = *pText;
	if ( sOwned == NULL ) {
		return __xrtValueBlob(XVALUE_STRING, "", 0);
	}
	if ( !__xrtValueTakeSlotValid(pText, sOwned, iSize + 1u) ) {
		return NULL;
	}
	if ( sOwned[iSize] != '\0' ) {
		xrtSetErrorKind(XERR_VALUE);
		return NULL;
	}
	pValue = __xrtValueCreate(XVALUE_STRING);
	if ( pValue == NULL ) {
		return NULL;
	}
	pValue->Flags |= XRT_VALUE_FLAG_OWNED_DATA;
	pValue->Data.Blob.Data = (cbytes)sOwned;
	pValue->Data.Blob.Size = iSize;
	*pText = NULL;
	return pValue;
}

XRT_API xvalue* xrtValueStringTakeTerminated(str* pText, size_t iSize)
{
	XRT_VALUE_MUTATION_RETURN(xvalue*, __xrtOwnershipBody_ValueStringTakeTerminated(pText, iSize));
}



/* 复制任意字节并创建二进制值。 */
XRT_API xvalue* xrtValueBytes(xbytesview Data)
{
	return __xrtValueBlob(XVALUE_BYTES, Data.Data, Data.Size);
}



/* 接管 XRT 分配的二进制块。 */
static xvalue* __xrtOwnershipBody_ValueBytesTake(bytes* pData, size_t iSize)
{
	xvalue* pValue;
	size_t iOwnedSize;

	if ( (pData == NULL) || ((*pData == NULL) && (iSize != 0)) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	iOwnedSize = iSize != 0 ? iSize : 1u;
	if ( !__xrtValueTakeSlotValid(pData, *pData, iOwnedSize) ) {
		return NULL;
	}
	pValue = __xrtValueCreate(XVALUE_BYTES);
	if ( pValue == NULL ) {
		return NULL;
	}
	pValue->Flags |= XRT_VALUE_FLAG_OWNED_DATA;
	pValue->Data.Blob.Data = *pData;
	pValue->Data.Blob.Size = iSize;
	*pData = NULL;
	return pValue;
}

XRT_API xvalue* xrtValueBytesTake(bytes* pData, size_t iSize)
{
	XRT_VALUE_MUTATION_RETURN(xvalue*, __xrtOwnershipBody_ValueBytesTake(pData, iSize));
}



/* 创建使用 公元 UTC 毫秒表示的时间值。 */
XRT_API xvalue* xrtValueTime(xtime Time)
{
	xvalue* pValue = __xrtValueCreate(XVALUE_TIME);

	if ( pValue != NULL ) {
		pValue->Data.Time = Time;
	}
	return pValue;
}



/* 创建不拥有目标生命周期的裸指针值。 */
XRT_API xvalue* xrtValuePointer(ptr pPointer)
{
	xvalue* pValue = __xrtValueCreate(XVALUE_POINTER);

	if ( pValue != NULL ) {
		pValue->Data.Pointer = pPointer;
	}
	return pValue;
}



/* 接管一个带显式生命周期的句柄。 */
static xvalue* __xrtOwnershipBody_ValueHandleTake(
	ptr* pHandle,
	const xvaluehandleops* pOps,
	ptr pUserData
)
{
	xvalue* pValue;

	if ( (pHandle == NULL) || (pOps == NULL) || (pOps->Drop == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( (pOps->Hash == NULL) != (pOps->Equal == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( !__xrtValueTakeSlotValid(pHandle, *pHandle, 1u) ) {
		return NULL;
	}
	pValue = __xrtValueCreate(XVALUE_HANDLE);
	if ( pValue == NULL ) {
		return NULL;
	}
	pValue->Data.Handle.Data = *pHandle;
	pValue->Data.Handle.Ops = pOps;
	pValue->Data.Handle.UserData = pUserData;
	*pHandle = NULL;
	return pValue;
}

XRT_API xvalue* xrtValueHandleTake(
	ptr* pHandle,
	const xvaluehandleops* pOps,
	ptr pUserData
)
{
	XRT_VALUE_MUTATION_RETURN(xvalue*, __xrtOwnershipBody_ValueHandleTake(pHandle, pOps, pUserData));
}



/* 增加值外壳引用并返回原指针。 */
static bool __xrtValueOwnershipCount(const void* pData, size_t* pCount)
{
	const xvalue* pValue = (const xvalue*)pData;
	int32 iCount = __xrtAtomicRefLoad(&pValue->RefCount);
	if (iCount <= 0 || (pValue->Flags & (XRT_VALUE_FLAG_BUSY | XRT_VALUE_FLAG_FINALIZING | XRT_VALUE_FLAG_OWNERSHIP_CLEARED)) != 0) return false;
	*pCount = (pValue->Flags & XRT_VALUE_FLAG_STATIC) ? SIZE_MAX : (size_t)iCount;
	return true;
}

static bool __xrtValueOwnershipTrace(const void* pData, xrtownershipvisitor pVisit, ptr pContext)
{
	const xvalue* pValue = (const xvalue*)pData;
	if (__xrtAtomicRefLoad(&pValue->RefCount) <= 0 ||
		(pValue->Flags & (XRT_VALUE_FLAG_BUSY | XRT_VALUE_FLAG_FINALIZING | XRT_VALUE_FLAG_OWNERSHIP_CLEARED)) != 0) return false;
	/* Identity policy context has no declared strong-edge contract. A handle
	 * payload adapter does not implicitly describe this separate context. */
	if (pValue->IdentityUserData != NULL) { __xrtErrorSetUnsupported(); return false; }
	#if defined(XRT_FEATURE_VALUE_CONTAINER)
		if (__xrtValueContainerType((xvaluetype)pValue->Type))
			return pVisit(__xrtValueBackingOwnership(pValue), pContext);
	#endif
	if (pValue->Type == XVALUE_HANDLE &&
		(pValue->Data.Handle.Data != NULL || pValue->Data.Handle.UserData != NULL)) {
		if (pValue->Data.Handle.Ops == &__xrtValueWeakHandleOps) return true;
		if (pValue->OwnershipTrace == NULL) { __xrtErrorSetUnsupported(); return false; }
		return pValue->OwnershipTrace(pValue, pVisit, pContext);
	}
	return true;
}

static const xrtownershipops __xrtValueOwnershipOps = {
	__xrtValueOwnershipCount, __xrtValueOwnershipTrace
};

XRT_API xrtownershipref xrtValueOwnership(const xvalue* pValue)
{
	return (xrtownershipref){pValue, &__xrtValueOwnershipOps};
}

static bool __xrtValueAdapterHold(const void* pData)
{
	return xrtValueRetain((const xvalue*)pData) != NULL;
}
static void __xrtValueAdapterDrop(const void* pData)
{
	xrtValueRelease((xvalue*)pData);
}
static bool __xrtValueAdapterClaim(const void* pData, const void* pToken)
{
	xvalue* pValue = (xvalue*)pData;
	if (pToken == NULL || (pValue->Flags & (XRT_VALUE_FLAG_STATIC | XRT_VALUE_FLAG_OWNERSHIP_CLEARED)) != 0 ||
		(pValue->OwnershipClaim != NULL && pValue->OwnershipClaim != pToken)) return false;
	#if defined(XRT_FEATURE_VALUE_CONTAINER)
		if (!__xrtValueObjectClaimReceiver(pValue, pToken)) return false;
	#endif
	pValue->OwnershipClaim = pToken; return true;
}
static void __xrtValueAdapterRestore(const void* pData, const void* pToken)
{
	xvalue* pValue = (xvalue*)pData;
	if (pToken == NULL || pValue->OwnershipClaim != pToken || (pValue->Flags & XRT_VALUE_FLAG_OWNERSHIP_CLEARED) != 0) abort();
	#if defined(XRT_FEATURE_VALUE_CONTAINER)
		__xrtValueObjectRestoreReceiver(pValue, pToken);
	#endif
	pValue->OwnershipClaim = NULL;
}
static void __xrtValueAdapterClear(const void* pData, const void* pToken)
{
	xvalue* pValue = (xvalue*)pData;
	if (pToken == NULL || pValue->OwnershipClaim != pToken || (pValue->Flags & XRT_VALUE_FLAG_OWNERSHIP_CLEARED) != 0) abort();
	#if defined(XRT_FEATURE_VALUE_CONTAINER)
		/* The real backing is independently held by the transaction, so this
		 * cannot be its final release, even when that backing is itself rooted. */
		if (__xrtValueContainerType((xvaluetype)pValue->Type)) __xrtValueContainerRelease(pValue, NULL);
	#endif
	pValue->Flags |= XRT_VALUE_FLAG_OWNERSHIP_CLEARED;
}
static const xrtownershipadapterv1 __xrtValueAdapterV1 = {
	sizeof(xrtownershipadapterv1), __xrtValueAdapterHold, __xrtValueAdapterDrop,
	__xrtValueAdapterClaim, __xrtValueAdapterRestore, NULL, __xrtValueAdapterClear, NULL
};

XRT_API const xrtownershipadapterv1* xrtValueOwnershipAdapterV1(xrtownershipref Reference)
{
	const xvalue* pValue;
	if (Reference.Data == NULL) return NULL;
	if (Reference.Ops != &__xrtValueOwnershipOps) {
		#if defined(XRT_FEATURE_VALUE_CONTAINER)
			return __xrtValueBackingOwnershipAdapterV1(Reference);
		#else
			return NULL;
		#endif
	}
	pValue = (const xvalue*)Reference.Data;
	/* Inspect only this implementation's layout, never a foreign Ops tail or
	 * callback. Identity and handle policies carry separate opaque lifetimes. */
	if (__xrtAtomicRefLoad(&pValue->RefCount) <= 0 ||
		(pValue->Flags & (XRT_VALUE_FLAG_BUSY | XRT_VALUE_FLAG_FINALIZING | XRT_VALUE_FLAG_OWNERSHIP_CLEARED)) != 0 ||
		pValue->IdentityHash != NULL || pValue->IdentityEqual != NULL || pValue->IdentityUserData != NULL ||
		pValue->OwnershipTrace != NULL) return NULL;
	if (pValue->Type == XVALUE_HANDLE && (pValue->Data.Handle.Ops != &__xrtValueWeakHandleOps ||
		pValue->Data.Handle.UserData != NULL)) return NULL;
	if ((pValue->Type == XVALUE_STRING || pValue->Type == XVALUE_BYTES) &&
		pValue->Data.Blob.Data != NULL && (pValue->Flags & XRT_VALUE_FLAG_OWNED_DATA) == 0 &&
		pValue->Data.Blob.Data != (cbytes)(pValue + 1)) return NULL;
	/* __xrtValueBlob copies bytes into this same allocation. OWNED_DATA marks
	 * only a separately taken allocation; it is not a prerequisite for owning
	 * inline data. Unrecognized external byte storage remains refused. */
	return &__xrtValueAdapterV1;
}

#if defined(XRT_FEATURE_VALUE_CONTAINER)
XRT_API const xrtownershipadapterv1* xrtValueObjectOwnershipAdapterV1(
	xrtownershipref Reference, const xvalueobjectownershipv1* pExpectedPolicy)
{
	if (Reference.Data == NULL || pExpectedPolicy == NULL) return NULL;
	if (Reference.Ops == &__xrtValueOwnershipOps)
	{
		const xvalue* pValue = (const xvalue*)Reference.Data;
		if (__xrtAtomicRefLoad(&pValue->RefCount) <= 0 || pValue->OwnershipTrace != NULL ||
			(pValue->Flags & (XRT_VALUE_FLAG_STATIC | XRT_VALUE_FLAG_BUSY | XRT_VALUE_FLAG_FINALIZING | XRT_VALUE_FLAG_OWNERSHIP_CLEARED)) != 0) return NULL;
		return __xrtValueObjectOwnershipPolicyMatches(pValue, pExpectedPolicy) ? &__xrtValueAdapterV1 : NULL;
	}
	return __xrtValueObjectOwnershipAdapterV1(Reference, pExpectedPolicy);
}
#endif

static void __xrtValueHandleAdapterClear(const void* pData, const void* pToken)
{
	xvalue* pValue = (xvalue*)pData;
	if (pToken == NULL || pValue->OwnershipClaim != pToken ||
		(pValue->Flags & XRT_VALUE_FLAG_OWNERSHIP_CLEARED) != 0) abort();
	/* Retired owning slot: the real reference remains until Finish. */
	pValue->Flags |= XRT_VALUE_FLAG_OWNERSHIP_CLEARED;
}
static bool __xrtValueHandleAdapterFinish(const void* pData, const void* pToken)
{
	xvalue* pValue = (xvalue*)pData;
	xrtownershipscope Mutation = {0};
	ptr pHandle; const xvaluehandleops* pOps;
	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	if (pValue->OwnershipClaim != pToken || (pValue->Flags & XRT_VALUE_FLAG_OWNERSHIP_CLEARED) == 0) abort();
	pHandle = pValue->Data.Handle.Data; pOps = pValue->Data.Handle.Ops;
	pValue->Data.Handle.Data = NULL; pValue->Data.Handle.Ops = NULL;
	pValue->OwnershipTrace = NULL;
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	if (pOps != NULL) pOps->Drop(pHandle, NULL);
	return true;
}
XRT_API const xrtownershipadapterv1* xrtValueHandleOwnershipAdapterV1(
	xrtownershipref Reference, const xvaluehandleops* pExpectedOps, xvalueownershiptrace pExpectedTrace)
{
	static const xrtownershipadapterv1 Adapter = {
		sizeof(Adapter), __xrtValueAdapterHold, __xrtValueAdapterDrop,
		__xrtValueAdapterClaim, __xrtValueAdapterRestore, NULL,
		__xrtValueHandleAdapterClear, __xrtValueHandleAdapterFinish
	};
	const xvalue* pValue;
	if (Reference.Ops != &__xrtValueOwnershipOps || Reference.Data == NULL ||
		pExpectedOps == NULL || pExpectedTrace == NULL) return NULL;
	pValue = (const xvalue*)Reference.Data;
	if (pValue->Type != XVALUE_HANDLE || pValue->Data.Handle.Ops != pExpectedOps ||
		pValue->OwnershipTrace != pExpectedTrace || pValue->Data.Handle.UserData != NULL ||
		pValue->IdentityHash != NULL || pValue->IdentityEqual != NULL || pValue->IdentityUserData != NULL ||
		__xrtAtomicRefLoad(&pValue->RefCount) <= 0 ||
		(pValue->Flags & (XRT_VALUE_FLAG_STATIC | XRT_VALUE_FLAG_BUSY | XRT_VALUE_FLAG_FINALIZING | XRT_VALUE_FLAG_OWNERSHIP_CLEARED)) != 0) return NULL;
	return &Adapter;
}

static bool __xrtOwnershipBody_ValueHandleOwnershipBind(xvalue* pValue, xvalueownershiptrace pTrace)
{
	if (pValue == NULL || pValue->Type != XVALUE_HANDLE || pTrace == NULL ||
		pValue->OwnershipTrace != NULL || __xrtAtomicRefLoad(&pValue->RefCount) != 1 ||
		(pValue->Flags & (XRT_VALUE_FLAG_BUSY | XRT_VALUE_FLAG_FINALIZING)) != 0) {
		__xrtErrorSetInvalidState(); return false;
	}
	pValue->OwnershipTrace = pTrace;
	return true;
}

XRT_API bool xrtValueHandleOwnershipBind(xvalue* pValue, xvalueownershiptrace pTrace)
{
	XRT_VALUE_MUTATION_RETURN(bool, __xrtOwnershipBody_ValueHandleOwnershipBind(pValue, pTrace));
}

static bool __xrtOwnershipBody_ValueHandleOwnershipBindPhased(xvalue* pValue, xvalueownershiptrace pTrace)
{
	if (!__xrtOwnershipBody_ValueHandleOwnershipBind(pValue, pTrace)) return false;
	pValue->Flags |= XRT_VALUE_FLAG_PHASED_DROP;
	return true;
}
XRT_API bool xrtValueHandleOwnershipBindPhased(xvalue* pValue, xvalueownershiptrace pTrace)
{
	XRT_VALUE_MUTATION_RETURN(bool, __xrtOwnershipBody_ValueHandleOwnershipBindPhased(pValue, pTrace));
}

/* 增加值外壳引用并返回原指针。 */
static xvalue* __xrtOwnershipBody_ValueRetain(const xvalue* pValue)
{
	if ( !__xrtValueCanRead(pValue) ) {
		return NULL;
	}
	if ( (pValue->Flags & XRT_VALUE_FLAG_FINALIZING) != 0 ) {
		__xrtErrorSetInvalidState();
		return NULL;
	}
	if ( (pValue->Flags & XRT_VALUE_FLAG_STATIC) != 0 ) {
		return (xvalue*)pValue;
	}
	if ( xrtRefRetain((volatile int32*)&pValue->RefCount) < 0 ) {
		__xrtErrorSetInvalidState();
		return NULL;
	}
	return (xvalue*)pValue;
}

/* 同步区域外只匹配本模块不朽值的地址。宏也使 TinyCC 将范围检查留在引用入口内。 */
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)
#define XRT_VALUE_IN_SINGLETON_RANGE(iOffset) \
	__builtin_expect((iOffset) < sizeof(__xrtValueSingletons), 0)
#else
#define XRT_VALUE_IN_SINGLETON_RANGE(iOffset) ((iOffset) < sizeof(__xrtValueSingletons))
#endif
#define XRT_VALUE_IS_SINGLETON_OFFSET(iOffset) \
	(XRT_VALUE_IN_SINGLETON_RANGE(iOffset) && (iOffset) % sizeof(xvalue) == 0)

XRT_API xvalue* xrtValueRetain(const xvalue* pValue)
{
	uintptr_t iOffset = (uintptr_t)pValue - (uintptr_t)__xrtValueSingletons;
	if (XRT_VALUE_IS_SINGLETON_OFFSET(iOffset)) return (xvalue*)pValue;
	XRT_VALUE_MUTATION_RETURN(xvalue*, __xrtOwnershipBody_ValueRetain(pValue));
}



/* 释放值外壳引用和最后一个拥有资源。 */
static void __xrtOwnershipBody_ValueRelease(xvalue* pValue, xrtownershipscope* pMutation)
{
	int32 iReferences;

	if ( (pValue->Flags & XRT_VALUE_FLAG_STATIC) != 0 ) {
		return;
	}
	if ( (pValue->Flags & (XRT_VALUE_FLAG_BUSY | XRT_VALUE_FLAG_FINALIZING)) != 0 ) {
		__xrtErrorSetInvalidState();
		return;
	}
	iReferences = xrtRefRelease(&pValue->RefCount);
	if ( iReferences < 0 ) {
		__xrtErrorSetInvalidState();
		return;
	}
	if ( iReferences != 0 ) {
		return;
	}
	pValue->Flags |= XRT_VALUE_FLAG_BUSY;
	if ( ((pValue->Type == XVALUE_STRING) || (pValue->Type == XVALUE_BYTES)) &&
		 ((pValue->Flags & XRT_VALUE_FLAG_OWNED_DATA) != 0) ) {
		xrtFree((ptr)pValue->Data.Blob.Data);
	} else if (
		(pValue->Type == XVALUE_HANDLE) &&
		(pValue->Data.Handle.Data != NULL)
	) {
		bool bPhased = (pValue->Flags & XRT_VALUE_FLAG_PHASED_DROP) != 0;
		/* The zero-count, BUSY shell still owns its weak self-reference. Its
		 * payload is private until Drop returns; no synthetic root is needed. */
		if (bPhased && !xrtOwnershipScopeEnd(pMutation)) abort();
		pValue->Data.Handle.Ops->Drop(
			pValue->Data.Handle.Data,
			pValue->Data.Handle.UserData
		);
		if (bPhased && !xrtOwnershipMutationBegin(pMutation)) abort();
	#if defined(XRT_FEATURE_VALUE_CONTAINER)
	} else if ( __xrtValueContainerType((xvaluetype)pValue->Type) ) {
		__xrtValueContainerRelease(pValue, pMutation);
	#endif
	}
	/* 资源结束后释放外壳自持的弱引用；现存弱引用继续保持地址有效。 */
	__xrtValueWeakRelease(pValue);
}

XRT_API void xrtValueRelease(xvalue* pValue)
{
	uintptr_t iOffset = (uintptr_t)pValue - (uintptr_t)__xrtValueSingletons;
	if (pValue == NULL || XRT_VALUE_IS_SINGLETON_OFFSET(iOffset)) return;
	xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	__xrtOwnershipBody_ValueRelease(pValue, &Mutation);
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
}

#undef XRT_VALUE_IS_SINGLETON_OFFSET
#undef XRT_VALUE_IN_SINGLETON_RANGE



/* 标量增加引用，容器创建共享 backing 的独立 COW 外壳。 */
static xvalue* __xrtOwnershipBody_ValueClone(const xvalue* pValue)
{
	if ( !__xrtValueCanRead(pValue) ) {
		return NULL;
	}
	if ( (pValue->Flags & XRT_VALUE_FLAG_FINALIZING) != 0 ) {
		__xrtErrorSetInvalidState();
		return NULL;
	}
	#if defined(XRT_FEATURE_VALUE_CONTAINER)
		if ( __xrtValueContainerType((xvaluetype)pValue->Type) ) {
			return __xrtValueContainerClone(pValue);
		}
	#endif
	return xrtValueRetain(pValue);
}

XRT_API xvalue* xrtValueClone(const xvalue* pValue)
{
	XRT_VALUE_MUTATION_RETURN(xvalue*, __xrtOwnershipBody_ValueClone(pValue));
}



/* 为动态 Value 创建一个弱引用 Handle。 */
static xvalue* __xrtOwnershipBody_ValueWeakRef(const xvalue* pTarget)
{
	ptr pHandle;
	xvalue* pWeak;

	if ( !__xrtValueCanRead(pTarget) ) {
		return NULL;
	}
	if ( ((pTarget->Flags &
		  (XRT_VALUE_FLAG_STATIC | XRT_VALUE_FLAG_FINALIZING)) != 0) ||
		 (__xrtAtomicRefLoad(&pTarget->RefCount) <= 0) ) {
		__xrtErrorSetInvalidState();
		return NULL;
	}
	if ( !__xrtValueWeakRetain((xvalue*)pTarget) ) {
		__xrtErrorSetInvalidState();
		return NULL;
	}
	pHandle = (ptr)pTarget;
	pWeak = xrtValueHandleTake(&pHandle, &__xrtValueWeakHandleOps, NULL);
	if ( pWeak == NULL ) {
		__xrtValueWeakRelease((xvalue*)pTarget);
	}
	return pWeak;
}

XRT_API xvalue* xrtValueWeakRef(const xvalue* pTarget)
{
	XRT_VALUE_MUTATION_RETURN(xvalue*, __xrtOwnershipBody_ValueWeakRef(pTarget));
}



/* 判断值是否使用 Value weak-ref Handle 策略。 */
XRT_API bool xrtValueIsWeakRef(const xvalue* pValue)
{
	if ( pValue == NULL ) {
		return false;
	}
	if ( (pValue->Flags & (XRT_VALUE_FLAG_BUSY | XRT_VALUE_FLAG_OWNERSHIP_CLEARED)) != 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	return (pValue->Type == XVALUE_HANDLE) &&
		(pValue->Data.Handle.Ops == &__xrtValueWeakHandleOps);
}



/* 判断弱引用目标是否已经结束强生命周期。 */
XRT_API bool xrtValueWeakRefExpired(const xvalue* pWeak)
{
	xvalue* pTarget;

	if ( !__xrtValueCanRead(pWeak) ||
		 (pWeak->Type != XVALUE_HANDLE) ||
		 (pWeak->Data.Handle.Ops != &__xrtValueWeakHandleOps) ) {
		if ( pWeak != NULL &&
			 (pWeak->Flags & XRT_VALUE_FLAG_BUSY) == 0 ) {
			__xrtErrorSetType();
		}
		return true;
	}
	pTarget = (xvalue*)pWeak->Data.Handle.Data;
	return (pTarget == NULL) ||
		(__xrtAtomicRefLoad(&pTarget->RefCount) <= 0);
}



/* 原子提升弱引用；强引用计数为零时不允许复活。 */
static xvalue* __xrtOwnershipBody_ValueWeakRefLock(const xvalue* pWeak)
{
	xvalue* pTarget;

	if ( !__xrtValueCanRead(pWeak) ||
		 (pWeak->Type != XVALUE_HANDLE) ||
		 (pWeak->Data.Handle.Ops != &__xrtValueWeakHandleOps) ) {
		if ( pWeak != NULL &&
			 (pWeak->Flags & XRT_VALUE_FLAG_BUSY) == 0 ) {
			__xrtErrorSetType();
		}
		return NULL;
	}
	pTarget = (xvalue*)pWeak->Data.Handle.Data;
	if ( (pTarget == NULL) || pTarget->OwnershipClaim != NULL ||
		 (xrtRefRetain(&pTarget->RefCount) < 0) ) {
		return xrtValueNull();
	}
	return pTarget;
}

XRT_API xvalue* xrtValueWeakRefLock(const xvalue* pWeak)
{
	XRT_VALUE_MUTATION_RETURN(xvalue*, __xrtOwnershipBody_ValueWeakRefLock(pWeak));
}



/* 返回值类型，空指针返回 INVALID。 */
XRT_API xvaluetype xrtValueType(const xvalue* pValue)
{
	if ( pValue == NULL ) {
		return XVALUE_INVALID;
	}
	if ( (pValue->Flags & XRT_VALUE_FLAG_BUSY) != 0 ) {
		__xrtErrorSetInvalidState();
		return XVALUE_INVALID;
	}
	return (xvaluetype)pValue->Type;
}



/* 返回调用者绑定的不透明语义类型身份。 */
XRT_API uint64 xrtValueTypeId(const xvalue* pValue)
{
	if ( pValue == NULL ) {
		return 0;
	}
	if ( (pValue->Flags & XRT_VALUE_FLAG_BUSY) != 0 ) {
		__xrtErrorSetInvalidState();
		return 0;
	}
	return pValue->TypeId;
}

XRT_API uint32 xrtValueScalarDomainV1(const xvalue* pValue)
{
	if (pValue == NULL) return 0;
	if ((pValue->Flags & XRT_VALUE_FLAG_BUSY) != 0) {
		__xrtErrorSetInvalidState(); return 0;
	}
	return pValue->ScalarDomain;
}

static bool __xrtOwnershipBody_ValueScalarDomainBindV1(
	xvalue* pValue, uint64 iTypeId, uint32 iDomain)
{
	if (pValue == NULL || iTypeId == 0 || iDomain == 0) {
		__xrtErrorSetInvalidArgument(); return false;
	}
	if ((pValue->Flags & (XRT_VALUE_FLAG_STATIC | XRT_VALUE_FLAG_BUSY |
		XRT_VALUE_FLAG_FINALIZING | XRT_VALUE_FLAG_OWNERSHIP_CLEARED)) != 0 ||
		pValue->OwnershipClaim != NULL) {
		__xrtErrorSetInvalidState(); return false;
	}
	if (__xrtValueContainerType((xvaluetype)pValue->Type) || pValue->Type == XVALUE_HANDLE) {
		__xrtErrorSetType(); return false;
	}
	if (pValue->ScalarDomain != 0) {
		if (pValue->ScalarDomain == iDomain && pValue->TypeId == iTypeId) return true;
		__xrtErrorSetInvalidState(); return false;
	}
	if (__xrtAtomicRefLoad(&pValue->RefCount) != 1 ||
		(pValue->TypeId != 0 && pValue->TypeId != iTypeId)) {
		__xrtErrorSetInvalidState(); return false;
	}
	pValue->TypeId = iTypeId;
	pValue->ScalarDomain = iDomain;
	return true;
}

XRT_API bool xrtValueScalarDomainBindV1(xvalue* pValue, uint64 iTypeId, uint32 iDomain)
{
	XRT_VALUE_MUTATION_RETURN(bool,
		__xrtOwnershipBody_ValueScalarDomainBindV1(pValue, iTypeId, iDomain));
}



/* 一次性绑定非零语义类型身份，禁止共享值被重新解释。 */
static bool __xrtOwnershipBody_ValueTypeIdBind(xvalue* pValue, uint64 iTypeId)
{
	if ( (pValue == NULL) || (iTypeId == 0) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( (pValue->Flags & (XRT_VALUE_FLAG_STATIC | XRT_VALUE_FLAG_BUSY)) != 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if ( (pValue->TypeId != 0) && (pValue->TypeId != iTypeId) ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	pValue->TypeId = iTypeId;
	return true;
}

XRT_API bool xrtValueTypeIdBind(xvalue* pValue, uint64 iTypeId)
{
	XRT_VALUE_MUTATION_RETURN(bool, __xrtOwnershipBody_ValueTypeIdBind(pValue, iTypeId));
}



/* 只允许未发布且唯一拥有的外壳替换语义类型身份。 */
static bool __xrtOwnershipBody_ValueTypeIdRebind(xvalue* pValue, uint64 iTypeId)
{
	if ( (pValue == NULL) || (iTypeId == 0) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( (pValue->Flags & (XRT_VALUE_FLAG_STATIC | XRT_VALUE_FLAG_BUSY)) != 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if ( pValue->TypeId == iTypeId ) {
		return true;
	}
	if ( pValue->ScalarDomain != 0 ||
		 (pValue->IdentityHash != NULL) || (pValue->IdentityEqual != NULL) ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if ( pValue->RefCount != 1 ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	pValue->TypeId = iTypeId;
	return true;
}

XRT_API bool xrtValueTypeIdRebind(xvalue* pValue, uint64 iTypeId)
{
	XRT_VALUE_MUTATION_RETURN(bool, __xrtOwnershipBody_ValueTypeIdRebind(pValue, iTypeId));
}




/* 为带 TypeId 的容器一次性绑定完整值身份策略。 */
static bool __xrtOwnershipBody_ValueIdentityBind(
	xvalue* pValue,
	xvalueidentityhash pHash,
	xvalueidentityequal pEqual,
	ptr pUserData
)
{
	if ( (pValue == NULL) || (pHash == NULL) || (pEqual == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( (pValue->Flags & (XRT_VALUE_FLAG_STATIC | XRT_VALUE_FLAG_BUSY)) != 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if ( !__xrtValueContainerType((xvaluetype)pValue->Type) ) {
		__xrtErrorSetType();
		return false;
	}
	if ( pValue->TypeId == 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if ( (pValue->IdentityHash != NULL) || (pValue->IdentityEqual != NULL) ) {
		if ( (pValue->IdentityHash != pHash) ||
			 (pValue->IdentityEqual != pEqual) ||
			 (pValue->IdentityUserData != pUserData) ) {
			__xrtErrorSetInvalidState();
			return false;
		}
		return true;
	}
	pValue->IdentityHash = pHash;
	pValue->IdentityEqual = pEqual;
	pValue->IdentityUserData = pUserData;
	return true;
}

XRT_API bool xrtValueIdentityBind(
	xvalue* pValue,
	xvalueidentityhash pHash,
	xvalueidentityequal pEqual,
	ptr pUserData
)
{
	XRT_VALUE_MUTATION_RETURN(bool, __xrtOwnershipBody_ValueIdentityBind(pValue, pHash, pEqual, pUserData));
}



/* 返回稳定的类型名称。 */
XRT_API cstr xrtValueTypeName(xvaluetype Type)
{
	switch ( Type ) {
		case XVALUE_NULL: return "null";
		case XVALUE_BOOL: return "bool";
		case XVALUE_INT: return "int";
		case XVALUE_FLOAT: return "float";
		case XVALUE_STRING: return "string";
		case XVALUE_BYTES: return "bytes";
		case XVALUE_TIME: return "time";
		case XVALUE_POINTER: return "pointer";
		case XVALUE_HANDLE: return "handle";
		case XVALUE_ARRAY: return "array";
		case XVALUE_INT_MAP: return "int_map";
		case XVALUE_SET: return "set";
		case XVALUE_OBJECT: return "object";
		case XVALUE_UINT: return "uint";
		case XVALUE_CHAR: return "char";
		case XVALUE_CURRENCY: return "currency";
		case XVALUE_INT128: return "int128";
		case XVALUE_UINT128: return "uint128";
		case XVALUE_LONG_CURRENCY: return "longcurrency";
		case XVALUE_INVALID:
		default:
			return "invalid";
	}
}



/* 判断值是否具有指定类型。 */
XRT_API bool xrtValueIs(const xvalue* pValue, xvaluetype Type)
{
	if ( pValue == NULL ) {
		return false;
	}
	if ( (pValue->Flags & XRT_VALUE_FLAG_BUSY) != 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	return pValue->Type == (uint16)Type;
}



/* 判断值是否具有通用数值等价关系。 */
XRT_API bool xrtValueIsNumber(const xvalue* pValue)
{
	if ( pValue == NULL ) {
		return false;
	}
	if ( (pValue->Flags & XRT_VALUE_FLAG_BUSY) != 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	return (pValue->Type == XVALUE_INT) || (pValue->Type == XVALUE_UINT) ||
		(pValue->Type == XVALUE_CHAR) ||
		(pValue->Type == XVALUE_FLOAT) ||
		(pValue->Type == XVALUE_INT128) || (pValue->Type == XVALUE_UINT128);
}



/* 判断值是否为四种基础容器之一。 */
XRT_API bool xrtValueIsContainer(const xvalue* pValue)
{
	if ( pValue == NULL ) {
		return false;
	}
	if ( (pValue->Flags & XRT_VALUE_FLAG_BUSY) != 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	return __xrtValueContainerType((xvaluetype)pValue->Type);
}



/* 按 xlang 语义返回值的真值。 */
XRT_API bool xrtValueTruthy(const xvalue* pValue)
{
	if ( (pValue == NULL) || (pValue->Type == XVALUE_NULL) ) {
		return false;
	}
	if ( (pValue->Flags & XRT_VALUE_FLAG_BUSY) != 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	switch ( (xvaluetype)pValue->Type ) {
		case XVALUE_BOOL:
			return pValue->Data.Bool;
		case XVALUE_INT:
			return pValue->Data.Int != 0;
		case XVALUE_CURRENCY:
			return pValue->Data.Currency != 0;
		case XVALUE_INT128:
		case XVALUE_UINT128:
		case XVALUE_LONG_CURRENCY:
		{
			xuint128 Words = __xrtValueReadWide(pValue);
			return (Words.Low | Words.High) != 0;
		}
		case XVALUE_UINT:
		case XVALUE_CHAR:
			return pValue->Data.UInt != 0;
		case XVALUE_FLOAT:
			return pValue->Data.Float != 0.0;
		case XVALUE_STRING:
		case XVALUE_BYTES:
			return pValue->Data.Blob.Size != 0;
		case XVALUE_POINTER:
		case XVALUE_HANDLE:
		case XVALUE_TIME:
			return true;
		case XVALUE_ARRAY:
		case XVALUE_INT_MAP:
		case XVALUE_SET:
		case XVALUE_OBJECT:
			#if defined(XRT_FEATURE_VALUE_CONTAINER)
				return __xrtValueContainerCount(pValue) != 0;
			#else
				return false;
			#endif
		case XVALUE_NULL:
		case XVALUE_INVALID:
		default:
			return false;
	}
}



/* 精确读取布尔值。 */
XRT_API bool xrtValueGetBool(const xvalue* pValue, bool* pResult)
{
	if ( !__xrtValueGetValid(
		pValue,
		XVALUE_BOOL,
		pResult,
		sizeof(*pResult)
	) ) {
		return false;
	}
	*pResult = pValue->Data.Bool;
	return true;
}



/* 精确读取整数值。 */
XRT_API bool xrtValueGetInt(const xvalue* pValue, int64* pResult)
{
	if ( !__xrtValueGetValid(
		pValue,
		XVALUE_INT,
		pResult,
		sizeof(*pResult)
	) ) {
		return false;
	}
	*pResult = pValue->Data.Int;
	return true;
}



/* 精确读取金额值。 */
XRT_API bool xrtValueGetCurrency(const xvalue* pValue, xcurrency* pResult)
{
	if ( !__xrtValueGetValid(
		pValue,
		XVALUE_CURRENCY,
		pResult,
		sizeof(*pResult)
	) ) {
		return false;
	}
	*pResult = pValue->Data.Currency;
	return true;
}

static bool __xrtValueGetWide(const xvalue* pValue, xvaluetype Type, void* pResult)
{
	if ( !__xrtValueGetValid(pValue, Type, pResult, sizeof(xuint128)) ) return false;
	xuint128 Words = __xrtValueReadWide(pValue);
	memcpy(pResult, &Words, sizeof(Words));
	return true;
}

XRT_API bool xrtValueGetInt128(const xvalue* pValue, xint128* pResult)
{
	return __xrtValueGetWide(pValue, XVALUE_INT128, pResult);
}

XRT_API bool xrtValueGetUInt128(const xvalue* pValue, xuint128* pResult)
{
	return __xrtValueGetWide(pValue, XVALUE_UINT128, pResult);
}

XRT_API bool xrtValueGetLongCurrency(const xvalue* pValue, xlongcurrency* pResult)
{
	return __xrtValueGetWide(pValue, XVALUE_LONG_CURRENCY, pResult ? &pResult->Raw : NULL);
}


/* 精确读取无符号整数值。 */
XRT_API bool xrtValueGetUInt(const xvalue* pValue, uint64* pResult)
{
	if ( !__xrtValueGetValid(
		pValue,
		XVALUE_UINT,
		pResult,
		sizeof(*pResult)
	) ) {
		return false;
	}
	*pResult = pValue->Data.UInt;
	return true;
}



/* 精确读取字符标量。 */
XRT_API bool xrtValueGetChar(const xvalue* pValue, uint32* pResult)
{
	if ( !__xrtValueGetValid(
		pValue,
		XVALUE_CHAR,
		pResult,
		sizeof(*pResult)
	) ) {
		return false;
	}
	*pResult = (uint32)pValue->Data.UInt;
	return true;
}



/* 精确读取浮点值。 */
XRT_API bool xrtValueGetFloat(const xvalue* pValue, double* pResult)
{
	if ( !__xrtValueGetValid(
		pValue,
		XVALUE_FLOAT,
		pResult,
		sizeof(*pResult)
	) ) {
		return false;
	}
	*pResult = pValue->Data.Float;
	return true;
}



/* 借用字符串视图。 */
XRT_API bool xrtValueGetString(const xvalue* pValue, xstrview* pResult)
{
	if ( !__xrtValueGetValid(
		pValue,
		XVALUE_STRING,
		pResult,
		sizeof(*pResult)
	) ) {
		return false;
	}
	pResult->Data = (cstr)pValue->Data.Blob.Data;
	pResult->Size = pValue->Data.Blob.Size;
	return true;
}



/* 借用二进制视图。 */
XRT_API bool xrtValueGetBytes(const xvalue* pValue, xbytesview* pResult)
{
	if ( !__xrtValueGetValid(
		pValue,
		XVALUE_BYTES,
		pResult,
		sizeof(*pResult)
	) ) {
		return false;
	}
	pResult->Data = pValue->Data.Blob.Data;
	pResult->Size = pValue->Data.Blob.Size;
	return true;
}



/* 精确读取时间值。 */
XRT_API bool xrtValueGetTime(const xvalue* pValue, xtime* pResult)
{
	if ( !__xrtValueGetValid(
		pValue,
		XVALUE_TIME,
		pResult,
		sizeof(*pResult)
	) ) {
		return false;
	}
	*pResult = pValue->Data.Time;
	return true;
}



/* 精确读取不拥有目标的裸指针。 */
XRT_API bool xrtValueGetPointer(const xvalue* pValue, ptr* pResult)
{
	if ( !__xrtValueGetValid(
		pValue,
		XVALUE_POINTER,
		pResult,
		sizeof(*pResult)
	) ) {
		return false;
	}
	*pResult = pValue->Data.Pointer;
	return true;
}



/* 借用句柄及其策略数据。 */
XRT_API bool xrtValueGetHandle(
	const xvalue* pValue,
	ptr* pHandle,
	const xvaluehandleops** pOps,
	ptr* pUserData
)
{
	if ( !__xrtValueGetValid(
		pValue,
		XVALUE_HANDLE,
		pHandle,
		sizeof(*pHandle)
	) ) {
		return false;
	}
	if (
		((pOps != NULL) && !__xrtValueOutputValid(
			pValue,
			pOps,
			sizeof(*pOps)
		)) ||
		((pUserData != NULL) && !__xrtValueOutputValid(
			pValue,
			pUserData,
			sizeof(*pUserData)
		)) ||
		((pOps != NULL) && __xrtRangesOverlap(
			pHandle,
			sizeof(*pHandle),
			pOps,
			sizeof(*pOps)
		)) ||
		((pUserData != NULL) && __xrtRangesOverlap(
			pHandle,
			sizeof(*pHandle),
			pUserData,
			sizeof(*pUserData)
		)) ||
		((pOps != NULL) && (pUserData != NULL) &&
		 __xrtRangesOverlap(
			pOps,
			sizeof(*pOps),
			pUserData,
			sizeof(*pUserData)
		 ))
	) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	*pHandle = pValue->Data.Handle.Data;
	if ( pOps != NULL ) {
		*pOps = pValue->Data.Handle.Ops;
	}
	if ( pUserData != NULL ) {
		*pUserData = pValue->Data.Handle.UserData;
	}
	return true;
}



/* 取走句柄资源；共享该值外壳的观察者随后都看到空句柄。 */
static bool __xrtOwnershipBody_ValueTakeHandle(xvalue* pValue, ptr* pHandle)
{
	if (
		!__xrtValueCanRead(pValue) ||
		!__xrtValueOutputValid(pValue, pHandle, sizeof(*pHandle))
	) {
		return false;
	}
	if ( pValue->Type != XVALUE_HANDLE ) {
		__xrtErrorSetType();
		return false;
	}
	*pHandle = pValue->Data.Handle.Data;
	pValue->Data.Handle.Data = NULL;
	return true;
}

XRT_API bool xrtValueTakeHandle(xvalue* pValue, ptr* pHandle)
{
	XRT_VALUE_MUTATION_RETURN(bool, __xrtOwnershipBody_ValueTakeHandle(pValue, pHandle));
}



static xuint128 __xrtValueSignExtend(int64 iValue)
{
	return (xuint128){ (uint64)iValue, iValue < 0 ? UINT64_MAX : 0 };
}

static bool __xrtValueWideWordsEqual(xuint128 Left, xuint128 Right)
{
	return (Left.Low == Right.Low) && (Left.High == Right.High);
}

bool __xrtValueTruncateFloatMagnitude(double Value, xuint128* pMagnitude,
	bool* pNegative, bool* pFractional)
{
	const uint64 FractionMask = UINT64_C(0x000FFFFFFFFFFFFF);
	uint64 Bits;
	memcpy(&Bits, &Value, sizeof(Bits));
	uint32 iExponent = (uint32)((Bits >> 52u) & 2047u);
	uint64 iFraction = Bits & FractionMask;

	if ( iExponent >= 1023u + 128u ) return false;
	*pNegative = Value < 0.0;
	*pFractional = false;
	if ( iExponent < 1023u ) {
		*pMagnitude = (xuint128){ 0, 0 };
		*pFractional = Value != 0.0;
		return true;
	}
	uint64 iSignificand = iFraction | (UINT64_C(1) << 52u);
	if ( iExponent <= 1075u ) {
		uint32 iShift = 1075u - iExponent;
		*pFractional = (iSignificand & ((UINT64_C(1) << iShift) - 1u)) != 0;
		*pMagnitude = (xuint128){ iSignificand >> iShift, 0 };
	} else {
		uint32 iShift = iExponent - 1075u;
		*pMagnitude = iShift >= 64u ? (xuint128){ 0, iSignificand << (iShift - 64u) } :
			(xuint128){ iSignificand << iShift, iSignificand >> (64u - iShift) };
	}
	return true;
}

static bool __xrtValueIntegerMagnitude(const xvalue* pValue, xuint128* pMagnitude, bool* pNegative)
{
	xuint128 Bits;
	switch ( (xvaluetype)pValue->Type ) {
		case XVALUE_FLOAT: {
			bool bFractional;
			return __xrtValueTruncateFloatMagnitude(pValue->Data.Float, pMagnitude,
				pNegative, &bFractional) && !bFractional;
		}
		case XVALUE_UINT:
		case XVALUE_CHAR:
			*pMagnitude = (xuint128){ pValue->Data.UInt, 0 };
			*pNegative = false;
			return true;
		case XVALUE_UINT128:
			*pMagnitude = __xrtValueReadWide(pValue);
			*pNegative = false;
			return true;
		case XVALUE_INT:
			Bits = __xrtValueSignExtend(pValue->Data.Int);
			break;
		case XVALUE_INT128:
			Bits = __xrtValueReadWide(pValue);
			break;
		default:
			return false;
	}
	*pNegative = (Bits.High >> 63u) != 0;
	if ( *pNegative ) {
		Bits.Low = UINT64_C(0) - Bits.Low;
		Bits.High = ~Bits.High + (Bits.Low == 0);
	}
	*pMagnitude = Bits;
	return true;
}

/* A wide integer may equal an existing FLOAT. Reuse that value's hash only
   when encoding every bit of the integer in binary64 is possible. */
static bool __xrtValueWideFloatBits(xuint128 Magnitude, bool bNegative, uint64* pBits)
{
	uint64 iTop = Magnitude.High ? Magnitude.High : Magnitude.Low;
	uint32 iExponent = Magnitude.High ? 64u : 0;
	while ( (iTop >>= 1u) != 0 ) ++iExponent;

	/* Called only outside the legacy 64-bit hash domain. */
	uint32 iShift = iExponent - 52u;
	uint64 iSignificand;
	if ( iShift >= 64u ) {
		uint32 iHighShift = iShift - 64u;
		if ( Magnitude.Low || (Magnitude.High & ((UINT64_C(1) << iHighShift) - 1u)) ) return false;
		iSignificand = Magnitude.High >> iHighShift;
	} else {
		if ( Magnitude.Low & ((UINT64_C(1) << iShift) - 1u) ) return false;
		iSignificand = (Magnitude.High << (64u - iShift)) | (Magnitude.Low >> iShift);
	}
	*pBits = ((uint64)bNegative << 63u) | ((uint64)(1023u + iExponent) << 52u) |
		(iSignificand & UINT64_C(0x000FFFFFFFFFFFFF));
	return true;
}

static uint64 __xrtValueWideIntegerHash(const xvalue* pValue)
{
	xuint128 Magnitude = { 0, 0 };
	bool bNegative = false;
	uint64 Bits;
	(void)__xrtValueIntegerMagnitude(pValue, &Magnitude, &bNegative);
	if ( Magnitude.High == 0 ) {
		if ( !bNegative ) {
			return __xrtValueTaggedHash(Magnitude.Low <= (uint64)INT64_MAX ?
				XVALUE_INT : XVALUE_UINT, Magnitude.Low);
		}
		if ( Magnitude.Low <= (UINT64_C(1) << 63u) ) {
			return __xrtValueTaggedHash(XVALUE_INT, UINT64_C(0) - Magnitude.Low);
		}
	}
	if ( __xrtValueWideFloatBits(Magnitude, bNegative, &Bits) ) {
		return __xrtValueTaggedHash(XVALUE_FLOAT, Bits);
	}
	return __xrtValueTaggedHash(bNegative ? XVALUE_INT128 : XVALUE_UINT128,
		Magnitude.Low ^ __xrtValueMix(Magnitude.High));
}

static bool __xrtValueWideIntegerEqual(const xvalue* pLeft, const xvalue* pRight)
{
	xuint128 Left, Right;
	bool bLeftNegative, bRightNegative;
	return __xrtValueIntegerMagnitude(pLeft, &Left, &bLeftNegative) &&
		__xrtValueIntegerMagnitude(pRight, &Right, &bRightNegative) &&
		(bLeftNegative == bRightNegative) && __xrtValueWideWordsEqual(Left, Right);
}

/* 不报告错误地计算已验证可哈希值。 */
uint64 __xrtValueHashKnown(const xvalue* pValue)
{
	uint64 iBits;
	uint64 iUnsigned;
	int64 iInteger;
	uint64 iHash;

	if ( pValue->IdentityHash != NULL ) {
		iHash = pValue->IdentityHash(pValue, pValue->IdentityUserData);
		/* TypeId is part of the identity domain even when two domains happen to
		 * return the same payload hash. */
		return iHash ^ (pValue->TypeId + UINT64_C(0x9E3779B97F4A7C15) +
			(iHash << 6) + (iHash >> 2));
	}

	switch ( (xvaluetype)pValue->Type ) {
		case XVALUE_NULL:
			return __xrtValueTaggedHash(XVALUE_NULL, 0);
		case XVALUE_BOOL:
			return __xrtValueTaggedHash(XVALUE_BOOL, pValue->Data.Bool ? 1u : 0u);
		case XVALUE_INT:
			return __xrtValueTaggedHash(XVALUE_INT, (uint64)pValue->Data.Int);
		case XVALUE_UINT:
			return pValue->Data.UInt <= (uint64)INT64_MAX
				? __xrtValueTaggedHash(XVALUE_INT, pValue->Data.UInt)
				: __xrtValueTaggedHash(XVALUE_UINT, pValue->Data.UInt);
		case XVALUE_CHAR:
			/* Character/integer equality requires the same canonical hash. */
			return __xrtValueTaggedHash(XVALUE_INT, pValue->Data.UInt);
		case XVALUE_FLOAT:
			if ( __xrtValueFloatToInt(pValue->Data.Float, &iInteger) ) {
				return __xrtValueTaggedHash(XVALUE_INT, (uint64)iInteger);
			}
			if ( __xrtValueFloatToUInt(pValue->Data.Float, &iUnsigned) ) {
				return __xrtValueTaggedHash(XVALUE_UINT, iUnsigned);
			}
			if ( isnan(pValue->Data.Float) ) {
				iBits = UINT64_C(0x7FF8000000000000);
			} else {
				memcpy(&iBits, &pValue->Data.Float, sizeof(iBits));
			}
			return __xrtValueTaggedHash(XVALUE_FLOAT, iBits);
		case XVALUE_STRING:
			return __xrtValueTaggedHash(
				XVALUE_STRING,
				xrtHash64(pValue->Data.Blob.Data, pValue->Data.Blob.Size)
			);
		case XVALUE_BYTES:
			return __xrtValueTaggedHash(
				XVALUE_BYTES,
				xrtHash64(pValue->Data.Blob.Data, pValue->Data.Blob.Size)
			);
		case XVALUE_TIME:
			return __xrtValueTaggedHash(XVALUE_TIME, (uint64)pValue->Data.Time);
		case XVALUE_CURRENCY:
			return __xrtValueTaggedHash(XVALUE_CURRENCY, (uint64)pValue->Data.Currency);
		case XVALUE_INT128:
		case XVALUE_UINT128:
			return __xrtValueWideIntegerHash(pValue);
		case XVALUE_LONG_CURRENCY:
		{
			xuint128 Words = __xrtValueReadWide(pValue);
			uint64 iExtension = (Words.Low >> 63u) ? UINT64_MAX : 0;
			return Words.High == iExtension ? __xrtValueTaggedHash(XVALUE_CURRENCY, Words.Low) :
				__xrtValueTaggedHash(XVALUE_LONG_CURRENCY, Words.Low ^ __xrtValueMix(Words.High));
		}
		case XVALUE_POINTER:
			return __xrtValueTaggedHash(
				XVALUE_POINTER,
				(uint64)(uintptr_t)pValue->Data.Pointer
			);
		case XVALUE_HANDLE:
			return __xrtValueTaggedHash(
				XVALUE_HANDLE,
				pValue->Data.Handle.Ops->Hash(
					pValue->Data.Handle.Data,
					pValue->Data.Handle.UserData
				)
			);
		default:
			return 0;
	}
}



/* 判断两个数值是否在无损转换后相等。 */
static bool __xrtValueNumberEqual(const xvalue* pLeft, const xvalue* pRight)
{
	int64 iInteger;
	uint64 iUnsigned;
	bool bLeftUnsigned =
		(pLeft->Type == XVALUE_UINT) || (pLeft->Type == XVALUE_CHAR);
	bool bRightUnsigned =
		(pRight->Type == XVALUE_UINT) || (pRight->Type == XVALUE_CHAR);

	if ( (pLeft->Type == XVALUE_INT) && (pRight->Type == XVALUE_INT) ) {
		return pLeft->Data.Int == pRight->Data.Int;
	}
	if ( bLeftUnsigned && bRightUnsigned ) {
		return pLeft->Data.UInt == pRight->Data.UInt;
	}
	if ( (pLeft->Type == XVALUE_FLOAT) && (pRight->Type == XVALUE_FLOAT) ) {
		return (pLeft->Data.Float == pRight->Data.Float) ||
			(isnan(pLeft->Data.Float) && isnan(pRight->Data.Float));
	}
	if ( (pLeft->Type == XVALUE_INT) && bRightUnsigned ) {
		return pLeft->Data.Int >= 0 &&
			(uint64)pLeft->Data.Int == pRight->Data.UInt;
	}
	if ( bLeftUnsigned && (pRight->Type == XVALUE_INT) ) {
		return pRight->Data.Int >= 0 &&
			pLeft->Data.UInt == (uint64)pRight->Data.Int;
	}
	if ( pLeft->Type == XVALUE_FLOAT ) {
		if ( bRightUnsigned ) {
			return __xrtValueFloatToUInt(pLeft->Data.Float, &iUnsigned) &&
				iUnsigned == pRight->Data.UInt;
		}
		return __xrtValueFloatToInt(pLeft->Data.Float, &iInteger) &&
			iInteger == pRight->Data.Int;
	}
	if ( bLeftUnsigned ) {
		return __xrtValueFloatToUInt(pRight->Data.Float, &iUnsigned) &&
			pLeft->Data.UInt == iUnsigned;
	}
	return __xrtValueFloatToInt(pRight->Data.Float, &iInteger) &&
		iInteger == pLeft->Data.Int;
}



/* 不报告错误地比较两个已验证可哈希值。 */
bool __xrtValueEqualKnown(const xvalue* pLeft, const xvalue* pRight)
{
	if ( pLeft == pRight ) {
		return true;
	}
	if ( (pLeft->IdentityEqual != NULL) || (pRight->IdentityEqual != NULL) ) {
		return (pLeft->IdentityHash != NULL) &&
			(pRight->IdentityHash != NULL) &&
			(pLeft->IdentityHash == pRight->IdentityHash) &&
			(pLeft->IdentityEqual == pRight->IdentityEqual) &&
			(pLeft->IdentityUserData == pRight->IdentityUserData) &&
			(pLeft->TypeId != 0) && (pLeft->TypeId == pRight->TypeId) &&
			pLeft->IdentityEqual(
				pLeft,
				pRight,
				pLeft->IdentityUserData
			);
	}
	if ( (pLeft->Type == XVALUE_INT128) || (pLeft->Type == XVALUE_UINT128) ||
		 (pRight->Type == XVALUE_INT128) || (pRight->Type == XVALUE_UINT128) ) {
		return __xrtValueWideIntegerEqual(pLeft, pRight);
	}
	if ( (pLeft->Type == XVALUE_LONG_CURRENCY) && (pRight->Type == XVALUE_CURRENCY) ) {
		return __xrtValueWideWordsEqual(__xrtValueReadWide(pLeft), __xrtValueSignExtend(pRight->Data.Currency));
	}
	if ( (pRight->Type == XVALUE_LONG_CURRENCY) && (pLeft->Type == XVALUE_CURRENCY) ) {
		return __xrtValueWideWordsEqual(__xrtValueReadWide(pRight), __xrtValueSignExtend(pLeft->Data.Currency));
	}
	if ( ((pLeft->Type == XVALUE_INT) || (pLeft->Type == XVALUE_UINT) ||
		  (pLeft->Type == XVALUE_CHAR) ||
		  (pLeft->Type == XVALUE_FLOAT)) &&
		 ((pRight->Type == XVALUE_INT) || (pRight->Type == XVALUE_UINT) ||
		  (pRight->Type == XVALUE_CHAR) ||
		  (pRight->Type == XVALUE_FLOAT)) ) {
		return __xrtValueNumberEqual(pLeft, pRight);
	}
	if ( pLeft->Type != pRight->Type ) {
		return false;
	}
	switch ( (xvaluetype)pLeft->Type ) {
		case XVALUE_NULL:
			return true;
		case XVALUE_BOOL:
			return pLeft->Data.Bool == pRight->Data.Bool;
		case XVALUE_STRING:
		case XVALUE_BYTES:
			return (pLeft->Data.Blob.Size == pRight->Data.Blob.Size) &&
				((pLeft->Data.Blob.Size == 0) ||
				 (memcmp(
					pLeft->Data.Blob.Data,
					pRight->Data.Blob.Data,
					pLeft->Data.Blob.Size
				 ) == 0));
		case XVALUE_TIME:
			return pLeft->Data.Time == pRight->Data.Time;
		case XVALUE_CURRENCY:
			return pLeft->Data.Currency == pRight->Data.Currency;
		case XVALUE_LONG_CURRENCY:
			return __xrtValueWideWordsEqual(__xrtValueReadWide(pLeft), __xrtValueReadWide(pRight));
		case XVALUE_POINTER:
			return pLeft->Data.Pointer == pRight->Data.Pointer;
		case XVALUE_HANDLE:
			return (pLeft->Data.Handle.Ops == pRight->Data.Handle.Ops) &&
				(pLeft->Data.Handle.UserData == pRight->Data.Handle.UserData) &&
				(pLeft->Data.Handle.Ops->Equal != NULL) &&
				pLeft->Data.Handle.Ops->Equal(
					pLeft->Data.Handle.Data,
					pRight->Data.Handle.Data,
					pLeft->Data.Handle.UserData
				);
		default:
			return false;
	}
}



/* 为可哈希标量计算稳定哈希。 */
static bool __xrtOwnershipBody_ValueHash(const xvalue* pValue, uint64* pHash)
{
	const xvalue* tValues[1];
	xerror* pPrior;
	xerror* pFailure;
	uint64 iHash;

	if ( !__xrtValueCanRead(pValue) ||
		!__xrtValueOutputValid(pValue, pHash, sizeof(*pHash)) ) {
		return false;
	}
	if ( (__xrtValueContainerType((xvaluetype)pValue->Type) &&
		  pValue->IdentityHash == NULL) ||
		 ((pValue->Type == XVALUE_HANDLE) &&
		  ((pValue->Data.Handle.Ops->Hash == NULL) ||
		   (pValue->Data.Handle.Ops->Equal == NULL))) ) {
		__xrtErrorSetType();
		return false;
	}
	/* Built-in scalar hashes are infallible after validation. Keep their hot
	 * path free of callback error scopes; custom identities are not scalars. */
	if ( pValue->Type != XVALUE_HANDLE && pValue->IdentityHash == NULL ) {
		*pHash = __xrtValueHashKnown(pValue);
		return true;
	}
	pPrior = xrtTakeError();
	if ( pValue->Type == XVALUE_HANDLE ) {
		tValues[0] = pValue;
		if ( !__xrtValueCallbackProtect(tValues, 1) ) {
			xrtErrorFree(pPrior);
			return false;
		}
		iHash = __xrtValueHashKnown(pValue);
		pFailure = xrtTakeError();
		__xrtValueCallbackUnprotect(tValues, 1);
	} else {
		iHash = __xrtValueHashKnown(pValue);
		pFailure = xrtTakeError();
	}
	if ( pFailure != NULL ) {
		xrtErrorFree(pPrior);
		xrtClearError(); xrtSetErrorTake(pFailure);
		return false;
	}
	xrtClearError(); xrtSetErrorTake(pPrior);
	*pHash = iHash;
	return true;
}

XRT_API bool xrtValueHash(const xvalue* pValue, uint64* pHash)
{
	XRT_VALUE_MUTATION_RETURN(bool, __xrtOwnershipBody_ValueHash(pValue, pHash));
}



/* 按数值与标量内容判断两个值相等。 */
static bool __xrtOwnershipBody_ValueScalarEqual(
	const xvalue* pLeft,
	const xvalue* pRight
)
{
	const xvalue* tValues[2];
	bool bEqual;

	if ( !__xrtValueCanRead(pLeft) || !__xrtValueCanRead(pRight) ) {
		return false;
	}
	if (
		__xrtValueContainerType((xvaluetype)pLeft->Type) ||
		__xrtValueContainerType((xvaluetype)pRight->Type)
	) {
		__xrtErrorSetType();
		return false;
	}
	if (
		(pLeft != pRight) &&
		(
			((pLeft->Type == XVALUE_HANDLE) &&
			 (pLeft->Data.Handle.Ops->Equal == NULL)) ||
			((pRight->Type == XVALUE_HANDLE) &&
			 (pRight->Data.Handle.Ops->Equal == NULL))
		)
	) {
		__xrtErrorSetType();
		return false;
	}
	if ( (pLeft != pRight) &&
		 (pLeft->Type == XVALUE_HANDLE) &&
		 (pRight->Type == XVALUE_HANDLE) &&
		 (pLeft->Data.Handle.Ops == pRight->Data.Handle.Ops) &&
		 (pLeft->Data.Handle.UserData == pRight->Data.Handle.UserData) ) {
		xerror* pPrior = xrtTakeError();
		xerror* pFailure;
		tValues[0] = pLeft;
		tValues[1] = pRight;
		if ( !__xrtValueCallbackProtect(tValues, 2) ) {
			xrtErrorFree(pPrior);
			return false;
		}
		bEqual = __xrtValueEqualKnown(pLeft, pRight);
		pFailure = xrtTakeError();
		__xrtValueCallbackUnprotect(tValues, 2);
		if ( pFailure != NULL ) {
			xrtErrorFree(pPrior); xrtClearError(); xrtSetErrorTake(pFailure);
			return false;
		}
		xrtClearError(); xrtSetErrorTake(pPrior);
		return bEqual;
	}
	return __xrtValueEqualKnown(pLeft, pRight);
}

XRT_API bool xrtValueScalarEqual(const xvalue* pLeft, const xvalue* pRight)
{
	XRT_VALUE_MUTATION_RETURN(bool, __xrtOwnershipBody_ValueScalarEqual(pLeft, pRight));
}

#endif
