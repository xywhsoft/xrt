#include "../internal/xrt_internal.h"
#include "../internal/xrt_map.h"



#if defined(XRT_FEATURE_MAP)

#define XRT_MAP_FLAG_READY    0x0001u
#define XRT_MAP_FLAG_BUSY     0x0002u
#define XRT_MAP_FLAG_VISITING 0x0004u
#define XRT_MAP_FLAG_DROP_REVERSE 0x0008u
#define XRT_MAP_BOUNDS_FLAGS  (XRT_BUCKET_BOUNDS_FLAG | XRT_BUCKET_CACHE_FLAG)
#define XRT_MAP_FLAGS         (0x000Fu | XRT_MAP_BOUNDS_FLAGS)



/* 条目把桶链、插入顺序、值和键保存在同一次分配中。 */
struct xmapentry {
	struct xmapentry* BucketNext;
	struct xmapentry* OrderPrev;
	struct xmapentry* OrderNext;
	ptr Allocation;
	uint64 Hash;
	size_t KeySize;
};



/* 默认键策略使用跨架构一致的 64 位哈希。 */
static uint64 __xrtMapDefaultHash(xbytesview Key, ptr pUserData)
{
	(void)pUserData;
	return xrtHash64(Key.Data, Key.Size);
}



/* 默认键策略按完整二进制内容判断相等。 */
static bool __xrtMapDefaultEqual(xbytesview Left, xbytesview Right, ptr pUserData)
{
	(void)pUserData;
	return (Left.Size == Right.Size) &&
		((Left.Size == 0) || (memcmp(Left.Data, Right.Data, Left.Size) == 0));
}



/* 返回桶数对应的 75% 键容量。 */
static size_t __xrtMapThreshold(size_t iBucketCount)
{
	return iBucketCount - (iBucketCount / 4u);
}



/* 指针宽度的值即使缺键也可能写出，首组桶就维护条目范围。 */
static uint32 __xrtMapBoundsFlag(const xmap* pMap, size_t iBucketCount)
{
	if ( iBucketCount && pMap->ValueSize == sizeof(ptr) ) return XRT_BUCKET_CACHE_FLAG;
	return iBucketCount >= XRT_BUCKET_BOUNDS_MIN ? XRT_BUCKET_BOUNDS_FLAG : 0;
}



/* 分配桶和排除桶别名必须使用相同的尾部长度。 */
static size_t __xrtMapTailSize(uint32 iFlags)
{
	if ( iFlags & XRT_BUCKET_CACHE_FLAG ) return sizeof(xrtallocationbounds) + sizeof(uintptr_t);
	return (iFlags & XRT_BUCKET_BOUNDS_FLAG) ? sizeof(xrtallocationbounds) : 0;
}



/* 检查映射布局、桶数组和回调合同是否一致。 */
bool __xrtMapValid(const xmap* pMap)
{
	if ( pMap == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if (
		((pMap->Flags & XRT_MAP_FLAG_READY) == 0) ||
		((pMap->Flags & ~XRT_MAP_FLAGS) != 0) ||
		((pMap->Flags & XRT_MAP_BOUNDS_FLAGS) != __xrtMapBoundsFlag(pMap, pMap->BucketCount)) ||
		(pMap->ValueSize == 0) ||
		(pMap->ValueOffset < sizeof(xmapentry)) ||
		(pMap->Alignment == 0) ||
		((pMap->Alignment & (pMap->Alignment - 1u)) != 0) ||
		((pMap->ValueOffset & (pMap->Alignment - 1u)) != 0) ||
		(pMap->ValueSize > (SIZE_MAX - pMap->ValueOffset)) ||
		(pMap->KeyOffset != (pMap->ValueOffset + pMap->ValueSize)) ||
		(pMap->Hash == NULL) ||
		(pMap->Equal == NULL) ||
		(pMap->Version == 0)
	) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if ( pMap->BucketCount == 0 ) {
		if (
			(pMap->Buckets != NULL) ||
			(pMap->Threshold != 0) ||
			(pMap->Count != 0)
		) {
			__xrtErrorSetInvalidState();
			return false;
		}
	} else if (
		(pMap->Buckets == NULL) ||
		(pMap->BucketCount < XRT_MAP_BUCKETS_MIN) ||
		((pMap->BucketCount & (pMap->BucketCount - 1u)) != 0) ||
		(pMap->Threshold != __xrtMapThreshold(pMap->BucketCount)) ||
		(pMap->Count > pMap->Threshold)
	) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if (
		((pMap->Count == 0) && ((pMap->First != NULL) || (pMap->Last != NULL))) ||
		((pMap->Count != 0) && ((pMap->First == NULL) || (pMap->Last == NULL)))
	) {
		__xrtErrorSetInvalidState();
		return false;
	}

	return true;
}



/* 只读查询不能写共享映射。回调栈跟随协程或任务，未绑定时归当前线程。 */
typedef struct xrt_map_key_scope {
	const xmap* Map;
	const struct xrt_map_key_scope* Previous;
} xrt_map_key_scope;



static const xrt_map_key_scope** __xrtMapKeyStack(xrt_error_context* pLocal)
{
	xrt_error_context* pContext = __xrtErrorContextCurrent();

	if ( pContext != NULL ) return &pContext->MapKeys;
#if defined(XRT_THREAD_LOCAL)
	static XRT_THREAD_LOCAL const xrt_map_key_scope* pTop;

	(void)pLocal;
	return &pTop;
#else
	/* TinyCC 没有编译器 TLS，仅在最外层回调期间临时借用现有绑定槽。 */
	if ( pLocal == NULL ) return NULL;
	memset(pLocal, 0, sizeof(*pLocal));
	(void)__xrtErrorContextSwap(pLocal);
	return __xrtErrorContextCurrent() == pLocal ? &pLocal->MapKeys : NULL;
#endif
}



static bool __xrtMapCustomKeys(const xmap* pMap)
{
	return pMap->Hash != __xrtMapDefaultHash || pMap->Equal != __xrtMapDefaultEqual;
}



/* 检查映射是否允许查询或推进外置迭代器。 */
bool __xrtMapCanRead(const xmap* pMap)
{
	if ( !__xrtMapValid(pMap) ) {
		return false;
	}
	if ( (pMap->Flags & XRT_MAP_FLAG_BUSY) != 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if ( __xrtMapCustomKeys(pMap) ) {
		const xrt_map_key_scope** ppTop = __xrtMapKeyStack(NULL);
		const xrt_map_key_scope* pScope = ppTop != NULL ? *ppTop : NULL;

		for ( ; pScope != NULL; pScope = pScope->Previous ) {
			if ( pScope->Map == pMap ) {
				__xrtErrorSetInvalidState();
				return false;
			}
		}
	}

	return true;
}



/* 检查映射是否允许改变值、键集合、容量或生命周期。 */
bool __xrtMapCanMutate(xmap* pMap)
{
	if ( !__xrtMapCanRead(pMap) ) {
		return false;
	}
	if ( (pMap->Flags & XRT_MAP_FLAG_VISITING) != 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}

	return true;
}



/* 配置值释放器的调用顺序，公开键顺序和桶结构不受影响。 */
bool __xrtMapSetDropReverse(xmap* pMap, bool bReverse)
{
	if ( !__xrtMapCanMutate(pMap) ) {
		return false;
	}
	if ( bReverse ) {
		pMap->Flags |= XRT_MAP_FLAG_DROP_REVERSE;
	} else {
		pMap->Flags &= ~XRT_MAP_FLAG_DROP_REVERSE;
	}
	return true;
}



/* 查询拥有型封装已经固定的释放顺序。 */
bool __xrtMapDropsReverse(const xmap* pMap)
{
	return __xrtMapValid(pMap) &&
		((pMap->Flags & XRT_MAP_FLAG_DROP_REVERSE) != 0);
}



/* 检查借用键视图是否可以安全读取。 */
static bool __xrtMapKeyValid(xbytesview Key)
{
	if ( (Key.Data == NULL) && (Key.Size != 0) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}

	return true;
}



/* 检查结构、桶数组及可选的地址范围记录。 */
static bool __xrtMapOwnsCoreRange(
	const xmap* pMap,
	const void* pMemory,
	size_t iSize
)
{
	size_t iBucketBytes;

	if ( !__xrtRangeValid(pMemory, iSize) ||
		 __xrtRangesOverlap(pMemory, iSize, pMap, sizeof(xmap)) ) {
		return true;
	}
	iBucketBytes = pMap->BucketCount * sizeof(xmapentry*) + __xrtMapTailSize(pMap->Flags);
	if (
		(pMap->Buckets != NULL) &&
		__xrtRangesOverlap(
			pMemory,
			iSize,
			pMap->Buckets,
			iBucketBytes
		)
	) {
		return true;
	}

	return false;
}



/* 已提交条目的原始分配大小，包含手动对齐使用的全部余量。 */
static size_t __xrtMapEntrySize(const xmap* pMap, const xmapentry* pEntry)
{
	size_t iExtra = pMap->Alignment > XRT_MAP_ALIGNMENT_DEFAULT ?
		pMap->Alignment - 1u : 0;

	return pMap->KeyOffset + pEntry->KeySize + 1u + iExtra;
}



/* 只有已提交的写入路径维护范围。全量检查仍按原始分配逐个排除别名。 */
static bool __xrtMapEntryOwnsRange(
	const xmap* pMap,
	const xmapentry* pEntry,
	const void* pMemory,
	size_t iSize
)
{
	size_t iExtra = pMap->Alignment > XRT_MAP_ALIGNMENT_DEFAULT ?
		pMap->Alignment - 1u : 0;

	if (
		(pEntry->Allocation == NULL) ||
		(pEntry->KeySize > (SIZE_MAX - pMap->KeyOffset - 1u)) ||
		((pMap->KeyOffset + pEntry->KeySize + 1u) > (SIZE_MAX - iExtra))
	) {
		__xrtErrorSetInvalidState();
		return true;
	}
	return __xrtRangesOverlap(
		pMemory,
		iSize,
		pEntry->Allocation,
		__xrtMapEntrySize(pMap, pEntry)
	);
}



/* 判断一个完整区间是否触及映射拥有的任意内存。 */
static bool __xrtMapCheckRange(
	const xmap* pMap,
	const void* pMemory,
	size_t iSize,
	bool bTake
)
{
	xmapentry* pEntry;
	ptr pTail = NULL;

	if ( __xrtMapOwnsCoreRange(pMap, pMemory, iSize) ) {
		return true;
	}
	if ( pMap->Flags & XRT_MAP_BOUNDS_FLAGS ) {
		ptr pBounds = pMap->Buckets + pMap->BucketCount;

		if ( __xrtBoundsOutside(pBounds, pMemory, iSize) ) return false;
		if ( bTake && (pMap->Flags & XRT_BUCKET_CACHE_FLAG) ) {
			if ( __xrtBucketTakeHit(pBounds, pMemory) ) return false;
			pTail = pBounds;
		}
	}
	for ( pEntry = pMap->First; pEntry != NULL; pEntry = pEntry->OrderNext ) {
		if ( __xrtMapEntryOwnsRange(pMap, pEntry, pMemory, iSize) ) {
			return true;
		}
	}
	if ( pTail ) __xrtBucketRememberTake(pTail, pMemory);
	return false;
}



/* 通用区间查询不读写固定长度接收地址。 */
bool __xrtMapOwnsRange(
	const xmap* pMap,
	const void* pMemory,
	size_t iSize
)
{
	return __xrtMapCheckRange(pMap, pMemory, iSize, false);
}



/* 判断映射是否仍使用精确二进制默认键策略。 */
bool __xrtMapUsesDefaultKeyPolicy(const xmap* pMap)
{
	return __xrtMapValid(pMap) &&
		(pMap->Hash == __xrtMapDefaultHash) &&
		(pMap->Equal == __xrtMapDefaultEqual) &&
		(pMap->KeyUserData == NULL);
}



/* 把条目转换为内联值槽。 */
static ptr __xrtMapValue(const xmap* pMap, const xmapentry* pEntry)
{
	return pEntry != NULL ? (ptr)((bytes)pEntry + pMap->ValueOffset) : NULL;
}



/* 把条目转换为由映射拥有的键视图。 */
static xbytesview __xrtMapKey(const xmap* pMap, const xmapentry* pEntry)
{
	xbytesview Key = { NULL, 0 };

	if ( pEntry != NULL ) {
		Key.Data = (cbytes)pEntry + pMap->KeyOffset;
		Key.Size = pEntry->KeySize;
	}
	return Key;
}



/* 调用值释放器期间拒绝同一映射的全部 API 重入。 */
static void __xrtMapDropValue(xmap* pMap, xmapentry* pEntry)
{
	if ( pMap->Drop == NULL ) {
		return;
	}

	pMap->Flags |= XRT_MAP_FLAG_BUSY;
	pMap->Drop(
		__xrtMapKey(pMap, pEntry),
		__xrtMapValue(pMap, pEntry),
		pMap->DropUserData
	);
	pMap->Flags &= ~XRT_MAP_FLAG_BUSY;
}



/* 在指定桶数下重新建立桶链，不移动任何条目。 */
static void __xrtMapRehash(
	xmap* pMap,
	xmapentry** pBuckets,
	size_t iBucketCount
)
{
	xmapentry* pEntry = pMap->First;
	size_t iMask = iBucketCount - 1u;

	xrtallocationbounds Bounds = { UINTPTR_MAX, 0 };
	uint32 iFlag = __xrtMapBoundsFlag(pMap, iBucketCount);

	while ( pEntry != NULL ) {
		size_t iBucket = (size_t)pEntry->Hash & iMask;

		pEntry->BucketNext = pBuckets[iBucket];
		pBuckets[iBucket] = pEntry;
		if ( iFlag ) __xrtBoundsInclude(&Bounds, pEntry->Allocation, __xrtMapEntrySize(pMap, pEntry));
		pEntry = pEntry->OrderNext;
	}
	pMap->Flags &= ~XRT_MAP_BOUNDS_FLAGS;
	if ( iFlag ) {
		memcpy(pBuckets + iBucketCount, &Bounds, sizeof(Bounds));
		pMap->Flags |= iFlag;
	}
}



/* 计算容纳指定键数所需的最小二次幂桶数。 */
static bool __xrtMapBucketCount(size_t iCapacity, size_t* pBucketCount)
{
	size_t iMaxBuckets = SIZE_MAX / sizeof(xmapentry*);
	size_t iBuckets = XRT_MAP_BUCKETS_MIN;

	*pBucketCount = 0;
	if ( iCapacity == 0 ) {
		return true;
	}
	while ( __xrtMapThreshold(iBuckets) < iCapacity ) {
		if ( iBuckets > (iMaxBuckets / 2u) ) {
			__xrtErrorSetSizeOverflow();
			return false;
		}
		iBuckets *= 2u;
	}
	*pBucketCount = iBuckets;
	return true;
}



/* 分配并清零一个桶数组。 */
static xmapentry** __xrtMapAllocBuckets(const xmap* pMap, size_t iBucketCount)
{
	size_t iExtra = __xrtMapTailSize(__xrtMapBoundsFlag(pMap, iBucketCount));

	if ( iBucketCount == 0 ) return NULL;
	if ( iBucketCount > (SIZE_MAX - iExtra) / sizeof(xmapentry*) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	return (xmapentry**)xrtCalloc(1, iBucketCount * sizeof(xmapentry*) + iExtra);
}



/* 为一次新键插入预备扩容桶，失败时不改变映射。 */
static bool __xrtMapPrepareInsert(
	const xmap* pMap,
	xmapentry*** ppBuckets,
	size_t* pBucketCount
)
{
	size_t iNeeded;
	size_t iBuckets;

	*ppBuckets = NULL;
	*pBucketCount = 0;
	if ( pMap->Count == SIZE_MAX ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}
	iNeeded = pMap->Count + 1u;
	if ( iNeeded <= pMap->Threshold ) {
		return true;
	}
	if ( !__xrtMapBucketCount(iNeeded, &iBuckets) ) {
		return false;
	}
	*ppBuckets = __xrtMapAllocBuckets(pMap, iBuckets);
	if ( *ppBuckets == NULL ) {
		return false;
	}
	*pBucketCount = iBuckets;
	return true;
}



/* 分配条目并复制键。复制设置直接填值，其余入口取得零值槽。 */
static xmapentry* __xrtMapAllocEntry(
	const xmap* pMap,
	xbytesview Key,
	uint64 iHash,
	const void* pInitial
)
{
	size_t iBytes;
	size_t iExtra = pMap->Alignment > XRT_MAP_ALIGNMENT_DEFAULT ?
		pMap->Alignment - 1u : 0;
	ptr pAllocation;
	uintptr_t iAddress;
	xmapentry* pEntry;
	bytes pKey;

	if ( Key.Size > (SIZE_MAX - pMap->KeyOffset - 1u) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	iBytes = pMap->KeyOffset + Key.Size + 1u;
	if ( iBytes > (SIZE_MAX - iExtra) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	pAllocation = xrtMalloc(iBytes + iExtra);
	if ( pAllocation == NULL ) {
		return NULL;
	}
	if ( (uintptr_t)pAllocation > (UINTPTR_MAX - iExtra) ) {
		xrtFree(pAllocation);
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	iAddress = ((uintptr_t)pAllocation + iExtra) & ~((uintptr_t)pMap->Alignment - 1u);
	pEntry = (xmapentry*)iAddress;
	pEntry->Allocation = pAllocation;
	pEntry->Hash = iHash;
	pEntry->KeySize = Key.Size;
	if ( pInitial != NULL ) {
		memcpy(__xrtMapValue(pMap, pEntry), pInitial, pMap->ValueSize);
	} else {
		memset(__xrtMapValue(pMap, pEntry), 0, pMap->ValueSize);
	}
	pKey = (bytes)pEntry + pMap->KeyOffset;
	if ( Key.Size != 0 ) {
		memcpy(pKey, Key.Data, Key.Size);
	}
	pKey[Key.Size] = 0;
	return pEntry;
}



/* 释放一条目的原始分配。 */
static void __xrtMapFreeEntry(xmapentry* pEntry)
{
	xrtFree(pEntry->Allocation);
}



/* 只有正常未命中才允许插入。键回调失败时丢弃其返回值。 */
static inline bool __xrtMapProbe(
	const xmap* pMap,
	xbytesview Key,
	xmapentry** ppEntry,
	uint64* pHash,
	xmapentry*** ppLink,
	bool bCustom
)
{
	uint64 iHash;

	if ( bCustom ) {
		iHash = pMap->Hash(Key, pMap->KeyUserData);
		if ( xrtGetError() != NULL ) return false;
	} else {
		iHash = __xrtMapDefaultHash(Key, NULL);
	}
	if ( pHash != NULL ) *pHash = iHash;
	if ( pMap->BucketCount != 0 ) {
		xmapentry** pLink = &pMap->Buckets[(size_t)iHash & (pMap->BucketCount - 1u)];

		for ( ; *pLink != NULL; pLink = &(*pLink)->BucketNext ) {
			xbytesview Stored;
			bool bEqual;

			if ( (*pLink)->Hash != iHash ) continue;
			Stored = __xrtMapKey(pMap, *pLink);
			if ( bCustom ) {
				bEqual = pMap->Equal(Key, Stored, pMap->KeyUserData);
				if ( xrtGetError() != NULL ) return false;
			} else {
				bEqual = __xrtMapDefaultEqual(Key, Stored, NULL);
			}
			if ( bEqual ) {
				if ( ppLink != NULL ) *ppLink = pLink;
				*ppEntry = *pLink;
				break;
			}
		}
	}
	return true;
}



/* 默认策略跳过错误隔离和回调栈。自定义策略的整个桶链查找共用一个栈帧。 */
static inline bool __xrtMapLookup(
	const xmap* pMap,
	xbytesview Key,
	xmapentry** ppEntry,
	uint64* pHash,
	xmapentry*** ppLink
)
{
	xrt_error_context Local;
	xrt_map_key_scope Scope;
	const xrt_map_key_scope** ppTop;
	xerror* pPrior;
	bool bOk;

	*ppEntry = NULL;
	if ( (pMap->BucketCount == 0) && (pHash == NULL) ) return true;
	if ( !__xrtMapCustomKeys(pMap) ) {
		return __xrtMapProbe(pMap, Key, ppEntry, pHash, ppLink, false);
	}
	ppTop = __xrtMapKeyStack(&Local);
	if ( ppTop == NULL ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	Scope.Map = pMap;
	Scope.Previous = *ppTop;
	*ppTop = &Scope;
	pPrior = __xrtErrorCallbackBegin();
	bOk = __xrtMapProbe(pMap, Key, ppEntry, pHash, ppLink, true);
	*ppTop = Scope.Previous;
#if !defined(XRT_THREAD_LOCAL)
	if ( ppTop == &Local.MapKeys ) {
		(void)__xrtErrorContextSwap(NULL);
		if ( Local.Error != NULL ) __xrtErrorRestoreOwned(Local.Error);
	}
#endif
	if ( !bOk ) xrtErrorFree(pPrior);
	else if ( pPrior != NULL ) __xrtErrorRestoreOwned(pPrior);
	return bOk;
}



/* 查询和删除在未命中或失败时都停止，只有失败会留下新错误。 */
static inline xmapentry* __xrtMapFind(const xmap* pMap, xbytesview Key, xmapentry*** ppLink)
{
	xmapentry* pEntry;

	(void)__xrtMapLookup(pMap, Key, &pEntry, NULL, ppLink);
	return pEntry;
}



/* 递增结构版本，并跳过保留的零值。 */
static void __xrtMapChange(xmap* pMap)
{
	pMap->Version++;
	if ( pMap->Version == 0 ) {
		pMap->Version = 1;
	}
}



/* 在多步只读操作期间阻止回调修改映射结构。 */
bool __xrtMapProtectRead(const xmap* pMap, bool* pAcquired)
{
	xmap* pMutable = (xmap*)pMap;

	if ( pAcquired == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	*pAcquired = false;
	if ( !__xrtMapCanRead(pMap) ) {
		return false;
	}
	if ( (pMap->Flags & XRT_MAP_FLAG_VISITING) == 0u ) {
		pMutable->Flags |= XRT_MAP_FLAG_VISITING;
		*pAcquired = true;
	}
	return true;
}



/* 结束由当前多步只读操作取得的结构保护。 */
void __xrtMapUnprotectRead(const xmap* pMap, bool bAcquired)
{
	if ( bAcquired && (pMap != NULL) ) {
		((xmap*)pMap)->Flags &= ~XRT_MAP_FLAG_VISITING;
	}
}



/* 在用户回调期间拒绝当前映射的全部 API 重入。 */
bool __xrtMapCallbackBegin(const xmap* pMap)
{
	if ( !__xrtMapCanRead(pMap) ) {
		return false;
	}
	((xmap*)pMap)->Flags |= XRT_MAP_FLAG_BUSY;
	return true;
}



/* 结束当前映射的用户回调门禁。 */
void __xrtMapCallbackEnd(const xmap* pMap)
{
	if ( pMap != NULL ) {
		((xmap*)pMap)->Flags &= ~XRT_MAP_FLAG_BUSY;
	}
}



/* 新条目实现位于组合设置函数之后，先声明以保持相关操作相邻。 */
static xmapentry* __xrtMapInsertEntry(
	xmap* pMap,
	xbytesview Key,
	uint64 iHash,
	const void* pInitial,
	xmapinit pInit,
	ptr pUserData
);



/* 一次哈希查询完成失败原子的替换或初始化。 */
ptr __xrtMapSetOrInit(
	xmap* pMap,
	xbytesview Key,
	const void* pValue,
	xrtmapreplaceproc pReplace,
	ptr pReplaceData,
	xmapinit pInit,
	ptr pInitData,
	bool* pNew
)
{
	xmapentry* pEntry;
	ptr pStored;
	uint64 iHash;
	bool bReplaced;

	if ( pNew != NULL ) {
		*pNew = false;
	}
	if (
		!__xrtMapCanMutate(pMap) ||
		!__xrtMapKeyValid(Key) ||
		(pValue == NULL) ||
		(pReplace == NULL) ||
		(pInit == NULL) ||
		(pNew == NULL)
	) {
		if (
			(pValue == NULL) ||
			(pReplace == NULL) ||
			(pInit == NULL) ||
			(pNew == NULL)
		) {
			__xrtErrorSetInvalidArgument();
		}
		return NULL;
	}
	if ( !__xrtMapLookup(pMap, Key, &pEntry, &iHash, NULL) ) return NULL;
	if ( pEntry == NULL ) {
		if ( __xrtMapOwnsCoreRange(pMap, pValue, pMap->ValueSize) ) {
			__xrtErrorSetInvalidArgument();
			return NULL;
		}
		pEntry = __xrtMapInsertEntry(
			pMap,
			Key,
			iHash,
			NULL,
			pInit,
			pInitData
		);
		if ( pEntry == NULL ) {
			return NULL;
		}
		*pNew = true;
		return __xrtMapValue(pMap, pEntry);
	}
	pStored = __xrtMapValue(pMap, pEntry);
	if ( pStored == pValue ) {
		return pStored;
	}
	if (
		__xrtMapOwnsCoreRange(pMap, pValue, pMap->ValueSize) ||
		__xrtMapEntryOwnsRange(
			pMap, pEntry, pValue, pMap->ValueSize
		)
	) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}

	pMap->Flags |= XRT_MAP_FLAG_BUSY;
	bReplaced = pReplace(pStored, pValue, pReplaceData);
	pMap->Flags &= ~XRT_MAP_FLAG_BUSY;
	return bReplaced ? pStored : NULL;
}



/* 把新条目接入桶链和插入顺序尾部。 */
static void __xrtMapLink(xmap* pMap, xmapentry* pEntry)
{
	size_t iBucket = (size_t)pEntry->Hash & (pMap->BucketCount - 1u);

	pEntry->BucketNext = pMap->Buckets[iBucket];
	pMap->Buckets[iBucket] = pEntry;
	pEntry->OrderPrev = pMap->Last;
	pEntry->OrderNext = NULL;
	if ( pMap->Last != NULL ) {
		pMap->Last->OrderNext = pEntry;
	} else {
		pMap->First = pEntry;
	}
	pMap->Last = pEntry;
	if ( pMap->Flags & XRT_MAP_BOUNDS_FLAGS ) {
		xrtallocationbounds Bounds = { UINTPTR_MAX, 0 };
		ptr pTail = pMap->Buckets + pMap->BucketCount;
		size_t iSize = __xrtMapEntrySize(pMap, pEntry);

		if ( pMap->Count ) memcpy(&Bounds, pTail, sizeof(Bounds));
		__xrtBoundsInclude(&Bounds, pEntry->Allocation, iSize);
		memcpy(pTail, &Bounds, sizeof(Bounds));
		/* 只有新分配可能占用已验证的接收区，删除和原位替换不会引入重叠。 */
		if ( pMap->Flags & XRT_BUCKET_CACHE_FLAG ) {
			uintptr_t iLast = __xrtBucketLastTake(pTail);

			if ( iLast && __xrtRangesOverlap((const void*)iLast, pMap->ValueSize, pEntry->Allocation, iSize) ) {
				__xrtBucketRememberTake(pTail, NULL);
			}
		}
	}
	pMap->Count++;
	__xrtMapChange(pMap);
}



/* 使用已计算哈希失败原子地创建一条新条目。 */
static xmapentry* __xrtMapInsertEntry(
	xmap* pMap,
	xbytesview Key,
	uint64 iHash,
	const void* pInitial,
	xmapinit pInit,
	ptr pUserData
)
{
	xmapentry** pNewBuckets;
	xmapentry* pEntry;
	size_t iNewBucketCount;
	bool bInitialized;

	if ( !__xrtMapPrepareInsert(pMap, &pNewBuckets, &iNewBucketCount) ) {
		return NULL;
	}
	pEntry = __xrtMapAllocEntry(pMap, Key, iHash, pInitial);
	if ( pEntry == NULL ) {
		xrtFree(pNewBuckets);
		return NULL;
	}
	if ( pInit != NULL ) {
		pMap->Flags |= XRT_MAP_FLAG_BUSY;
		bInitialized = pInit(
			__xrtMapKey(pMap, pEntry),
			__xrtMapValue(pMap, pEntry),
			pUserData
		);
		pMap->Flags &= ~XRT_MAP_FLAG_BUSY;
		if ( !bInitialized ) {
			__xrtMapFreeEntry(pEntry);
			xrtFree(pNewBuckets);
			return NULL;
		}
	}
	if ( pNewBuckets != NULL ) {
		__xrtMapRehash(pMap, pNewBuckets, iNewBucketCount);
		xrtFree(pMap->Buckets);
		pMap->Buckets = pNewBuckets;
		pMap->BucketCount = iNewBucketCount;
		pMap->Threshold = __xrtMapThreshold(iNewBucketCount);
	}
	__xrtMapLink(pMap, pEntry);
	return pEntry;
}



/* 调用方已校验输入并清除新增标记，只有缺失键才需要创建和初始化。 */
static inline ptr __xrtMapGetOrCreate(
	xmap* pMap,
	xbytesview Key,
	xmapinit pInit,
	ptr pUserData,
	bool* pNew
)
{
	xmapentry* pEntry;
	uint64 iHash;

	if ( !__xrtMapLookup(pMap, Key, &pEntry, &iHash, NULL) ) return NULL;
	if ( pEntry == NULL ) {
		pEntry = __xrtMapInsertEntry(pMap, Key, iHash, NULL, pInit, pUserData);
		if ( pEntry != NULL && pNew != NULL ) *pNew = true;
	}
	return __xrtMapValue(pMap, pEntry);
}



/* 以一次哈希查询完成普通值或指针值的复制设置。 */
static bool __xrtMapSetValue(
	xmap* pMap,
	xbytesview Key,
	const void* pValue,
	bool bPointerValue
)
{
	xmapentry* pEntry;
	ptr pStored;
	uint64 iHash;

	if ( !__xrtMapLookup(pMap, Key, &pEntry, &iHash, NULL) ) return false;
	if ( pEntry != NULL ) {
		pStored = __xrtMapValue(pMap, pEntry);
		if ( pValue == pStored ) {
			return true;
		}
		if ( bPointerValue && (*(ptr*)pStored == *(ptr const*)pValue) ) {
			return true;
		}
		if (
			__xrtMapOwnsCoreRange(pMap, pValue, pMap->ValueSize) ||
			__xrtMapEntryOwnsRange(
				pMap,
				pEntry,
				pValue,
				pMap->ValueSize
			)
		) {
			__xrtErrorSetInvalidArgument();
			return false;
		}
		__xrtMapDropValue(pMap, pEntry);
		memcpy(pStored, pValue, pMap->ValueSize);
		return true;
	}
	if ( __xrtMapOwnsCoreRange(pMap, pValue, pMap->ValueSize) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	return __xrtMapInsertEntry(pMap, Key, iHash, pValue, NULL, NULL) != NULL;
}



/* 从桶链和插入顺序中摘除条目。 */
static void __xrtMapUnlink(
	xmap* pMap,
	xmapentry* pEntry,
	xmapentry** pLink
)
{
	*pLink = pEntry->BucketNext;
	if ( pEntry->OrderPrev != NULL ) {
		pEntry->OrderPrev->OrderNext = pEntry->OrderNext;
	} else {
		pMap->First = pEntry->OrderNext;
	}
	if ( pEntry->OrderNext != NULL ) {
		pEntry->OrderNext->OrderPrev = pEntry->OrderPrev;
	} else {
		pMap->Last = pEntry->OrderPrev;
	}
	pMap->Count--;
	__xrtMapChange(pMap);
}



/* 释放全部条目并按需调用值释放器。 */
static void __xrtMapReleaseAll(xmap* pMap)
{
	bool bReverse = (pMap->Flags & XRT_MAP_FLAG_DROP_REVERSE) != 0;
	xmapentry* pEntry = bReverse ? pMap->Last : pMap->First;

	while ( pEntry != NULL ) {
		xmapentry* pNext = bReverse ? pEntry->OrderPrev : pEntry->OrderNext;

		__xrtMapDropValue(pMap, pEntry);
		__xrtMapFreeEntry(pEntry);
		pEntry = pNext;
	}
}



/* 按指定对齐建立固定值布局。 */
static bool __xrtMapInit(xmap* pMap, size_t iValueSize, size_t iAlignment)
{
	size_t iValueOffset;

	if (
		(pMap == NULL) ||
		(iValueSize == 0) ||
		(iAlignment == 0) ||
		((iAlignment & (iAlignment - 1u)) != 0)
	) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( sizeof(xmapentry) > (SIZE_MAX - (iAlignment - 1u)) ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}
	iValueOffset = (sizeof(xmapentry) + (iAlignment - 1u)) & ~(iAlignment - 1u);
	if ( iValueSize > (SIZE_MAX - iValueOffset) ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}

	memset(pMap, 0, sizeof(xmap));
	pMap->ValueSize = iValueSize;
	pMap->ValueOffset = iValueOffset;
	pMap->KeyOffset = iValueOffset + iValueSize;
	pMap->Alignment = iAlignment;
	pMap->Version = 1;
	pMap->Hash = __xrtMapDefaultHash;
	pMap->Equal = __xrtMapDefaultEqual;
	pMap->Flags = XRT_MAP_FLAG_READY;
	return true;
}



/* 检查映射是否使用指针大小值槽。 */
static bool __xrtMapPtrSizeValid(const xmap* pMap)
{
	if ( pMap->ValueSize != sizeof(ptr) ) {
		__xrtErrorSetInvalidState();
		return false;
	}

	return true;
}



/* 使用默认 16 字节值对齐初始化空字节键映射。 */
XRT_API bool xrtMapInit(xmap* pMap, size_t iValueSize)
{
	return __xrtMapInit(pMap, iValueSize, XRT_MAP_ALIGNMENT_DEFAULT);
}



/* 使用显式值对齐初始化空字节键映射。 */
XRT_API bool xrtMapInitAligned(
	xmap* pMap,
	size_t iValueSize,
	size_t iAlignment
)
{
	return __xrtMapInit(pMap, iValueSize, iAlignment);
}



/* 创建使用默认 16 字节值对齐的空字节键映射。 */
XRT_API xmap* xrtMapCreate(size_t iValueSize)
{
	return xrtMapCreateAligned(iValueSize, XRT_MAP_ALIGNMENT_DEFAULT);
}



/* 创建使用显式值对齐的空字节键映射。 */
XRT_API xmap* xrtMapCreateAligned(size_t iValueSize, size_t iAlignment)
{
	xmap* pMap = (xmap*)xrtMalloc(sizeof(xmap));

	if ( pMap == NULL ) {
		return NULL;
	}
	if ( !xrtMapInitAligned(pMap, iValueSize, iAlignment) ) {
		xrtFree(pMap);
		return NULL;
	}
	return pMap;
}



/* 为仍为空的映射设置自定义键策略，空回调对恢复默认策略。 */
XRT_API bool xrtMapSetKeyPolicy(
	xmap* pMap,
	xmaphash pHash,
	xmapequal pEqual,
	ptr pUserData
)
{
	if ( !__xrtMapCanMutate(pMap) ) {
		return false;
	}
	if ( pMap->Count != 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	if ( (pHash == NULL) != (pEqual == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}

	pMap->Hash = pHash != NULL ? pHash : __xrtMapDefaultHash;
	pMap->Equal = pEqual != NULL ? pEqual : __xrtMapDefaultEqual;
	pMap->KeyUserData = pHash != NULL ? pUserData : NULL;
	return true;
}



/* 为仍为空的映射设置值资源释放器。 */
XRT_API bool xrtMapSetDrop(xmap* pMap, xmapdrop pDrop, ptr pUserData)
{
	if ( !__xrtMapCanMutate(pMap) ) {
		return false;
	}
	if ( pMap->Count != 0 ) {
		__xrtErrorSetInvalidState();
		return false;
	}

	pMap->Drop = pDrop;
	pMap->DropUserData = pUserData;
	return true;
}



/* 释放全部键值和桶数组，但不释放映射结构。 */
XRT_API void xrtMapUnit(xmap* pMap)
{
	if ( pMap == NULL ) {
		return;
	}
	if ( !__xrtMapCanMutate(pMap) ) {
		return;
	}

	__xrtMapReleaseAll(pMap);
	xrtFree(pMap->Buckets);
	memset(pMap, 0, sizeof(xmap));
}



/* 释放全部键值、桶数组和映射结构。 */
XRT_API void xrtMapDestroy(xmap* pMap)
{
	if ( pMap == NULL ) {
		return;
	}
	if ( !__xrtMapCanMutate(pMap) ) {
		return;
	}

	__xrtMapReleaseAll(pMap);
	xrtFree(pMap->Buckets);
	memset(pMap, 0, sizeof(xmap));
	xrtFree(pMap);
}



/* 清空全部键值并保留桶数组供后续复用。 */
XRT_API void xrtMapClear(xmap* pMap)
{
	if ( !__xrtMapCanMutate(pMap) ) {
		return;
	}
	if ( pMap->Count == 0 ) {
		return;
	}

	__xrtMapReleaseAll(pMap);
	memset(pMap->Buckets, 0, pMap->BucketCount * sizeof(xmapentry*));
	pMap->First = NULL;
	pMap->Last = NULL;
	pMap->Count = 0;
	__xrtMapChange(pMap);
}



/* 确保映射无需扩容即可容纳指定数量的键。 */
XRT_API bool xrtMapReserve(xmap* pMap, size_t iCapacity)
{
	xmapentry** pBuckets;
	size_t iBucketCount;

	if ( !__xrtMapCanMutate(pMap) ) {
		return false;
	}
	if ( iCapacity <= pMap->Threshold ) {
		return true;
	}
	if ( !__xrtMapBucketCount(iCapacity, &iBucketCount) ) {
		return false;
	}
	pBuckets = __xrtMapAllocBuckets(pMap, iBucketCount);
	if ( pBuckets == NULL ) {
		return false;
	}
	__xrtMapRehash(pMap, pBuckets, iBucketCount);
	xrtFree(pMap->Buckets);
	pMap->Buckets = pBuckets;
	pMap->BucketCount = iBucketCount;
	pMap->Threshold = __xrtMapThreshold(iBucketCount);
	return true;
}



/* 把桶数组收缩到当前键数所需的最小容量。 */
XRT_API bool xrtMapTrim(xmap* pMap)
{
	xmapentry** pBuckets;
	size_t iBucketCount;

	if ( !__xrtMapCanMutate(pMap) ) {
		return false;
	}
	if ( !__xrtMapBucketCount(pMap->Count, &iBucketCount) ) {
		return false;
	}
	if ( iBucketCount == pMap->BucketCount ) {
		return true;
	}
	if ( iBucketCount == 0 ) {
		xrtFree(pMap->Buckets);
		pMap->Buckets = NULL;
		pMap->BucketCount = 0;
		pMap->Flags &= ~XRT_MAP_BOUNDS_FLAGS;
		pMap->Threshold = 0;
		return true;
	}
	pBuckets = __xrtMapAllocBuckets(pMap, iBucketCount);
	if ( pBuckets == NULL ) {
		return false;
	}
	__xrtMapRehash(pMap, pBuckets, iBucketCount);
	xrtFree(pMap->Buckets);
	pMap->Buckets = pBuckets;
	pMap->BucketCount = iBucketCount;
	pMap->Threshold = __xrtMapThreshold(iBucketCount);
	return true;
}



/* 返回当前键值数量，非法映射返回零。 */
XRT_API size_t xrtMapCount(const xmap* pMap)
{
	return __xrtMapCanRead(pMap) ? pMap->Count : 0;
}

#if defined(XRT_FEATURE_VALUE_CONTAINER)
/* 一次只读操作中没有回调，也不向外暴露游标。只在入口检查映射状态。 */
const void* __xrtMapOrderedAt(const xmap* pMap, size_t iIndex, xbytesview* pKey)
{
	const xmapentry* pEntry;

	if ( !__xrtMapCanRead(pMap) ) {
		return NULL;
	}
	if ( iIndex >= pMap->Count ) {
		__xrtErrorSetRange();
		return NULL;
	}
	if ( iIndex < pMap->Count / 2u ) {
		pEntry = pMap->First;
		for ( size_t i = 0; i < iIndex; ++i ) {
			pEntry = pEntry->OrderNext;
		}
	} else {
		pEntry = pMap->Last;
		for ( size_t i = pMap->Count - 1u; i > iIndex; --i ) {
			pEntry = pEntry->OrderPrev;
		}
	}
	if ( pKey != NULL ) {
		*pKey = __xrtMapKey(pMap, pEntry);
	}
	return __xrtMapValue(pMap, pEntry);
}
#endif



/* 返回再次扩容前可容纳的键数。 */
XRT_API size_t xrtMapCapacity(const xmap* pMap)
{
	return __xrtMapCanRead(pMap) ? pMap->Threshold : 0;
}



/* 返回已有值槽，或复制键并原地创建、清零一个新值槽。 */
XRT_API ptr xrtMapGetOrAdd(xmap* pMap, xbytesview Key, bool* pNew)
{
	if ( pNew != NULL ) {
		*pNew = false;
	}
	if ( !__xrtMapCanMutate(pMap) || !__xrtMapKeyValid(Key) ) {
		return NULL;
	}
	return __xrtMapGetOrCreate(pMap, Key, NULL, NULL, pNew);
}



/* 返回已有值槽，或失败原子地复制键并原位初始化新值。 */
XRT_API ptr xrtMapGetOrInit(
	xmap* pMap,
	xbytesview Key,
	xmapinit pInit,
	ptr pUserData,
	bool* pNew
)
{
	if ( pNew != NULL ) {
		*pNew = false;
	}
	if (
		!__xrtMapCanMutate(pMap) ||
		!__xrtMapKeyValid(Key) ||
		(pInit == NULL)
	) {
		if ( pInit == NULL ) {
			__xrtErrorSetInvalidArgument();
		}
		return NULL;
	}
	return __xrtMapGetOrCreate(pMap, Key, pInit, pUserData, pNew);
}



/* 复制插入或替换值，等价键保留原始键副本。 */
XRT_API bool xrtMapSet(xmap* pMap, xbytesview Key, const void* pValue)
{
	if (
		!__xrtMapCanMutate(pMap) ||
		!__xrtMapKeyValid(Key) ||
		(pValue == NULL)
	) {
		if ( pValue == NULL ) {
			__xrtErrorSetInvalidArgument();
		}
		return false;
	}
	return __xrtMapSetValue(pMap, Key, pValue, false);
}



/* 普通查询不需要插入哈希和删除位置。 */
static xmapentry* __xrtMapQuery(const xmap* pMap, xbytesview Key)
{
	if ( !__xrtMapCanRead(pMap) || !__xrtMapKeyValid(Key) ) return NULL;
	return __xrtMapFind(pMap, Key, NULL);
}



/* 返回指定键的可写值槽，未找到是正常结果。 */
XRT_API ptr xrtMapGet(xmap* pMap, xbytesview Key)
{
	return __xrtMapValue(pMap, __xrtMapQuery(pMap, Key));
}



/* 返回指定键的只读值槽，未找到是正常结果。 */
XRT_API const void* xrtMapConstGet(const xmap* pMap, xbytesview Key)
{
	return __xrtMapValue(pMap, __xrtMapQuery(pMap, Key));
}



/* 判断指定字节键是否存在。 */
XRT_API bool xrtMapHas(const xmap* pMap, xbytesview Key)
{
	return __xrtMapQuery(pMap, Key) != NULL;
}



/* 返回与查询键等价的内部键副本。 */
XRT_API bool xrtMapStoredKey(
	const xmap* pMap,
	xbytesview Key,
	xbytesview* pStoredKey
)
{
	xmapentry* pEntry;

	if ( pStoredKey == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	pStoredKey->Data = NULL;
	pStoredKey->Size = 0;
	pEntry = __xrtMapQuery(pMap, Key);
	if ( pEntry == NULL ) {
		return false;
	}
	*pStoredKey = __xrtMapKey(pMap, pEntry);
	return true;
}



/* 删除指定键并调用值释放器。 */
XRT_API bool xrtMapRemove(xmap* pMap, xbytesview Key)
{
	xmapentry** pLink;
	xmapentry* pEntry;

	if ( !__xrtMapCanMutate(pMap) || !__xrtMapKeyValid(Key) ) {
		return false;
	}
	pEntry = __xrtMapFind(pMap, Key, &pLink);
	if ( pEntry == NULL ) {
		return false;
	}
	__xrtMapUnlink(pMap, pEntry, pLink);
	__xrtMapDropValue(pMap, pEntry);
	__xrtMapFreeEntry(pEntry);
	return true;
}



/* 只有内部局部指针输出无需排除与映射存储重叠。 */
typedef enum xrt_map_take_kind {
	XRT_MAP_TAKE_VALUE,
	XRT_MAP_TAKE_PTR,
	XRT_MAP_TAKE_LOCAL_PTR
} xrt_map_take_kind;



/* 在同一入口校验映射、值大小和输出，成功移交后删除条目。 */
static bool __xrtMapTakeTo(xmap* pMap, xbytesview Key, ptr pValue, xrt_map_take_kind Kind)
{
	xmapentry** pLink;
	xmapentry* pEntry;

	if ( pValue == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( !__xrtMapCanMutate(pMap) ) {
		if ( !pMap && Kind == XRT_MAP_TAKE_PTR ) *(ptr*)pValue = NULL;
		return false;
	}
	/* 指针输出在缺键时也会写入。大小不匹配时不能复用固定长度的地址缓存。 */
	if ( Kind == XRT_MAP_TAKE_PTR &&
		__xrtMapCheckRange(pMap, pValue, sizeof(ptr), pMap->ValueSize == sizeof(ptr)) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( (Kind != XRT_MAP_TAKE_VALUE && !__xrtMapPtrSizeValid(pMap)) ||
		!__xrtMapKeyValid(Key) || (pEntry = __xrtMapFind(pMap, Key, &pLink)) == NULL ) {
		if ( Kind == XRT_MAP_TAKE_PTR ) *(ptr*)pValue = NULL;
		return false;
	}
	if ( Kind == XRT_MAP_TAKE_VALUE && __xrtMapCheckRange(pMap, pValue, pMap->ValueSize, true) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	memmove(pValue, __xrtMapValue(pMap, pEntry), pMap->ValueSize);
	__xrtMapUnlink(pMap, pEntry, pLink);
	__xrtMapFreeEntry(pEntry);
	return true;
}



XRT_API bool xrtMapTake(xmap* pMap, xbytesview Key, ptr pValue)
{
	return __xrtMapTakeTo(pMap, Key, pValue, XRT_MAP_TAKE_VALUE);
}



#if defined(XRT_FEATURE_VALUE_CONTAINER)
/* 来源键已经唯一且使用同一默认哈希。复制已预留的空表时直接复用键哈希和插入顺序。 */
bool __xrtMapCopyStoredPtrs(xmap* pTarget, const xmap* pSource, xrtmapreplaceproc pCopy)
{
	const xmapentry* pEntry;

	if ( !__xrtMapCanRead(pSource) || !__xrtMapCanMutate(pTarget) ) return false;
	if ( !__xrtMapUsesDefaultKeyPolicy(pSource) || !__xrtMapUsesDefaultKeyPolicy(pTarget) ||
		 pSource->ValueSize != sizeof(ptr) || pTarget->ValueSize != sizeof(ptr) ||
		 pTarget->Count || pTarget->Threshold < pSource->Count || !pCopy ) {
		__xrtErrorSetInvalidState();
		return false;
	}
	for ( pEntry = pSource->First; pEntry != NULL; pEntry = pEntry->OrderNext ) {
		xmapentry* pNew = __xrtMapAllocEntry(pTarget, __xrtMapKey(pSource, pEntry), pEntry->Hash, NULL);

		if ( !pNew ) return false;
		if ( !pCopy(__xrtMapValue(pTarget, pNew), __xrtMapValue(pSource, pEntry), NULL) ) {
			__xrtMapFreeEntry(pNew);
			return false;
		}
		__xrtMapLink(pTarget, pNew);
	}
	return true;
}



/* 仅写本函数的局部变量，无需遍历条目排除输出别名。 */
ptr __xrtMapTakeStoredPtr(xmap* pMap, xbytesview Key)
{
	ptr pStored = NULL;
	if ( !pMap || !__xrtMapTakeTo(pMap, Key, &pStored, XRT_MAP_TAKE_LOCAL_PTR) ) return NULL;
	return pStored;
}
#endif



/* 使用类型移动器移出指定键的值，成功后删除映射条目。 */
bool __xrtMapMoveOut(
	xmap* pMap,
	xbytesview Key,
	ptr pValue,
	xrtmapmoveproc pMove,
	ptr pUserData
)
{
	xmapentry** pLink;
	xmapentry* pEntry;
	ptr pStored;
	bool bMoved;

	if (
		(pValue == NULL) ||
		(pMove == NULL) ||
		!__xrtMapCanMutate(pMap) ||
		!__xrtMapKeyValid(Key)
	) {
		if ( (pValue == NULL) || (pMove == NULL) ) {
			__xrtErrorSetInvalidArgument();
		}
		return false;
	}
	pEntry = __xrtMapFind(pMap, Key, &pLink);
	if ( pEntry == NULL ) {
		return false;
	}
	if ( __xrtMapOwnsRange(pMap, pValue, pMap->ValueSize) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}

	pStored = __xrtMapValue(pMap, pEntry);
	pMap->Flags |= XRT_MAP_FLAG_BUSY;
	bMoved = pMove(pValue, pStored, pUserData);
	pMap->Flags &= ~XRT_MAP_FLAG_BUSY;
	if ( !bMoved ) {
		return false;
	}

	__xrtMapUnlink(pMap, pEntry, pLink);
	__xrtMapDropValue(pMap, pEntry);
	__xrtMapFreeEntry(pEntry);
	return true;
}



/* 对 sizeof(ptr) 值映射执行指针类型友好的插入或替换。 */
XRT_API bool xrtMapSetPtr(xmap* pMap, xbytesview Key, ptr pValue)
{
	if (
		!__xrtMapCanMutate(pMap) ||
		!__xrtMapPtrSizeValid(pMap) ||
		!__xrtMapKeyValid(Key)
	) {
		return false;
	}
	return __xrtMapSetValue(pMap, Key, &pValue, true);
}



/* 返回 sizeof(ptr) 值映射中保存的指针。 */
XRT_API ptr xrtMapGetPtr(xmap* pMap, xbytesview Key)
{
	ptr* pValue;

	if (
		!__xrtMapCanRead(pMap) ||
		!__xrtMapPtrSizeValid(pMap) ||
		!__xrtMapKeyValid(Key)
	) {
		return NULL;
	}
	pValue = (ptr*)__xrtMapValue(
		pMap,
		__xrtMapFind(pMap, Key, NULL)
	);
	return pValue != NULL ? *pValue : NULL;
}



/* 从 sizeof(ptr) 值映射中移交指针。 */
XRT_API bool xrtMapTakePtr(xmap* pMap, xbytesview Key, ptr* pValue)
{
	return __xrtMapTakeTo(pMap, Key, pValue, XRT_MAP_TAKE_PTR);
}



/* 按插入顺序访问键值，并返回实际访问数量。 */
XRT_API size_t xrtMapVisit(xmap* pMap, xmapvisitor pVisitor, ptr pUserData)
{
	xmapiter tIterator;
	xbytesview Key;
	ptr pValue;
	size_t iVisited = 0;

	if ( (pVisitor == NULL) || !__xrtMapCanRead(pMap) ) {
		if ( pVisitor == NULL ) {
			__xrtErrorSetInvalidArgument();
		}
		return 0;
	}
	if ( (pMap->Flags & XRT_MAP_FLAG_VISITING) != 0 ) {
		__xrtErrorSetInvalidState();
		return 0;
	}
	pMap->Flags |= XRT_MAP_FLAG_VISITING;
	if ( !xrtMapIterBegin(pMap, &tIterator) ) {
		pMap->Flags &= ~XRT_MAP_FLAG_VISITING;
		return 0;
	}
	while ( (pValue = xrtMapIterNext(&tIterator, &Key)) != NULL ) {
		iVisited++;
		if ( !pVisitor(Key, pValue, pUserData) ) {
			break;
		}
	}
	xrtMapIterEnd(&tIterator);
	pMap->Flags &= ~XRT_MAP_FLAG_VISITING;
	return iVisited;
}



/* 启动按插入顺序的外置迭代器。 */
XRT_API bool xrtMapIterBegin(xmap* pMap, xmapiter* pIterator)
{
	if ( pIterator != NULL ) {
		memset(pIterator, 0, sizeof(xmapiter));
	}
	if ( (pIterator == NULL) || !__xrtMapCanRead(pMap) ) {
		if ( pIterator == NULL ) {
			__xrtErrorSetInvalidArgument();
		}
		return false;
	}
	pIterator->Map = pMap;
	pIterator->Next = pMap->First;
	pIterator->Version = pMap->Version;
	pIterator->Direction = 1;
	return true;
}



/* 启动按插入顺序逆序遍历的外置迭代器。 */
XRT_API bool xrtMapIterRBegin(xmap* pMap, xmapiter* pIterator)
{
	if ( pIterator != NULL ) {
		memset(pIterator, 0, sizeof(xmapiter));
	}
	if ( (pIterator == NULL) || !__xrtMapCanRead(pMap) ) {
		if ( pIterator == NULL ) {
			__xrtErrorSetInvalidArgument();
		}
		return false;
	}
	pIterator->Map = pMap;
	pIterator->Next = pMap->Last;
	pIterator->Version = pMap->Version;
	pIterator->Direction = -1;
	return true;
}



/* 返回下一值槽和内部键视图，并检查结构版本。 */
XRT_API ptr xrtMapIterNext(xmapiter* pIterator, xbytesview* pKey)
{
	xmapentry* pEntry;

	if ( pKey != NULL ) {
		pKey->Data = NULL;
		pKey->Size = 0;
	}
	if ( pIterator == NULL ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( pIterator->Map == NULL ) {
		return NULL;
	}
	if (
		!__xrtMapCanRead(pIterator->Map) ||
		(pIterator->Version != pIterator->Map->Version)
	) {
		if ( pIterator->Version != pIterator->Map->Version ) {
			__xrtErrorSetInvalidState();
		}
		pIterator->Map = NULL;
		pIterator->Next = NULL;
		return NULL;
	}
	pEntry = pIterator->Next;
	if ( pEntry == NULL ) {
		pIterator->Map = NULL;
		return NULL;
	}
	pIterator->Next = pIterator->Direction > 0 ?
		pEntry->OrderNext : pEntry->OrderPrev;
	if ( pKey != NULL ) {
		*pKey = __xrtMapKey(pIterator->Map, pEntry);
	}
	return __xrtMapValue(pIterator->Map, pEntry);
}



/* 提前结束迭代并清除它持有的借用状态。 */
XRT_API void xrtMapIterEnd(xmapiter* pIterator)
{
	if ( pIterator == NULL ) {
		return;
	}

	memset(pIterator, 0, sizeof(xmapiter));
}

#endif
