#ifndef XRT_BUCKET_TAKE_CACHE
#define XRT_BUCKET_TAKE_CACHE 1
#endif
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"



#if XRT_BUCKET_TAKE_CACHE
/* 扩大保守界限，确保任意分配器布局下都覆盖精查、重复命中及失效。 */
static bool testTakeCache(void)
{
	xset Table;
	uint64 i, out, other = 0;
	xrtallocationbounds Bounds = { 0, UINTPTR_MAX };
	bool bOk = false;
	ptr pTail;

	if ( !xrtSetInitAligned(&Table, sizeof(i), 64) ) return false;
	if ( !xrtSetReserve(&Table, 512) ) goto done;
	for ( i = 0; i < 6; i++ ) if ( !xrtSetAdd(&Table, &i) ) goto done;
	pTail = Table.Buckets + Table.BucketCount;
	memcpy(pTail, &Bounds, sizeof(Bounds));
	i = 0;
	if ( !xrtSetTake(&Table, &i, &out) || out != i ||
		 !__xrtBucketTakeHit(pTail, &out) || __xrtSetOwnsRange(&Table, &other, sizeof(other)) ||
		 !__xrtBucketTakeHit(pTail, &out) ) goto done;
	i = 1;
	if ( !xrtSetTake(&Table, &i, &out) || out != i ) goto done;
	i = 2;
	if ( xrtSetTake(&Table, &i, (bytes)pTail + sizeof(Bounds)) ||
		 xrtSetTake(&Table, &i, (bytes)xrtSetGet(&Table, &i) - 1) ) goto done;
	xrtClearError();
	i = 6;
	if ( !xrtSetAdd(&Table, &i) || __xrtBucketTakeHit(pTail, &out) ||
		 !xrtSetTake(&Table, &i, &out) || !__xrtBucketTakeHit(pTail, &out) ||
		 !xrtSetReserve(&Table, 4096) ||
		 __xrtBucketTakeHit(Table.Buckets + Table.BucketCount, &out) ) goto done;
	bOk = true;
done:
	xrtSetUnit(&Table);
	return bOk;
}
#endif



/* 单头文件必须独立提供集合插入顺序和集合运算。 */
int main(void)
{
#if XRT_BUCKET_TAKE_CACHE
	if ( !testTakeCache() ) return 10;
#endif
	xset tLeft;
	xset tRight;
	xset* pUnion;
	xsetiter tIterator;
	int iOne = 1;
	int iTwo = 2;

	if ( !xrtSetInit(&tLeft, sizeof(int)) ||
		!xrtSetInit(&tRight, sizeof(int)) ) {
		return 1;
	}
	if ( !xrtSetAdd(&tLeft, &iOne) || !xrtSetAdd(&tRight, &iTwo) ) {
		return 2;
	}
	if ( !xrtSetIsDisjoint(&tLeft, &tRight) ) {
		return 3;
	}
	pUnion = xrtSetUnion(&tLeft, &tRight);
	if ( (pUnion == NULL) || (xrtSetCount(pUnion) != 2) ) {
		return 4;
	}
	if ( !xrtSetIterBegin(pUnion, &tIterator) ||
		(*(const int*)xrtSetIterNext(&tIterator) != 1) ) {
		return 5;
	}
	xrtSetIterEnd(&tIterator);
	xrtSetDestroy(pUnion);
	xrtSetUnit(&tRight);
	xrtSetUnit(&tLeft);
	return 0;
}
