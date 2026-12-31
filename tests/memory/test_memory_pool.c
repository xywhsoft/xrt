#include "../test.h"

#include <stdint.h>



/* 验证变长池访问器收到完整且有效的块信息。 */
static bool testMemPoolVisit(
	ptr pMemory,
	size_t iSize,
	size_t iAlignment,
	ptr pUserData
)
{
	size_t* pCount = (size_t*)pUserData;

	testRequire(pMemory != NULL, "memory pool visitor received null block");
	testRequire(iSize != 0, "memory pool visitor received zero size");
	testRequire(iAlignment != 0, "memory pool visitor received zero alignment");
	(*pCount)++;
	return true;
}



/* 在访问到第一个块后停止。 */
static bool testMemPoolVisitStop(
	ptr pMemory,
	size_t iSize,
	size_t iAlignment,
	ptr pUserData
)
{
	(void)pMemory;
	(void)iSize;
	(void)iAlignment;
	(void)pUserData;
	return false;
}



/* 验证上一个变长池操作被活动访问器以稳定错误拒绝。 */
static void testMemPoolRequireVisitError(void)
{
	testRequire(
		xrtErrorKind(xrtGetError()) == XERR_STATE,
		"memory pool visit error kind mismatch"
	);
	testRequire(
		xrtErrorCode(xrtGetError()) == XPOOL_ERROR_VISIT_ACTIVE,
		"memory pool visit error code mismatch"
	);
	xrtClearError();
}



/* 在访问回调中验证结构性修改被拒绝，而标记仍然可用。 */
static bool testMemPoolVisitMutation(
	ptr pMemory,
	size_t iSize,
	size_t iAlignment,
	ptr pUserData
)
{
	xmempool* pPool = (xmempool*)pUserData;
	xpoolpage* pPage = pPool->Pages[0];
	xpool* pClass = (xpool*)pPage->Parent;

	(void)iSize;
	(void)iAlignment;
	testRequire(xrtMemPoolAlloc(pPool, 32) == NULL, "memory alloc should fail during visit");
	testMemPoolRequireVisitError();
	testRequire(
		xrtMemPoolAllocAligned(pPool, 32, 64) == NULL,
		"aligned memory alloc should fail during visit"
	);
	testMemPoolRequireVisitError();
	testRequire(!xrtMemPoolFree(pPool, pMemory), "memory free should fail during visit");
	testMemPoolRequireVisitError();
	testRequire(
		xrtMemPoolRealloc(pPool, pMemory, 64) == NULL,
		"memory realloc should fail during visit"
	);
	testMemPoolRequireVisitError();
	testRequire(xrtMemPoolSweep(pPool) == 0, "memory sweep should fail during visit");
	testMemPoolRequireVisitError();
	testRequire(
		xrtMemPoolFreeMarked(pPool) == 0,
		"memory free-marked should fail during visit"
	);
	testMemPoolRequireVisitError();
	testRequire(xrtMemPoolReset(pPool) == 0, "memory reset should fail during visit");
	testMemPoolRequireVisitError();
	testRequire(xrtMemPoolTrim(pPool, 0) == 0, "memory trim should fail during visit");
	testMemPoolRequireVisitError();
	xrtMemPoolUnit(pPool);
	testMemPoolRequireVisitError();
	xrtMemPoolDestroy(pPool);
	testMemPoolRequireVisitError();
	testRequire(
		!xrtPoolFree(pClass, pMemory),
		"size-class free should fail during memory visit"
	);
	testMemPoolRequireVisitError();
	testRequire(
		!xrtPoolPageFree(pPage, pMemory),
		"page free should fail during memory visit"
	);
	testMemPoolRequireVisitError();
	xrtPoolPageUnit(pPage);
	testMemPoolRequireVisitError();
	xrtPoolDestroy(pClass);
	testMemPoolRequireVisitError();
	testRequire(
		xrtMemPoolVisit(pPool, testMemPoolVisitStop, NULL) == 0,
		"nested memory pool visit should fail"
	);
	testMemPoolRequireVisitError();
	testRequire(
		xrtMemPoolMark(pPool, pMemory),
		"memory pool mark should remain available during visit"
	);
	return false;
}



/* 先遍历尺寸类，再从回调访问所属变长池，不能提前解除保护。 */
static bool testClassVisit(ptr pMemory, size_t iIndex, ptr pUserData)
{
	xmempool* pPool = (xmempool*)pUserData;
	xpoolpage* pPage = pPool->Pages[0];
	(void)iIndex;

	testRequire(!xrtMemPoolVisit(pPool, testMemPoolVisitStop, NULL), "nested owner visit");
	testMemPoolRequireVisitError();
	testRequire(!xrtPoolPageFree(pPage, pMemory), "nested visit lost page guard");
	testMemPoolRequireVisitError();
	xrtMemPoolUnit(pPool);
	testMemPoolRequireVisitError();
	xrtMemPoolDestroy(pPool);
	testMemPoolRequireVisitError();
	return false;
}



/* 跨过旧的 64 页边界，反复移除首、中、尾页，检查存活页仍能定位。 */
static void testPageIndex(void)
{
	xmempool Pool;
	size_t iCount = 65;
	testRequire(xrtMemPoolInit(&Pool, 0), "index init");
	for ( size_t i = 0; i < iCount * 64; ++i ) {
		testRequire(xrtMemPoolAlloc(&Pool, 1024) != NULL, "index allocation");
	}
	testRequire(Pool.PageCount == iCount && !xrtMemPoolTrim(&Pool, 0), "full index");
	while ( iCount ) {
		/* 第一个空页留在索引首位，其余空页自动退还。 */
		size_t iPos = iCount == 65 ? 0 : (iCount % 3 == 0 ? 1 : (iCount % 3 == 1 ? iCount / 2 + 1 : iCount));
		xpoolpage* pPage = Pool.Pages[iPos];
		bytes pMemory = (bytes)pPage->Memory;
		for ( size_t i = 0; i < 64; i++ ) {
			testRequire(xrtMemPoolFree(&Pool, pMemory + i * 1024), "index free");
		}
		iCount--;
		testRequire(Pool.PageCount == iCount + 1, "index count");
		for ( size_t i = 0; i <= iCount; ++i ) {
			testRequire(!i || (uintptr_t)Pool.Pages[i - 1]->Memory <
				(uintptr_t)Pool.Pages[i]->Memory, "index ordering");
			testRequire(xrtMemPoolSize(&Pool, Pool.Pages[i]->Memory) == (i ? 1024u : 0u), "index lookup");
		}
	}
	testRequire(!Pool.LiveCount && !Pool.LiveBytes, "index totals");
	testRequire(xrtMemPoolTrim(&Pool, 0) == 1 && !Pool.PageCount, "index trim");
	xrtMemPoolUnit(&Pool);
}



/* 复用已定位的页仍需检查活动位，不能让失败改变统计。 */
static void testLocatedPage(void)
{
	xmempool Pool;
	testRequire(xrtMemPoolInit(&Pool, 0), "located page init");
	for ( size_t n = 16; n <= 1024; n *= 2 ) {
		ptr pFirst = xrtMemPoolAlloc(&Pool, n);
		ptr pSecond = xrtMemPoolAlloc(&Pool, n);
		testRequire(pFirst && pSecond && xrtMemPoolFree(&Pool, pFirst), "located free");
		testRequire(!xrtMemPoolFree(&Pool, pFirst) && xrtErrorKind(xrtGetError()) == XERR_STATE,
			"located inactive slot");
		xrtClearError();
		testRequire(Pool.LiveCount == 1 && Pool.LiveBytes == n &&
			xrtMemPoolSize(&Pool, pSecond) == n, "located totals");
		testRequire(xrtMemPoolFree(&Pool, pSecond), "located empty page");
	}
	testRequire(!Pool.LiveCount && Pool.AllocCount == Pool.FreeCount, "located count");
	xrtMemPoolUnit(&Pool);
}



/* 多个尺寸类交错分配、同时缩页后，检查页索引与独立大块的统计。 */
static void testCollectIndex(void)
{
	xmempool Pool;
	ptr Keep[3];
	const size_t iCount = 3 * XRT_POOL_PAGE_CAPACITY;

	testRequire(xrtMemPoolInit(&Pool, 32), "collect index init");
	for ( size_t i = 0; i < iCount; i++ ) {
		ptr a = xrtMemPoolAlloc(&Pool, 16);
		ptr b = xrtMemPoolAlloc(&Pool, 32);
		testRequire(a && b, "collect index alloc");
		if ( !i ) {
			Keep[0] = a;
			Keep[1] = b;
		}
	}
	Keep[2] = xrtMemPoolAlloc(&Pool, 1024);
	testRequire(Keep[2] && xrtMemPoolAlloc(&Pool, 2048), "collect large alloc");
	for ( size_t i = 0; i < 3; i++ ) {
		testRequire(xrtMemPoolMark(&Pool, Keep[i]), "collect index mark");
	}
	testRequire(Pool.PageCount == 6 && xrtMemPoolSweep(&Pool) == 2 * iCount - 1, "collect index sweep");
	testRequire(Pool.PageCount == 4 && Pool.LiveCount == 3 && Pool.LiveBytes == 16 + 32 + 1024,
		"collect index totals");
	for ( size_t i = 1; i < Pool.PageCount; i++ ) {
		testRequire((uintptr_t)Pool.Pages[i - 1] < (uintptr_t)Pool.Pages[i], "collect index order");
	}
	testRequire(!xrtMemPoolFreeMarked(&Pool), "collect index stale marks");
	for ( size_t i = 0; i < 3; i++ ) {
		testRequire(xrtMemPoolOwns(&Pool, Keep[i]), "collect index lookup");
	}
	testRequire(xrtMemPoolMark(&Pool, Keep[0]) && xrtMemPoolMark(&Pool, Keep[2]), "collect remark");
	testRequire(xrtMemPoolFreeMarked(&Pool) == 2 && Pool.PageCount == 3 &&
		Pool.LiveBytes == 32 && !Pool.LargeCount && !Pool.LargeDeleted, "collect marked totals");
	testRequire(xrtMemPoolReset(&Pool) == 1 && Pool.PageCount == 2 &&
		!Pool.LiveBytes && Pool.AllocCount == Pool.FreeCount, "collect index reset");
	testRequire(xrtMemPoolTrim(&Pool, 0) == 2 && !Pool.PageCount, "collect index trim");
	xrtMemPoolUnit(&Pool);
}



/* 验证变长池尺寸类、大块、对齐、哈希登记、重分配和 GC。 */
int main(void)
{
	xmempool tPool;
	xmempool tOther;
	xmempool tCompact;
	xmempool* pGuard;
	xmempoolinfo tInfo;
	ptr p1;
	ptr p16;
	ptr p17;
	ptr p100;
	ptr p101;
	ptr pAligned;
	ptr pResize;
	ptr pZero;
	ptr pZeroed;
	ptr arrLarge[96];
	ptr arrCompact[12];
	ptr pGuardMemory;
	size_t iLargeCapacity;
	size_t iVisited = 0;
	int iForeign = 0;

	testPageIndex();
	testCollectIndex();
	testLocatedPage();
	testRequire(xrtMemPoolInit(&tPool, 100), "variable pool init failed");
	p1 = xrtMemPoolAlloc(&tPool, 1);
	p16 = xrtMemPoolAlloc(&tPool, 16);
	p17 = xrtMemPoolAlloc(&tPool, 17);
	p100 = xrtMemPoolAlloc(&tPool, 100);
	p101 = xrtMemPoolAlloc(&tPool, 101);
	pAligned = xrtMemPoolAllocAligned(&tPool, 7, 64);
	testRequire(
		(p1 != NULL) && (p16 != NULL) && (p17 != NULL) &&
		(p100 != NULL) && (p101 != NULL) && (pAligned != NULL),
		"variable pool boundary allocation failed"
	);
	testRequire(xrtMemPoolSize(&tPool, p1) == 16, "size class 1 mismatch");
	testRequire(xrtMemPoolSize(&tPool, p16) == 16, "size class 16 mismatch");
	testRequire(xrtMemPoolSize(&tPool, p17) == 32, "size class 17 mismatch");
	testRequire(xrtMemPoolSize(&tPool, p100) == 112, "partial final size class mismatch");
	testRequire(xrtMemPoolSize(&tPool, p101) == 101, "large fallback size mismatch");
	testRequire(((uintptr_t)pAligned % 64) == 0, "large explicit alignment mismatch");
	testRequire(xrtMemPoolSize(&tPool, pAligned) == 7, "aligned block size mismatch");
	pZero = xrtMemPoolAlloc(&tPool, 0);
	testRequire(pZero != NULL, "zero-size pool allocation failed");
	testRequire(xrtMemPoolSize(&tPool, pZero) >= 1, "zero-size allocation has no usable byte");
	testRequire(xrtMemPoolFree(&tPool, pZero), "zero-size allocation free failed");
	pZeroed = xrtMemPoolCalloc(&tPool, 0, 0);
	testRequire(pZeroed != NULL, "zero-size pool calloc failed");
	testRequire(((bytes)pZeroed)[0] == 0, "zero-size pool calloc did not clear usable byte");
	testRequire(xrtMemPoolFree(&tPool, pZeroed), "zero-size calloc free failed");

	testRequire(xrtMemPoolInit(&tOther, 100), "second variable pool init failed");
	testRequire(!xrtMemPoolFree(&tOther, p1), "cross-variable-pool free should fail");
	testRequire(xrtErrorKind(xrtGetError()) == XERR_ARGUMENT, "cross-pool error kind mismatch");
	xrtClearError();
	#if defined(XRT_FEATURE_MEMORY_DEBUG)
		/* 调试堆拒绝显式池对象，并且不得破坏对象的池归属。 */
		xrtFree(p1);
		testRequire(
			xrtErrorKind(xrtGetError()) == XERR_ARGUMENT,
			"global heap accepted a variable-pool object"
		);
		xrtClearError();
		testRequire(
			xrtMemPoolOwns(&tPool, p1),
			"global heap ownership check changed the pool object"
		);
		testRequire(
			xrtRealloc(p1, 32) == NULL,
			"global heap reallocated a variable-pool object"
		);
		testRequire(
			xrtErrorKind(xrtGetError()) == XERR_ARGUMENT,
			"variable-pool realloc error kind mismatch"
		);
		xrtClearError();
		testRequire(
			xrtMemPoolOwns(&tPool, p1),
			"global heap realloc changed the pool object"
		);
		xrtFree(p101);
		testRequire(
			xrtErrorKind(xrtGetError()) == XERR_ARGUMENT,
			"global heap accepted a large variable-pool object"
		);
		xrtClearError();
		testRequire(
			xrtMemPoolOwns(&tPool, p101),
			"global heap ownership check changed the large pool object"
		);
	#endif
	testRequire(!xrtMemPoolFree(&tPool, &iForeign), "foreign variable-pool free should fail");
	xrtClearError();
	testRequire(
		!xrtMemPoolFree(&tPool, (bytes)p1 + 1),
		"interior small-block pointer free should fail"
	);
	testRequire(xrtErrorKind(xrtGetError()) == XERR_ARGUMENT, "small interior error mismatch");
	xrtClearError();
	testRequire(
		!xrtMemPoolFree(&tPool, (bytes)p101 + 1),
		"interior large-block pointer free should fail"
	);
	testRequire(xrtErrorKind(xrtGetError()) == XERR_ARGUMENT, "large interior error mismatch");
	xrtClearError();

	pResize = xrtMemPoolAlloc(&tPool, 20);
	testRequire(pResize != NULL, "realloc source allocation failed");
	memcpy(pResize, "pool-realloc", 13);
	testRequire(
		xrtMemPoolRealloc(&tPool, pResize, 12) == pResize,
		"in-class realloc should keep address"
	);
	pResize = xrtMemPoolRealloc(&tPool, pResize, 300);
	testRequire(pResize != NULL, "growing realloc failed");
	testRequire(memcmp(pResize, "pool-realloc", 12) == 0, "growing realloc lost contents");
	testRequire(xrtMemPoolSize(&tPool, pResize) == 300, "growing realloc size mismatch");

	for ( size_t i = 0; i < 96; i++ ) {
		arrLarge[i] = xrtMemPoolAlloc(&tPool, 200 + i);
		testRequire(arrLarge[i] != NULL, "large hash-table allocation failed");
	}
	for ( size_t i = 0; i < 96; i += 2 ) {
		testRequire(xrtMemPoolFree(&tPool, arrLarge[i]), "large hash-table free failed");
	}
	testRequire(!xrtMemPoolFree(&tPool, arrLarge[0]), "large block double free should fail");
	testRequire(xrtErrorKind(xrtGetError()) == XERR_ARGUMENT, "large double-free error mismatch");
	xrtClearError();
	for ( size_t i = 1; i < 96; i += 2 ) {
		testRequire(xrtMemPoolOwns(&tPool, arrLarge[i]), "large hash-table lookup lost entry");
	}
	testRequire(
		xrtMemPoolVisit(&tPool, testMemPoolVisit, &iVisited) == 55,
		"memory pool visit count mismatch"
	);
	testRequire(iVisited == 55, "memory pool visitor state mismatch");
	testRequire(
		xrtMemPoolVisit(&tPool, testMemPoolVisitStop, NULL) == 1,
		"memory pool visitor did not stop"
	);

	testRequire(xrtMemPoolMark(&tPool, p1), "small mark failed");
	testRequire(xrtMemPoolMark(&tPool, p101), "large mark failed");
	(void)xrtMemPoolSweep(&tPool);
	testRequire(xrtMemPoolOwns(&tPool, p1), "small marked block was swept");
	testRequire(xrtMemPoolOwns(&tPool, p101), "large marked block was swept");
	testRequire(!xrtMemPoolOwns(&tPool, p16), "unmarked small block survived sweep");
	testRequire(!xrtMemPoolOwns(&tPool, pAligned), "unmarked aligned block survived sweep");
	testRequire(xrtMemPoolSweep(&tPool) == 2, "survivor marks were not cleared");

	p1 = xrtMemPoolCalloc(&tPool, 8, sizeof(uint32));
	testRequire(p1 != NULL, "variable pool calloc failed");
	for ( size_t i = 0; i < 8; i++ ) {
		testRequire(((uint32*)p1)[i] == 0, "variable pool calloc did not clear memory");
	}
	testRequire(xrtMemPoolMark(&tPool, p1), "free-marked mark failed");
	testRequire(xrtMemPoolFreeMarked(&tPool) == 1, "variable pool free-marked mismatch");

	xrtMemPoolGet(&tPool, &tInfo);
	testRequire(tInfo.Cutoff == 100, "variable pool cutoff info mismatch");
	testRequire(tInfo.ClassCount == 7, "variable pool class count mismatch");
	testRequire(tInfo.LiveCount == 0, "variable pool should be empty");
	testRequire(tInfo.LiveBytes == 0, "variable pool live bytes should be zero");
	testRequire(tInfo.AllocCount == tInfo.FreeCount, "variable pool counters are unbalanced");
	testRequire(xrtMemPoolTrim(&tPool, 0) <= tInfo.PageCount, "variable pool trim count invalid");

	testRequire(
		xrtMemPoolCalloc(&tPool, SIZE_MAX, 2) == NULL,
		"variable pool calloc overflow should fail"
	);
	testRequire(xrtErrorKind(xrtGetError()) == XERR_RANGE, "calloc overflow error kind mismatch");
	xrtClearError();
	xrtMemPoolUnit(&tOther);
	testRequire(!xrtMemPoolInit(&tOther, SIZE_MAX), "overflowing cutoff should fail");
	testRequire(xrtErrorKind(xrtGetError()) == XERR_RANGE, "cutoff overflow error kind mismatch");
	xrtClearError();

	/* 删除密集的大块登记表原容量重建，不因墓碑而无意义扩容。 */
	testRequire(xrtMemPoolInit(&tCompact, 16), "compact memory pool init failed");
	for ( size_t i = 0; i < 11; i++ ) {
		arrCompact[i] = xrtMemPoolAlloc(&tCompact, 17);
		testRequire(arrCompact[i] != NULL, "compact registry allocation failed");
	}
	testRequire(tCompact.LargeCapacity == 16, "compact registry initial capacity mismatch");
	/* 距扩容只差一项时，替换一个块不应触发同容量整表重建。 */
	uintptr_t iTable = (uintptr_t)tCompact.Large;
	testRequire(xrtMemPoolFree(&tCompact, arrCompact[0]), "registry replacement free");
	arrCompact[0] = xrtMemPoolAlloc(&tCompact, 81);
	testRequire(arrCompact[0] && (uintptr_t)tCompact.Large == iTable &&
		tCompact.LargeCount == 11 && tCompact.LargeCapacity == 16,
		"registry replacement rebuilt table");
	for ( size_t i = 0; i < 11; i++ ) {
		testRequire(xrtMemPoolSize(&tCompact, arrCompact[i]) == (i ? 17u : 81u),
			"registry replacement lookup");
	}
	for ( size_t i = 0; i < 8; i++ ) {
		testRequire(xrtMemPoolFree(&tCompact, arrCompact[i]), "compact registry free failed");
	}
	arrCompact[11] = xrtMemPoolAlloc(&tCompact, 17);
	testRequire(arrCompact[11] != NULL, "compact registry reuse allocation failed");
	testRequire(tCompact.LargeCapacity == 16, "tombstones caused registry growth");
	testRequire(tCompact.LargeDeleted == 0, "registry tombstones were not compacted");
	iLargeCapacity = tCompact.LargeCapacity;
	testRequire(xrtMemPoolReset(&tCompact) == 4, "compact registry reset count mismatch");
	testRequire(tCompact.LargeDeleted == 0, "reset left registry tombstones");
	arrCompact[0] = xrtMemPoolAlloc(&tCompact, 17);
	testRequire(arrCompact[0] != NULL, "registry allocation after reset failed");
	testRequire(
		tCompact.LargeCapacity == iLargeCapacity,
		"registry grew after reset without pressure"
	);
	xrtMemPoolUnit(&tCompact);

	/* 访问器建立稳定迭代边界，并允许回调执行标记。 */
	pGuard = xrtMemPoolCreate(16);
	testRequire(pGuard != NULL, "memory pool visit guard create failed");
	pGuardMemory = xrtMemPoolAlloc(pGuard, 16);
	testRequire(pGuardMemory != NULL, "memory pool visit guard allocation failed");
	testRequire(xrtPoolVisit((xpool*)pGuard->Pages[0]->Parent, testClassVisit, pGuard) == 1,
		"size class visit count mismatch");
	testRequire(
		xrtMemPoolVisit(pGuard, testMemPoolVisitMutation, pGuard) == 1,
		"memory pool visit guard count mismatch"
	);
	testRequire(
		xrtMemPoolOwns(pGuard, pGuardMemory),
		"memory pool visitor changed allocation set"
	);
	testRequire(xrtMemPoolSweep(pGuard) == 0, "memory pool visitor mark was not preserved");
	testRequire(xrtMemPoolSweep(pGuard) == 1, "memory pool visitor mark was not cleared");
	xrtMemPoolDestroy(pGuard);

	xrtMemPoolUnit(&tPool);
	printf("[PASS] variable memory pool\n");
	return 0;
}
