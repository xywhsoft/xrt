#ifndef XRT_INTERNAL_POOL_H
#define XRT_INTERNAL_POOL_H

#include "xrt_memory.h"



#define XRT_POOL_PAGE_FLAG_READY		0x0001u
#define XRT_POOL_PAGE_FLAG_VISITING	0x0002u
#define XRT_POOL_FLAG_READY			0x0001u
#define XRT_POOL_FLAG_VISITING		0x0002u
#define XRT_POOL_FLAG_TREE_BOUNDS	0x0004u
#define XRT_MEMPOOL_FLAG_READY		0x0001u
#define XRT_MEMPOOL_FLAG_VISITING	0x0002u



/* 计算始终能把用户地址移出底层分配起点的对齐分配大小。 */
static inline bool __xrtPoolAlignedAllocationSize(
	size_t iPayloadSize,
	size_t iAlignment,
	size_t* pAllocationSize
)
{
	if ( iPayloadSize > (SIZE_MAX - iAlignment) ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}
	*pAllocationSize = iPayloadSize + iAlignment;
	return true;
}



/* 返回底层分配起点之后的第一个对齐地址，避免池对象冒充全局堆对象。 */
static inline bool __xrtPoolAlignAfter(
	ptr pAllocation,
	size_t iAlignment,
	ptr* pMemory
)
{
	uintptr_t iAddress = (uintptr_t)pAllocation;

	if ( iAddress > (UINTPTR_MAX - iAlignment) ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}
	*pMemory = (ptr)((iAddress + iAlignment) & ~((uintptr_t)iAlignment - 1u));
	return true;
}



#if defined(XRT_FEATURE_POOL_PAGE)
/* 设置带稳定域、操作和错误代码的内存池错误。 */
void __xrtPoolSetError(xerrkind Kind, int32 iCode, cstr sOperation, cstr sMessage);

/* pPage 为空时为固定池合并分配页头和槽区。 */
xpoolpage* __xrtPoolPageBuild(xpoolpage* pPage, size_t iItemSize, size_t iAlignment, size_t iCapacity);

#endif



#if defined(XRT_FEATURE_POOL)

/* 固定池和变长池共享按页基址排序的索引，容量及页数由各自的池维护。 */
size_t __xrtPoolUpperBound(xpoolpage* const* pIndex, size_t iCount, uintptr_t iAddress);
void __xrtPoolIndexInsert(xpoolpage** pIndex, size_t iCount, xpoolpage* pPage);
void __xrtPoolIndexRemove(xpoolpage** pIndex, size_t iCount, size_t iPosition);
xpoolpage* __xrtPoolIndexFind(xpoolpage* const* pIndex, size_t iCount, const void* pMemory, size_t* pPosition);



/* 分配对象并返回所属页，供变长池同步全局页索引。 */
ptr __xrtPoolAllocObject(xpool* pPool, bool bZero, xpoolpage** ppPage);

/* 允许变长池提供已查到的所属页，槽位仍由该页验证。 */
bool __xrtPoolFreeObject(xpool* pPool, ptr pObject, xpoolpage* pPage);



/* 访问期间只能改标记，活动位图保持不变。按页、槽顺序调用两种访问器之一。 */
static inline bool __xrtPoolVisitPages(
	const xpool* pPool,
	xpoolvisitor pObjectVisitor,
	bool (*pBlockVisitor)(ptr, size_t, size_t, ptr),
	ptr pUserData,
	size_t* pVisited
)
{
	for ( const xpoolpage* pPage = pPool->Pages; pPage; pPage = pPage->Next ) {
		size_t iLimit = pPage->NextIndex;
		if ( !(pPage->Flags & XRT_POOL_PAGE_FLAG_READY) ||
			 pPage->Capacity > XRT_POOL_PAGE_CAPACITY || iLimit > pPage->Capacity ) continue;
		for ( size_t i = 0; i < iLimit; i += 64u ) {
			uint64 iBits = pPage->Used[i / 64u];
#if defined(__GNUC__) || defined(__clang__)
			while ( iBits ) {
				size_t j = i + __builtin_ctzll(iBits);
				iBits &= iBits - 1u;
#else
			for ( size_t j = i; iBits; ++j, iBits >>= 1 ) {
				if ( !(iBits & 1u) ) continue;
#endif
				if ( j >= iLimit ) break;
				ptr pObject = pPage->Memory + j * pPage->Stride;
				size_t iIndex = (*pVisited)++;
				if ( pObjectVisitor ) {
					if ( !pObjectVisitor(pObject, iIndex, pUserData) ) return false;
				} else if ( !pBlockVisitor(pObject, pPool->ItemSize, pPool->Alignment, pUserData) ) {
					return false;
				}
			}
		}
	}
	return true;
}



/* 两种池均有连续的全局页索引，逐页设置保护时无需追踪链表。 */
static inline void __xrtPoolProtectPages(xpoolpage* const* pPages, size_t iCount, bool bVisiting)
{
	if ( bVisiting ) {
		for ( size_t i = 0; i < iCount; ++i ) pPages[i]->Flags |= XRT_POOL_PAGE_FLAG_VISITING;
	} else {
		for ( size_t i = 0; i < iCount; ++i ) pPages[i]->Flags &= ~XRT_POOL_PAGE_FLAG_VISITING;
	}
}

#endif

#endif
