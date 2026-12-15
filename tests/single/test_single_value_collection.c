#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"



/* 在第二次增加引用时模拟饱和，验证尾部回滚及下一次提交。 */
static bool testReservedRollback(void)
{
	xvalue* pTarget = xrtValueArray();
	xvalue* pSource = xrtValueArray();
	xvalue *pFirst, *pLast;
	xvaluebacking* pOriginal;
	bool bResult = false;

	if ( !pTarget || !pSource || !xrtValueReserve(pTarget, 64) ||
		 !xrtValueArrayAppend(pTarget, xrtValueBool(true)) ||
		 !xrtValueArrayAppendNew(pSource, xrtValueInt(1000)) ||
		 !xrtValueArrayAppendNew(pSource, xrtValueInt(2000)) ) goto done;
	pOriginal = pTarget->Data.Backing;
	pFirst = xrtValueArrayGet(pSource, 0);
	pLast = xrtValueArrayGet(pSource, 1);
	if ( !pFirst || !pLast || pFirst->RefCount != 1 || pLast->RefCount != 1 ) goto done;
	pLast->RefCount = INT32_MAX;
	bResult = xrtValueArrayExtend(pTarget, pSource);
	pLast->RefCount = 1;
	bResult = !bResult && xrtErrorKind(xrtGetError()) == XERR_STATE &&
		pTarget->Data.Backing == pOriginal && xrtValueCount(pTarget) == 1 &&
		xrtValueArrayGet(pTarget, 0) == xrtValueBool(true) && pFirst->RefCount == 1;
	xrtClearError();
	bResult = bResult && xrtValueArrayExtend(pTarget, pSource) &&
		pTarget->Data.Backing == pOriginal && pFirst->RefCount == 2 && pLast->RefCount == 2;
done:
	xrtValueRelease(pSource);
	xrtValueRelease(pTarget);
	return bResult;
}



/* 单头文件必须独立提供 Value 批量操作和 Set 代数。 */
int main(void)
{
	xvalue* pLeft = xrtValueSet();
	xvalue* pRight = xrtValueSet();
	xvalue* pUnion = NULL;
	xvalue* pMerged = NULL;
	int iResult = 1;

	if ( !testReservedRollback() || (pLeft == NULL) || (pRight == NULL) ||
		 !xrtValueSetAddNew(pLeft, xrtValueInt(1)) ||
		 !xrtValueSetAddNew(pRight, xrtValueInt(2)) ||
		 !xrtValueSetIsDisjoint(pLeft, pRight) ) {
		goto cleanup;
	}
	pUnion = xrtValueSetUnion(pLeft, pRight);
	pMerged = xrtValueClone(pLeft);
	if ( (pUnion == NULL) || (pMerged == NULL) ||
		 !xrtValueSetMerge(pMerged, pRight) ||
		 !xrtValueSetEqual(pMerged, pUnion) ||
		 (xrtValueCount(pUnion) != 2) ) {
		goto cleanup;
	}
	iResult = 0;

cleanup:
	xrtValueRelease(pMerged);
	xrtValueRelease(pUnion);
	xrtValueRelease(pRight);
	xrtValueRelease(pLeft);
	return iResult;
}
