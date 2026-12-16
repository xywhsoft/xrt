#ifndef XRT_BUCKET_TAKE_CACHE
#define XRT_BUCKET_TAKE_CACHE 1
#endif
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"



/* 在单头映射中初始化一个新整数值。 */
static bool testSingleMapInit(
	xbytesview Key,
	ptr pValue,
	ptr pUserData
)
{
	(void)Key;
	*(int*)pValue = *(int*)pUserData;
	return true;
}



#if XRT_BUCKET_TAKE_CACHE
/* 扩大保守界限，确保任意分配器布局下都覆盖精查、重复命中及失效。 */
static bool testTakeCache(void)
{
	xmap Table;
	uint64 i, out, other = 0;
	xbytesview Key = { (cbytes)&i, sizeof(i) };
	xrtallocationbounds Bounds = { 0, UINTPTR_MAX };
	bool bOk = false;
	ptr pTail;

	if ( !xrtMapInitAligned(&Table, sizeof(i), 64) ) return false;
	if ( !xrtMapReserve(&Table, 512) ) goto done;
	for ( i = 0; i < 6; i++ ) if ( !xrtMapSet(&Table, Key, &i) ) goto done;
	pTail = Table.Buckets + Table.BucketCount;
	memcpy(pTail, &Bounds, sizeof(Bounds));
	i = 0;
	if ( !xrtMapTake(&Table, Key, &out) || out != i ||
		 !__xrtBucketTakeHit(pTail, &out) || __xrtMapOwnsRange(&Table, &other, sizeof(other)) ||
		 !__xrtBucketTakeHit(pTail, &out) ) goto done;
	i = 1;
	if ( !xrtMapTake(&Table, Key, &out) || out != i ) goto done;
	i = 2;
	if ( xrtMapTake(&Table, Key, (bytes)pTail + sizeof(Bounds)) ||
		 xrtMapTake(&Table, Key, (bytes)xrtMapGet(&Table, Key) - 1) ) goto done;
	xrtClearError();
	i = 6;
	if ( !xrtMapSet(&Table, Key, &i) || !__xrtBucketTakeHit(pTail, &out) ||
		 !xrtMapTake(&Table, Key, &out) || !__xrtBucketTakeHit(pTail, &out) ||
		 !xrtMapReserve(&Table, 4096) ||
		 __xrtBucketTakeHit(Table.Buckets + Table.BucketCount, &out) ) goto done;
	bOk = true;
done:
	xrtMapUnit(&Table);
	return bOk;
}
#endif



/* 先把未链接的值槽当作独立接收区，再链接同一分配，稳定复现地址复用。 */
static bool testTakePtrCache(void)
{
	xmap Table;
	xbytesview Key = XRT_BYTES_LITERAL("new");
	xrtallocationbounds Bounds = { 0, UINTPTR_MAX };
	xmapentry* pEntry;
	ptr pTail;
	ptr* pSlot;
	bool bOk = false;

	if ( !xrtMapInitAligned(&Table, sizeof(ptr), 64) ) return false;
	if ( !xrtMapSetPtr(&Table, XRT_BYTES_LITERAL("old"), &Table) ) goto done;
	pTail = Table.Buckets + Table.BucketCount;
	memcpy(pTail, &Bounds, sizeof(Bounds));
	pEntry = __xrtMapAllocEntry(&Table, Key, __xrtMapDefaultHash(Key, NULL), NULL);
	if ( !pEntry ) goto done;
	pSlot = __xrtMapValue(&Table, pEntry);
	*pSlot = &Table;
	bOk = !xrtMapTakePtr(&Table, Key, pSlot) && !*pSlot && !xrtGetError() &&
		__xrtBucketTakeHit(pTail, pSlot);
	*pSlot = &Table;
	__xrtMapLink(&Table, pEntry);
	bOk = bOk && !__xrtBucketTakeHit(pTail, pSlot) &&
		!xrtMapTakePtr(&Table, XRT_BYTES_LITERAL("missing"), pSlot) &&
		xrtErrorKind(xrtGetError()) == XERR_ARGUMENT && *pSlot == &Table;
	xrtClearError();
done:
	xrtMapUnit(&Table);
	return bOk;
}



/* A 的哈希查询 B，B 回查 A。切换执行上下文只允许独立读者通过。 */
static uint64 testNestedHash(xbytesview Key, ptr pData)
{
	xmap* pOther = *(xmap**)pData;

	if ( pOther != NULL ) (void)xrtMapHas(pOther, Key);
	return 0;
}



static uint64 testInnerHash(xbytesview Key, ptr pData)
{
	xmap* pOuter = *(xmap**)pData;
	xrt_error_context Other = { 0 };

	(void)Key;
	if ( pOuter != NULL ) {
		xrt_error_context* pPrevious = __xrtErrorContextSwap(&Other);
		bool bRead = xrtMapCount(pOuter) == 1 && !xrtGetError();

		(void)__xrtErrorContextSwap(pPrevious);
		xrtErrorFree(Other.Error);
		if ( !bRead ) xrtSetErrorKind(XERR_VALUE);
		else (void)xrtMapCount(pOuter);
	}
	return 0;
}



static bool testMapKeyContexts(void)
{
	xmap A, B;
	xmap* pOuter = NULL;
	xmap* pInner = NULL;
	xbytesview Key = XRT_BYTES_LITERAL("k");
	int iValue = 1;
	bool bOk;

	if ( !xrtMapInit(&A, sizeof(int)) || !xrtMapInit(&B, sizeof(int)) ) return false;
	bOk = xrtMapSetKeyPolicy(&A, testNestedHash, __xrtMapDefaultEqual, &pInner) &&
		xrtMapSetKeyPolicy(&B, testInnerHash, __xrtMapDefaultEqual, &pOuter) &&
		xrtMapSet(&A, Key, &iValue) && xrtMapSet(&B, Key, &iValue);
	pInner = &B;
	pOuter = &A;
	xrtClearError();
	bOk = bOk && !xrtMapHas(&A, Key) && xrtErrorKind(xrtGetError()) == XERR_STATE;
	xrtClearError();
	pOuter = NULL;
	bOk = bOk && xrtMapHas(&A, Key) && !xrtGetError();
	xrtMapUnit(&B);
	xrtMapUnit(&A);
	return bOk;
}



/* 单头文件必须独立提供字节键映射、键副本和插入顺序迭代。 */
int main(void)
{
#if XRT_BUCKET_TAKE_CACHE
	if ( !testTakeCache() ) return 10;
#endif
	xmap tMap;
	xmapiter tIterator;
	xbytesview Key;
	int iFirst = 10;
	int iSecond = 20;
	int iThird = 30;
	int* pValue;

	if ( !testMapKeyContexts() ) return 11;
	if ( !testTakePtrCache() ) return 12;
	if ( !xrtMapInit(&tMap, sizeof(int)) ) {
		return 1;
	}
	if (
		!xrtMapSet(&tMap, XRT_BYTES_LITERAL("first"), &iFirst) ||
		!xrtMapSet(&tMap, XRT_BYTES_LITERAL("second"), &iSecond) ||
		(xrtMapGetOrInit(
			&tMap,
			XRT_BYTES_LITERAL("third"),
			testSingleMapInit,
			&iThird,
			NULL
		) == NULL)
	) {
		xrtMapUnit(&tMap);
		return 2;
	}
	if ( !xrtMapIterBegin(&tMap, &tIterator) ) {
		xrtMapUnit(&tMap);
		return 3;
	}
	pValue = (int*)xrtMapIterNext(&tIterator, &Key);
	if (
		(pValue == NULL) ||
		(*pValue != 10) ||
		(Key.Size != 5) ||
		(memcmp(Key.Data, "first", 5) != 0)
	) {
		xrtMapUnit(&tMap);
		return 4;
	}
	xrtMapIterEnd(&tIterator);
	xrtMapUnit(&tMap);
	return 0;
}
