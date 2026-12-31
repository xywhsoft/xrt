#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"



/* 单头文件拥有型树对象。 */
typedef struct singleitem {
	int Key;
	int Value;
} singleitem;



/* 比较单头文件测试键与对象键。 */
static int singleCompare(const void* pKey, const void* pItem, ptr pUserData)
{
	int iKey = *(const int*)pKey;
	int iItemKey = ((const singleitem*)pItem)->Key;

	(void)pUserData;
	return (iKey > iItemKey) - (iKey < iItemKey);
}



/* 单头文件必须独立提供拥有型树完整生命周期。 */
int main(void)
{
	xavltree tTree;
	xavltreeiter tIterator;
	singleitem tItem = { 5, 50 };
	singleitem* pStored;

	if ( !xrtAVLTreeInit(&tTree, sizeof(singleitem), singleCompare, NULL) ) {
		return 1;
	}
	pStored = (singleitem*)xrtAVLTreeAdd(&tTree, &tItem.Key, &tItem, NULL);
	if ( (pStored == NULL) || (pStored->Value != 50) ) {
		xrtAVLTreeUnit(&tTree);
		return 2;
	}
	if ( xrtAVLTreeFind(&tTree, &tItem.Key) != pStored ) {
		xrtAVLTreeUnit(&tTree);
		return 3;
	}
	if (
		!xrtAVLTreeIterFrom(&tTree, &tItem.Key, &tIterator) ||
		(xrtAVLTreeIterNext(&tIterator) != pStored)
	) {
		xrtAVLTreeUnit(&tTree);
		return 4;
	}
	/* 跨过首档八页的索引容量，逐页核对页头、槽尾及跨界区间。 */
	for ( int i = 0; i < 2305; ++i ) {
		tItem.Key = i;
		if ( !xrtAVLTreeAdd(&tTree, &tItem.Key, &tItem, NULL) ) return 5;
	}
	xpool* pPool = &tTree.Pool;
	if ( pPool->PageCount <= 8 ||
		 !__xrtAVLTreeOwnsRange(&tTree, pPool->Index + pPool->IndexCapacity - 1, 1) ||
		 __xrtAVLTreeOwnsRange(&tTree, &tItem, sizeof(tItem)) ) return 6;
	for ( size_t i = 0; i < pPool->PageCount; ++i ) {
		xpoolpage* pPage = pPool->Index[i];
		if ( !__xrtAVLTreeOwnsRange(&tTree, pPage, 1) ||
			 !__xrtAVLTreeOwnsRange(&tTree, (ptr)((uintptr_t)pPage - 1), 2) ||
			 !__xrtAVLTreeOwnsRange(&tTree, pPage->Memory + pPage->MemorySize - 1, 1) ||
			 __xrtAVLTreeOwnsRange(&tTree, pPage, 0) ) return 7;
	}
	xrtAVLTreeClear(&tTree);
	xrtPoolTrim(pPool, 0);
	if ( pPool->PageCount || !xrtAVLTreeAdd(&tTree, &tItem.Key, &tItem, NULL) ) return 8;
	xrtAVLTreeUnit(&tTree);
	return 0;
}
