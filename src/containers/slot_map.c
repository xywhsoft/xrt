#include "../internal/xrt_slot_map.h"



#if defined(XRT_FEATURE_SLOT_MAP)

/* 推进结构版本并保留零值作为未初始化状态。 */
static void __xrtSlotMapVersion(xslotmap* pMap)
{
	pMap->Version++;
	if ( pMap->Version == 0 ) {
		pMap->Version = 1;
	}
}



/* 将槽索引和非零代际编码成公开句柄。 */
static xslot __xrtSlotPack(uint32 iIndex, uint32 iGeneration)
{
	return (
		((xslot)iGeneration << 32u) |
		((xslot)iIndex + 1u)
	);
}



/* 校验空闲链头或其后继，避免复用后仍指向刚占用的槽。 */
static inline bool __xrtSlotMapFreeValid(const xslotmap* pMap, uint32 iIndex)
{
	const xslotentry* pEntry;

	if ( iIndex >= pMap->Storage.Count ) return false;

	pEntry = (const xslotentry*)pMap->Storage.Data + iIndex;
	return (pEntry->Value == NULL) && (pEntry->Generation != 0) &&
		(pEntry->NextFree != iIndex) && (pEntry->NextFree != pMap->FreeSlot);
}



/* 槽数组只使用默认对齐，分配起点就是数据起点。 */
static bool __xrtSlotMapValid(const xslotmap* pMap)
{
	const xarray* pStorage;

	if ( pMap == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	pStorage = &pMap->Storage;
	if (
		(pStorage->ItemSize != sizeof(xslotentry)) ||
		(pStorage->Alignment != XRT_ARRAY_ALIGNMENT_DEFAULT) ||
		(pStorage->Data != pStorage->Allocation) ||
		((uintptr_t)pStorage->Data & (XRT_ARRAY_ALIGNMENT_DEFAULT - 1u)) ||
		((pStorage->Data == NULL) != (pStorage->Capacity == 0)) ||
		(pStorage->Capacity > (UINTPTR_MAX - (uintptr_t)pStorage->Data) / sizeof(xslotentry)) ||
		(pStorage->Count > pStorage->Capacity) ||
		(pStorage->Count > UINT32_MAX) ||
		(pMap->Count > pStorage->Count) ||
		(pMap->Version == 0) || (pMap->Reserved != 0) ||
		(pMap->FreeSlot != XRT_SLOT_INDEX_INVALID &&
			!__xrtSlotMapFreeValid(pMap, pMap->FreeSlot))
	) {
		__xrtErrorSetInvalidState();
		return false;
	}
	return true;
}



/* 编码索引为零时无符号减一得到 UINT32_MAX，必定超出槽跨度。 */
static xslotentry* __xrtSlotMapFind(
	const xslotmap* pMap,
	xslot Slot,
	bool bReport
)
{
	uint32 iIndex = (uint32)Slot - 1u;
	uint32 iGeneration = (uint32)(Slot >> 32u);

	if ( (iGeneration != 0) && (iIndex < pMap->Storage.Count) ) {
		xslotentry* pEntry = (xslotentry*)pMap->Storage.Data + iIndex;

		if ( (pEntry->Value != NULL) && (pEntry->Generation == iGeneration) ) {
			return pEntry;
		}
	}
	if ( bReport ) __xrtErrorSetRange();
	return NULL;
}



/* 返回句柄中的零基槽索引。 */
XRT_API uint32 xrtSlotIndex(xslot Slot)
{
	return (Slot >> 32u) ? (uint32)Slot - 1u : XRT_SLOT_INDEX_INVALID;
}



/* 返回句柄中的非零代际。 */
XRT_API uint32 xrtSlotGeneration(xslot Slot)
{
	return (uint32)Slot ? (uint32)(Slot >> 32u) : 0;
}



/* 初始化调用方持有的空槽表。 */
XRT_API bool xrtSlotMapInit(xslotmap* pMap)
{
	if ( pMap == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}

	memset(pMap, 0, sizeof(xslotmap));
	if ( !xrtArrayInit(&pMap->Storage, sizeof(xslotentry)) ) {
		return false;
	}
	pMap->FreeSlot = XRT_SLOT_INDEX_INVALID;
	pMap->Version = 1;
	return true;
}



/* 创建堆上的空槽表。 */
XRT_API xslotmap* xrtSlotMapCreate(void)
{
	xslotmap* pMap = (xslotmap*)xrtMalloc(sizeof(xslotmap));

	if ( pMap == NULL ) {
		return NULL;
	}
	if ( !xrtSlotMapInit(pMap) ) {
		xrtFree(pMap);
		return NULL;
	}
	return pMap;
}



/* 释放槽表存储，但不释放槽内指针指向的对象。 */
XRT_API void xrtSlotMapUnit(xslotmap* pMap)
{
	if ( pMap == NULL ) {
		return;
	}

	xrtArrayUnit(&pMap->Storage);
	memset(pMap, 0, sizeof(xslotmap));
}



/* 释放槽表存储和槽表结构，但不释放槽内对象。 */
XRT_API void xrtSlotMapDestroy(xslotmap* pMap)
{
	if ( pMap == NULL ) {
		return;
	}

	xrtSlotMapUnit(pMap);
	xrtFree(pMap);
}



/* 清空活动槽、推进代际并重建空闲链表。 */
XRT_API void xrtSlotMapClear(xslotmap* pMap)
{
	xslotentry* pEntries;
	uint32 iFree = XRT_SLOT_INDEX_INVALID;

	if ( !__xrtSlotMapValid(pMap) ) {
		return;
	}

	pEntries = (xslotentry*)pMap->Storage.Data;
	for ( uint32 i = (uint32)pMap->Storage.Count; i != 0; ) {
		xslotentry* pEntry = &pEntries[--i];

		/* 仅活动槽推进代际，回零的槽永久退役。 */
		pEntry->Generation += (pEntry->Value != NULL);
		pEntry->Value = NULL;
		if ( pEntry->Generation != 0 ) {
			pEntry->NextFree = iFree;
			iFree = i;
		}
	}
	pMap->FreeSlot = iFree;
	if ( pMap->Count != 0 ) {
		pMap->Count = 0;
		__xrtSlotMapVersion(pMap);
	}
}



/* 保证槽表至少具有指定存储容量。 */
XRT_API bool xrtSlotMapReserve(xslotmap* pMap, size_t iCapacity)
{
	if ( !__xrtSlotMapValid(pMap) ) {
		return false;
	}
	if ( iCapacity > UINT32_MAX ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}

	return __xrtArrayReserveValid(&pMap->Storage, iCapacity);
}



/* 插入非空指针，优先以常数时间复用最近释放的槽。 */
XRT_API xslot xrtSlotMapInsert(xslotmap* pMap, ptr pValue)
{
	xslotentry* pEntry;
	uint32 iIndex;

	if ( !__xrtSlotMapValid(pMap) ) {
		return XRT_SLOT_INVALID;
	}
	if ( pValue == NULL ) {
		__xrtErrorSetInvalidArgument();
		return XRT_SLOT_INVALID;
	}

	if ( pMap->FreeSlot != XRT_SLOT_INDEX_INVALID ) {
		iIndex = pMap->FreeSlot;
		pEntry = (xslotentry*)pMap->Storage.Data + iIndex;
		if ( pEntry->NextFree != XRT_SLOT_INDEX_INVALID &&
			!__xrtSlotMapFreeValid(pMap, pEntry->NextFree) ) {
			__xrtErrorSetInvalidState();
			return XRT_SLOT_INVALID;
		}
		pMap->FreeSlot = pEntry->NextFree;
	} else {
		if ( pMap->Storage.Count >= UINT32_MAX ) {
			__xrtErrorSetSizeOverflow();
			return XRT_SLOT_INVALID;
		}
		iIndex = (uint32)pMap->Storage.Count;
		pEntry = (xslotentry*)__xrtArrayAddValid(&pMap->Storage, 1);
		if ( pEntry == NULL ) {
			return XRT_SLOT_INVALID;
		}
		pEntry->Generation = 1;
	}

	pEntry->Value = pValue;
	pEntry->NextFree = XRT_SLOT_INDEX_INVALID;
	pMap->Count++;
	__xrtSlotMapVersion(pMap);
	return __xrtSlotPack(iIndex, pEntry->Generation);
}



/* 返回有效句柄对应的指针。 */
XRT_API ptr xrtSlotMapGet(const xslotmap* pMap, xslot Slot)
{
	xslotentry* pEntry;

	if ( !__xrtSlotMapValid(pMap) ) {
		return NULL;
	}
	pEntry = __xrtSlotMapFind(pMap, Slot, true);
	return pEntry != NULL ? pEntry->Value : NULL;
}



/* 判断句柄当前是否仍指向活动槽。 */
XRT_API bool xrtSlotMapContains(const xslotmap* pMap, xslot Slot)
{
	if ( !__xrtSlotMapValid(pMap) ) {
		return false;
	}

	return __xrtSlotMapFind(pMap, Slot, false) != NULL;
}



/* 替换有效槽中的非空指针。 */
XRT_API bool xrtSlotMapSet(xslotmap* pMap, xslot Slot, ptr pValue)
{
	xslotentry* pEntry;

	if ( !__xrtSlotMapValid(pMap) ) {
		return false;
	}
	if ( pValue == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	pEntry = __xrtSlotMapFind(pMap, Slot, true);
	if ( pEntry == NULL ) {
		return false;
	}

	pEntry->Value = pValue;
	return true;
}



/* 输出写入前排除槽表自身和整个预留区，避免破坏结构或空闲链。 */
static inline bool __xrtSlotMapOutputValid(
	const xslotmap* pMap,
	const xslotmapiter* pIterator,
	const void* pOut,
	size_t iSize
)
{
	uintptr_t iStart = (uintptr_t)pOut;
	uintptr_t iEnd = iStart + iSize;

	if ( !pOut || iEnd < iStart ) goto invalid;
	if ( pIterator && iStart < (uintptr_t)pIterator + sizeof(*pIterator) &&
		iEnd > (uintptr_t)pIterator ) goto invalid;
	if ( pMap ) {
		uintptr_t iData = (uintptr_t)pMap->Storage.Data;

		if ( iStart < (uintptr_t)pMap + sizeof(*pMap) && iEnd > (uintptr_t)pMap ) goto invalid;
		if ( iStart < iData + pMap->Storage.Capacity * sizeof(xslotentry) &&
			iEnd > iData ) goto invalid;
	}
	return true;

invalid:
	__xrtErrorSetInvalidArgument();
	return false;
}



/* 删除有效槽并让旧句柄永久失效。 */
XRT_API bool xrtSlotMapRemove(xslotmap* pMap, xslot Slot, ptr* pValue)
{
	xslotentry* pEntry;
	ptr pRemoved;

	if ( !__xrtSlotMapValid(pMap) ) {
		return false;
	}
	if ( pValue != NULL && !__xrtSlotMapOutputValid(pMap, NULL, pValue, sizeof(*pValue)) ) {
		return false;
	}
	pEntry = __xrtSlotMapFind(pMap, Slot, true);
	if ( pEntry == NULL ) {
		return false;
	}
	if ( pMap->Count == 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}

	pRemoved = pEntry->Value;
	pEntry->Value = NULL;
	/* 无符号代际耗尽后变为零，该槽永久退出空闲链。 */
	pEntry->Generation++;
	if ( pEntry->Generation == 0 ) {
		pEntry->NextFree = XRT_SLOT_INDEX_INVALID;
	} else {
		pEntry->NextFree = pMap->FreeSlot;
		pMap->FreeSlot = (uint32)Slot - 1u;
	}
	pMap->Count--;
	__xrtSlotMapVersion(pMap);
	if ( pValue != NULL ) {
		*pValue = pRemoved;
	}
	return true;
}



/* 启动按槽索引递增的外置迭代器。 */
XRT_API bool xrtSlotMapIterBegin(const xslotmap* pMap, xslotmapiter* pIterator)
{
	if ( !__xrtSlotMapOutputValid(pMap, NULL, pIterator, sizeof(*pIterator)) ) {
		return false;
	}
	memset(pIterator, 0, sizeof(*pIterator));
	if ( !__xrtSlotMapValid(pMap) ) {
		return false;
	}

	pIterator->Map = pMap;
	pIterator->Version = pMap->Version;
	return true;
}



/* 返回下一个活动指针和与其匹配的稳定句柄。 */
XRT_API ptr xrtSlotMapIterNext(xslotmapiter* pIterator, xslot* pSlot)
{
	const xslotmap* pMap = pIterator != NULL ? pIterator->Map : NULL;

	if ( pSlot != NULL &&
		!__xrtSlotMapOutputValid(pMap, pIterator, pSlot, sizeof(*pSlot)) ) {
		return NULL;
	}
	if ( pIterator == NULL ) {
		__xrtErrorSetInvalidArgument();
	} else if ( pMap != NULL ) {
		if ( pIterator->Version != pMap->Version ) {
			__xrtErrorSetInvalidState();
		} else if ( __xrtSlotMapValid(pMap) && pMap->Count != 0 ) {
			const xslotentry* pEntries = (const xslotentry*)pMap->Storage.Data;
			size_t i = pIterator->Next;

			/* 只在命中活动槽后写回游标。 */
			while ( i < pMap->Storage.Count && !pEntries[i].Value ) i++;
			if ( i < pMap->Storage.Count ) {
				pIterator->Next = i + 1u;
				if ( pSlot != NULL ) {
					*pSlot = __xrtSlotPack((uint32)i, pEntries[i].Generation);
				}
				return pEntries[i].Value;
			}
		}
		pIterator->Map = NULL;
		pIterator->Next = 0;
	}
	if ( pSlot != NULL ) *pSlot = XRT_SLOT_INVALID;
	return NULL;
}



/* 提前结束迭代并清除借用状态。 */
XRT_API void xrtSlotMapIterEnd(xslotmapiter* pIterator)
{
	if ( pIterator == NULL ) {
		return;
	}

	memset(pIterator, 0, sizeof(xslotmapiter));
}

#endif
