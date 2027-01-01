#include "../internal/xrt_net_buffer.h"



#if defined(XRT_FEATURE_NET_BUFFER)

/* 分配连续的拥有型网络字节结果。 */
xnetbytes* __xrtNetBytesAlloc(size_t iSize, xnetwspan* pSpan)
{
	xnetbytes* pBytes;
	size_t iAllocation;

	if ( pSpan == NULL ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	pSpan->Data = NULL;
	pSpan->Size = 0;
	if ( iSize > (SIZE_MAX - offsetof(xnetbytes, Data)) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	iAllocation = offsetof(xnetbytes, Data) + iSize;
	pBytes = (xnetbytes*)xrtMalloc(iAllocation);
	if ( pBytes == NULL ) {
		return NULL;
	}
	pBytes->View.Data = pBytes->Data;
	pBytes->View.Size = iSize;
	pBytes->References = 1;
	pSpan->Data = pBytes->Data;
	pSpan->Size = iSize;
	return pBytes;
}



/* 复制任意字节为独立拥有的不可变结果，保留内嵌 NUL。 */
XRT_API xnetbytes* xrtNetBytesCopy(const void* pData, size_t iSize)
{
	if (!pData && iSize) { __xrtErrorSetInvalidArgument(); return NULL; }
	xnetwspan Span = {0}; xnetbytes* pBytes = __xrtNetBytesAlloc(iSize, &Span);
	if (pBytes && iSize) memcpy(Span.Data, pData, iSize);
	return pBytes;
}

/* 增加拥有型网络字节结果的引用。 */
XRT_API xnetbytes* xrtNetBytesRef(xnetbytes* pBytes)
{
	xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) return NULL;
	bool bHeld = pBytes && xrtRefRetain(&pBytes->References) >= 0;
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	if ( !bHeld ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	return pBytes;
}



/* 释放拥有型网络字节结果。 */
XRT_API void xrtNetBytesDestroy(xnetbytes* pBytes)
{
	if (!pBytes) return;
	xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	int32 iReferences = xrtRefRelease(&pBytes->References);
	if (iReferences < 0) abort();
	if (!iReferences) xrtFree(pBytes);
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
}



/* 返回拥有型网络字节结果的借用视图。 */
XRT_API xbytesview xrtNetBytesView(const xnetbytes* pBytes)
{
	xbytesview Empty = { NULL, 0 };

	return pBytes != NULL ? pBytes->View : Empty;
}



/* 返回拥有块尾部可直接写入的字节数。 */
static size_t __xrtNetBlockWritable(const xnetblock* pBlock)
{
	if ( (pBlock == NULL) || (pBlock->Class == XRT_NET_BLOCK_REF) ||
		(pBlock->Class == XRT_NET_BLOCK_FILE) ||
		(pBlock->End > pBlock->Capacity) ) {
		return 0;
	}
	return pBlock->Capacity - pBlock->End;
}



/* 选择第一个能够容纳请求的缓存尺寸类。 */
static uint32 __xrtNetBufClass(const xnetbufpool* pPool, size_t iMinimum)
{
	uint32 i;

	if ( pPool == NULL ) {
		return XRT_NET_BLOCK_DYNAMIC;
	}
	for ( i = 0; i < XNET_BUFFER_CLASS_COUNT; i++ ) {
		if ( iMinimum <= pPool->Config.BlockSize[i] ) {
			return i;
		}
	}
	return XRT_NET_BLOCK_DYNAMIC;
}



/* 将一个活动块计入池实时统计。 */
static bool __xrtNetBufPoolAddLive(xnetbufpool* pPool, size_t iBytes)
{
	if ( pPool == NULL ) {
		return true;
	}
	if ( (pPool->Info.LiveBlocks == SIZE_MAX) ||
		(pPool->Info.LiveBytes > (SIZE_MAX - iBytes)) ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}
	pPool->Info.LiveBlocks++;
	pPool->Info.LiveBytes += iBytes;
	if ( pPool->Info.LiveBlocks > pPool->Info.PeakBlocks ) {
		pPool->Info.PeakBlocks = pPool->Info.LiveBlocks;
	}
	if ( pPool->Info.LiveBytes > pPool->Info.PeakBytes ) {
		pPool->Info.PeakBytes = pPool->Info.LiveBytes;
	}
	return true;
}



/* 分配一个拥有数据区的块，优先复用最小匹配尺寸类。 */
static xnetblock* __xrtNetBlockAllocImpl(xnetbufpool* pPool, size_t iMinimum)
{
	xnetblock* pBlock = NULL;
	uint32 iClass;
	size_t iCapacity;
	size_t iAllocation;

	if ( iMinimum == 0 ) {
		iMinimum = 1;
	}
	iClass = __xrtNetBufClass(pPool, iMinimum);
	iCapacity = iClass < XNET_BUFFER_CLASS_COUNT ?
		pPool->Config.BlockSize[iClass] : iMinimum;
	if ( (pPool != NULL) && (iClass < XNET_BUFFER_CLASS_COUNT) &&
		(pPool->Free[iClass] != NULL) ) {
		pBlock = pPool->Free[iClass];
		pPool->Free[iClass] = pBlock->Next;
		pPool->Cached[iClass]--;
		pPool->Info.CachedBlocks--;
		pPool->Info.CachedBytes -= pBlock->Capacity;
		pPool->Info.ReuseCount++;
	}
	if ( pBlock == NULL ) {
		if ( iCapacity > (SIZE_MAX - offsetof(xnetblock, Data)) ) {
			__xrtErrorSetSizeOverflow();
			return NULL;
		}
		iAllocation = offsetof(xnetblock, Data) + iCapacity;
		pBlock = (xnetblock*)xrtMalloc(iAllocation);
		if ( pBlock == NULL ) {
			return NULL;
		}
		if ( pPool != NULL ) {
			pPool->Info.AllocCount++;
			if ( iClass == XRT_NET_BLOCK_DYNAMIC ) {
				pPool->Info.DynamicCount++;
			}
		}
	}
	memset(pBlock, 0, offsetof(xnetblock, Data));
	pBlock->Pool = pPool;
	pBlock->Capacity = iCapacity;
	pBlock->Class = iClass;
	if ( !__xrtNetBufPoolAddLive(pPool, iCapacity) ) {
		xrtFree(pBlock);
		return NULL;
	}
	return pBlock;
}

static xnetblock* __xrtNetBlockAlloc(xnetbufpool* pPool, size_t iMinimum)
{
	if (!__xrtNetBufPoolAcquire(pPool)) return NULL;
	xnetblock* pBlock = __xrtNetBlockAllocImpl(pPool, iMinimum);
	if (pBlock) __xrtNetBufPoolLeave(pPool);
	else __xrtNetBufPoolRelease(pPool, 1);
	return pBlock;
}


/* 按原顺序回收已摘下的块。同池连续块共用活动登记，回调前先结清上一批。 */
static void __xrtNetBlockFreeChain(xnetblock* pBlock)
{
	size_t iCount = 0;
	while ( pBlock ) {
		xnetbufpool* pPool = pBlock->Pool;
		xnetblock* pNext = pBlock->Next;

		if ( pPool ) {
			if ( !iCount && !__xrtNetBufPoolEnterTerminal(pPool) ) {
				abort();
			}
			size_t iBytes = pBlock->Class == XRT_NET_BLOCK_FILE ? 0 :
				(pBlock->Class == XRT_NET_BLOCK_REF ? pBlock->ExternalSize : pBlock->Capacity);
			if ( pPool->Info.LiveBlocks ) {
				pPool->Info.LiveBlocks--;
			}
			pPool->Info.LiveBytes = pPool->Info.LiveBytes >= iBytes ?
				pPool->Info.LiveBytes - iBytes : 0;
		}
		if ( pBlock->Release != NULL ) {
			xnetreleaseproc pRelease = pBlock->Release;
			ptr pContext = pBlock->ReleaseContext;
			cbytes pData = pBlock->External;
			size_t iSize = pBlock->ExternalSize;

			xrtFree(pBlock);
			pRelease(pContext, pData, iSize);
		} else if ( (pPool != NULL) && (pBlock->Class < XNET_BUFFER_CLASS_COUNT) &&
			(pBlock->Capacity <= pPool->Config.MaxCacheBytes) &&
			(pPool->Cached[pBlock->Class] <
			 pPool->Config.CacheLimit[pBlock->Class]) &&
			(pPool->Info.CachedBytes <=
			 (pPool->Config.MaxCacheBytes - pBlock->Capacity)) ) {
			uint32 iClass = pBlock->Class;

			pBlock->Next = pPool->Free[iClass];
			pBlock->Begin = 0;
			pBlock->End = 0;
			pPool->Free[iClass] = pBlock;
			pPool->Cached[iClass]++;
			pPool->Info.CachedBlocks++;
			pPool->Info.CachedBytes += pBlock->Capacity;
		} else {
			xrtFree(pBlock);
		}
		/* 每批最多归还 32 个租约，限制单次所有权变更的工作量。 */
		if ( pPool ) {
			iCount++;
			if ( !pNext || pNext->Pool != pPool || pNext->Release || iCount == 32 ) {
				__xrtNetBufPoolRelease(pPool, iCount);
				iCount = 0;
			}
		}
		pBlock = pNext;
	}
}



/* 将一个非空块挂到缓冲链尾部。 */
static void __xrtNetBufLink(xnetbuf* pBuffer, xnetblock* pBlock)
{
	pBlock->Next = NULL;
	if ( pBuffer->Tail != NULL ) {
		pBuffer->Tail->Next = pBlock;
	} else {
		pBuffer->Head = pBlock;
	}
	pBuffer->Tail = pBlock;
	pBuffer->Blocks++;
}



/* 检查缓冲当前没有未完成的写入预留。 */
static bool __xrtNetBufMutable(xnetbuf* pBuffer, cstr sOperation)
{
	if ( pBuffer == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( pBuffer->Reserved != NULL ) {
		__xrtNetSetError(XERR_STATE, XNET_ERROR_BUFFER_STATE,
			sOperation, "network buffer has an active write reservation", 0);
		return false;
	}
	return true;
}



/* 释放由缓冲接管的 XRT 分配。 */
static void __xrtNetBufFreeTaken(ptr pContext, cbytes pData, size_t iSize)
{
	(void)pContext;
	(void)iSize;
	xrtFree((ptr)pData);
}



/* 写入默认缓冲池配置。 */
XRT_API void xrtNetBufPoolConfigInit(xnetbufpoolconfig* pConfig)
{
	if ( pConfig == NULL ) {
		return;
	}
	memset(pConfig, 0, sizeof(*pConfig));
	pConfig->BlockSize[0] = 512;
	pConfig->BlockSize[1] = 2048;
	pConfig->BlockSize[2] = 8192;
	pConfig->BlockSize[3] = 32768;
	pConfig->CacheLimit[0] = 256;
	pConfig->CacheLimit[1] = 128;
	pConfig->CacheLimit[2] = 64;
	pConfig->CacheLimit[3] = 16;
	pConfig->MaxCacheBytes = 2u * 1024u * 1024u;
}



/* 验证尺寸类严格递增并且缓存预算可安全计算。 */
bool __xrtNetBufPoolConfigValid(const xnetbufpoolconfig* pConfig)
{
	uint32 i;

	if ( pConfig->MaxCacheBytes == 0 ) {
		__xrtNetSetError(XERR_VALUE, XNET_ERROR_BUFFER_STATE,
			"create-buffer-pool", "buffer pool cache budget must be non-zero", 0);
		return false;
	}
	for ( i = 0; i < XNET_BUFFER_CLASS_COUNT; i++ ) {
		if ( (pConfig->BlockSize[i] == 0) ||
			(pConfig->BlockSize[i] >
			 (SIZE_MAX - offsetof(xnetblock, Data))) ||
			((i != 0) &&
			 (pConfig->BlockSize[i] <= pConfig->BlockSize[i - 1])) ) {
			__xrtNetSetError(XERR_VALUE, XNET_ERROR_BUFFER_STATE,
				"create-buffer-pool", "buffer pool classes must be non-zero and strictly increasing", 0);
			return false;
		}
	}
	return true;
}



/* 创建一个线程归属缓冲池。 */
XRT_API xnetbufpool* xrtNetBufPoolCreate(const xnetbufpoolconfig* pConfig)
{
	xnetbufpoolconfig Config;
	xnetbufpool* pPool;

	xrtNetBufPoolConfigInit(&Config);
	if ( pConfig != NULL ) {
		Config = *pConfig;
	}
	if ( !__xrtNetBufPoolConfigValid(&Config) ) {
		return NULL;
	}
	pPool = (xnetbufpool*)xrtCalloc(1, sizeof(*pPool));
	if ( pPool == NULL ) {
		return NULL;
	}
	pPool->Config = Config;
	pPool->References = 1;
	pPool->CreatorOwned = true;
	return pPool;
}



/* 将缓存从大块开始裁剪到指定总字节数。 */
static size_t __xrtNetBufPoolTrim(xnetbufpool* pPool, size_t iRetainBytes)
{
	size_t iFreed = 0;
	uint32 iClass = XNET_BUFFER_CLASS_COUNT;

	if ( pPool == NULL ) {
		__xrtErrorSetInvalidArgument();
		return 0;
	}
	while ( (iClass != 0) && (pPool->Info.CachedBytes > iRetainBytes) ) {
		xnetblock* pBlock;

		iClass--;
		while ( (pPool->Free[iClass] != NULL) &&
			(pPool->Info.CachedBytes > iRetainBytes) ) {
			pBlock = pPool->Free[iClass];
			pPool->Free[iClass] = pBlock->Next;
			pPool->Cached[iClass]--;
			pPool->Info.CachedBlocks--;
			pPool->Info.CachedBytes -= pBlock->Capacity;
			xrtFree(pBlock);
			iFreed++;
		}
	}
	return iFreed;
}

XRT_API size_t xrtNetBufPoolTrim(xnetbufpool* pPool, size_t iRetainBytes)
{
	if (!pPool) { __xrtErrorSetInvalidArgument(); return 0; }
	if (!__xrtNetBufPoolEnterTerminal(pPool)) return 0;
	size_t iFreed = __xrtNetBufPoolTrim(pPool, iRetainBytes);
	__xrtNetBufPoolLeave(pPool);
	return iFreed;
}


/* 销毁一个已经没有实时块的缓冲池。 */
XRT_API bool xrtNetBufPoolDestroy(xnetbufpool* pPool)
{
	if ( pPool == NULL ) {
		return true;
	}
	xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) return false;
	if (!pPool->CreatorOwned || pPool->Retired) {
		if (!xrtOwnershipScopeEnd(&Mutation)) abort();
		__xrtErrorSetInvalidState(); return false;
	}
	if ( pPool->Leases || pPool->Info.LiveBlocks || __xrtAtomicRefLoad(&pPool->OwnershipActive) ) {
		if (!xrtOwnershipScopeEnd(&Mutation)) abort();
		__xrtNetSetError(XERR_STATE, XNET_ERROR_POOL_BUSY,
			"destroy-buffer-pool", "buffer pool still owns block leases or release work", 0);
		return false;
	}
	/* A real creator reference covers trimming. Pins can outlive native cache
	 * retirement, but they never keep a worker-affine allocator usable. */
	pPool->OwnershipActive = 1; pPool->CreatorOwned = false;
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	(void)__xrtNetBufPoolTrim(pPool, 0);
	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	#if defined(XRT_FEATURE_NET_ENGINE)
		if (pPool->ParentHeld) abort();
		pPool->ParentEngine = NULL;
	#endif
	pPool->Retired = true; pPool->OwnershipActive = 0;
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	__xrtNetBufPoolDrop(pPool);
	return true;
}



/* 复制缓冲池统计。 */
XRT_API void xrtNetBufPoolGet(const xnetbufpool* pPool, xnetbufpoolinfo* pInfo)
{
	if ( pInfo == NULL ) {
		return;
	}
	memset(pInfo, 0, sizeof(*pInfo));
	if ( pPool != NULL ) {
		*pInfo = pPool->Info;
	}
}



/* 初始化一个空缓冲链。 */
XRT_API bool xrtNetBufInit(xnetbuf* pBuffer, xnetbufpool* pPool)
{
	if ( pBuffer == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	memset(pBuffer, 0, sizeof(*pBuffer));
	pBuffer->Pool = pPool;
	return true;
}



/* 已确认没有写预留，先摘下整条链再释放。 */
static size_t __xrtNetBufDiscardAll(xnetbuf* pBuffer)
{
	xnetblock* pBlock = pBuffer->Head;
	size_t iSize = pBuffer->Size;

	pBuffer->Head = pBuffer->Tail = NULL;
	pBuffer->Size = pBuffer->Blocks = 0;
	__xrtNetBlockFreeChain(pBlock);
	return iSize;
}



/* 释放缓冲链全部块和未提交预留。 */
XRT_API void xrtNetBufClear(xnetbuf* pBuffer)
{
	if ( pBuffer == NULL ) {
		return;
	}
	if ( pBuffer->Reserved != NULL ) {
		(void)xrtNetBufCancel(pBuffer);
	}
	if ( pBuffer->Head != NULL ) {
		(void)__xrtNetBufDiscardAll(pBuffer);
	}
}



/* 返回缓冲总字节数。 */
XRT_API size_t xrtNetBufSize(const xnetbuf* pBuffer)
{
	return pBuffer != NULL ? pBuffer->Size : 0;
}



/* 返回缓冲是否为空。 */
XRT_API bool xrtNetBufEmpty(const xnetbuf* pBuffer)
{
	return (pBuffer == NULL) || (pBuffer->Size == 0);
}



/* 返回缓冲当前非空 Span 数。 */
XRT_API size_t xrtNetBufSpanCount(const xnetbuf* pBuffer)
{
	return pBuffer != NULL ? pBuffer->Blocks : 0;
}



/* 获取缓冲链前若干只读 Span。 */
XRT_API size_t xrtNetBufSpans(const xnetbuf* pBuffer,
	xnetspan* pSpans, size_t iCapacity)
{
	xnetblock* pBlock;
	size_t iCount = 0;

	if ( (pBuffer == NULL) || ((pSpans == NULL) && (iCapacity != 0)) ) {
		__xrtErrorSetInvalidArgument();
		return 0;
	}
	pBlock = pBuffer->Head;
	while ( (pBlock != NULL) && (iCount < iCapacity) ) {
		size_t iReadable = __xrtNetBlockReadable(pBlock);

		if ( pBlock->Class == XRT_NET_BLOCK_FILE ) {
			break;
		}
		if ( iReadable != 0 ) {
			pSpans[iCount].Data = __xrtNetBlockData(pBlock) + pBlock->Begin;
			pSpans[iCount].Size = iReadable;
			iCount++;
		}
		pBlock = pBlock->Next;
	}
	return iCount;
}



/* 获取首个连续可读 Span。 */
XRT_API bool xrtNetBufFront(const xnetbuf* pBuffer, xnetspan* pSpan)
{
	if ( (pBuffer == NULL) || (pSpan == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( (pBuffer->Size == 0) ||
		(pBuffer->Head->Class == XRT_NET_BLOCK_FILE) ) {
		pSpan->Data = NULL;
		pSpan->Size = 0;
		return false;
	}
	pSpan->Data = __xrtNetBlockData(pBuffer->Head) + pBuffer->Head->Begin;
	pSpan->Size = __xrtNetBlockReadable(pBuffer->Head);
	return true;
}



/* 原子追加一份数据副本。 */
XRT_API bool xrtNetBufAppend(xnetbuf* pBuffer, const void* pData, size_t iSize)
{
	xnetblock* pBlock = NULL;
	size_t iTailWrite;

	if ( !__xrtNetBufMutable(pBuffer, "append-buffer") ) {
		return false;
	}
	if ( iSize == 0 ) {
		return true;
	}
	if ( pData == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( pBuffer->Size > (SIZE_MAX - iSize) ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}
	iTailWrite = __xrtNetBlockWritable(pBuffer->Tail);
	if ( iTailWrite < iSize ) {
		/* 分配器保证容量足够。先复制溢出部分，分配失败时原尾块保持不变。 */
		size_t iRemaining = iSize - iTailWrite;
		pBlock = __xrtNetBlockAlloc(pBuffer->Pool, iRemaining);
		if ( pBlock == NULL ) {
			return false;
		}
		memcpy(pBlock->Data, (cbytes)pData + iTailWrite, iRemaining);
		pBlock->End = iRemaining;
	} else {
		iTailWrite = iSize;
	}
	if ( iTailWrite != 0 ) {
		memmove(pBuffer->Tail->Data + pBuffer->Tail->End, pData, iTailWrite);
		pBuffer->Tail->End += iTailWrite;
	}
	if ( pBlock != NULL ) {
		__xrtNetBufLink(pBuffer, pBlock);
	}
	pBuffer->Size += iSize;
	return true;
}



/* 为协议封装分配一个头部块并挂到现有链首，不搬移后续负载。 */
XRT_API bool xrtNetBufPrepend(
	xnetbuf* pBuffer,
	const void* pData,
	size_t iSize
)
{
	xnetblock* pBlock;

	if ( !__xrtNetBufMutable(pBuffer, "prepend-buffer") ) {
		return false;
	}
	if ( iSize == 0u ) {
		return true;
	}
	if ( pData == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( pBuffer->Size > (SIZE_MAX - iSize) ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}
	pBlock = __xrtNetBlockAlloc(pBuffer->Pool, iSize);
	if ( pBlock == NULL ) {
		return false;
	}
	memcpy(pBlock->Data, pData, iSize);
	pBlock->End = iSize;
	pBlock->Next = pBuffer->Head;
	pBuffer->Head = pBlock;
	if ( pBuffer->Tail == NULL ) {
		pBuffer->Tail = pBlock;
	}
	pBuffer->Size += iSize;
	pBuffer->Blocks++;
	return true;
}



/* 外部数据和文件区间共用块头。文件只持有描述符，不占用载荷内存。 */
static bool __xrtNetBufAppendRef(xnetbuf* pBuffer, const void* pData,
	size_t iSize, xnetreleaseproc pRelease, ptr pContext, uint32 iOrigin, uint32 iClass)
{
	bool bFile = iClass == XRT_NET_BLOCK_FILE;

	if ( !__xrtNetBufMutable(pBuffer, bFile ? "append-buffer-file" : "append-buffer-reference") ) {
		return false;
	}
	if ( !pData || !iSize || (bFile && !pRelease) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( pBuffer->Size > SIZE_MAX - iSize ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}
	xnetbufpool* pPool = pBuffer->Pool;
	if ( pPool && !__xrtNetBufPoolAcquire(pPool) ) {
		return false;
	}
	xnetblock* pBlock = (xnetblock*)xrtMalloc(offsetof(xnetblock, Data));
	if ( !pBlock || (pPool && !__xrtNetBufPoolAddLive(pPool, bFile ? 0 : iSize)) ) {
		if ( pBlock ) {
			xrtFree(pBlock);
		}
		if ( pPool ) {
			__xrtNetBufPoolRelease(pPool, 1);
		}
		return false;
	}
	memset(pBlock, 0, offsetof(xnetblock, Data));
	pBlock->Pool = pPool;
	pBlock->External = (cbytes)pData;
	pBlock->Release = pRelease;
	pBlock->ReleaseContext = pContext;
	pBlock->End = iSize;
	pBlock->ExternalSize = iSize;
	pBlock->Class = iClass;
	pBlock->Flags = iOrigin;
	if ( pPool ) {
		pPool->Info.AllocCount++;
		pPool->Info.RefCount++;
		__xrtNetBufPoolLeave(pPool);
	}
	__xrtNetBufLink(pBuffer, pBlock);
	pBuffer->Size += iSize;
	return true;
}



/* 追加一段借用数据。 */
XRT_API bool xrtNetBufAppendBorrow(xnetbuf* pBuffer,
	const void* pData, size_t iSize)
{
	return __xrtNetBufAppendRef(pBuffer, pData, iSize, NULL, NULL, 0, XRT_NET_BLOCK_REF);
}



/* 接管一段由 XRT 分配的数据。 */
XRT_API bool xrtNetBufAppendTake(xnetbuf* pBuffer, ptr pData, size_t iSize)
{
	return __xrtNetBufAppendRef(pBuffer, pData, iSize,
		__xrtNetBufFreeTaken, NULL, XRT_NET_BLOCK_OWN_TAKE, XRT_NET_BLOCK_REF);
}



/* 接管一段带自定义释放过程的数据。 */
XRT_API bool xrtNetBufAppendRef(xnetbuf* pBuffer, const void* pData,
	size_t iSize, xnetreleaseproc pRelease, ptr pContext)
{
	if ( pRelease == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	return __xrtNetBufAppendRef(pBuffer, pData, iSize, pRelease, pContext, 0, XRT_NET_BLOCK_REF);
}

bool __xrtNetBufAppendNative(xnetbuf* pBuffer, const void* pData, size_t iSize,
	xnetreleaseproc pRelease, ptr pContext, uint32 iOrigin)
{
	if (!pRelease || (iOrigin != XRT_NET_BLOCK_OWN_TCP_SEND && iOrigin != XRT_NET_BLOCK_OWN_TCP_BUFFER &&
		iOrigin != XRT_NET_BLOCK_OWN_TCP_REFS)) {
		__xrtErrorSetInvalidArgument(); return false;
	}
	return __xrtNetBufAppendRef(pBuffer, pData, iSize, pRelease, pContext, iOrigin, XRT_NET_BLOCK_REF);
}
static void __xrtNetBufBytesRelease(ptr pContext, cbytes pData, size_t iSize)
{ (void)pData; (void)iSize; xrtNetBytesDestroy(pContext); }
XRT_API bool xrtNetBufAppendBytes(xnetbuf* pBuffer, xnetbytes* pBytes, size_t iOffset, size_t iSize)
{
	if (!pBuffer || !pBytes) { __xrtErrorSetInvalidArgument(); return false; }
	if (iOffset > pBytes->View.Size || iSize > pBytes->View.Size - iOffset) { __xrtErrorSetRange(); return false; }
	if (!__xrtNetBufMutable(pBuffer, "append-buffer-bytes")) return false;
	if (!iSize) return true;
	if (!xrtNetBytesRef(pBytes)) return false;
	if (__xrtNetBufAppendRef(pBuffer, pBytes->View.Data + iOffset, iSize,
		__xrtNetBufBytesRelease, pBytes, XRT_NET_BLOCK_OWN_BYTES, XRT_NET_BLOCK_REF)) return true;
	xrtNetBytesDestroy(pBytes); return false;
}

/* A block is uniquely owned storage, NOT a fabricated reference-counted node.
 * Its actual pool lease and certified payload owners are the graph children.
 * This read-only walker never calls an arbitrary release callback. */
static bool __xrtNetBlockOwnership(const xnetblock* pBlock, __xrt_net_block_trace pNative,
	const void* pOwner, xrtownershipvisitor pVisit, ptr pContext)
{
	if (!pBlock || pBlock->Begin > pBlock->End || pBlock->Class > XRT_NET_BLOCK_FILE) return false;
	if (pBlock->Pool && pVisit && !pVisit(xrtNetBufPoolOwnership(pBlock->Pool), pContext)) return false;
	if (pBlock->Class < XRT_NET_BLOCK_REF) {
		return pBlock->End <= pBlock->Capacity && !pBlock->External && !pBlock->Release &&
			!pBlock->ReleaseContext && !pBlock->Flags;
	}
	if (pBlock->Class != XRT_NET_BLOCK_REF || !pBlock->External || pBlock->End > pBlock->ExternalSize) return false;
	if (pBlock->Flags == XRT_NET_BLOCK_OWN_TAKE)
		return pBlock->Release == __xrtNetBufFreeTaken && !pBlock->ReleaseContext;
	if (pBlock->Flags == XRT_NET_BLOCK_OWN_BYTES) {
		if (pBlock->Release != __xrtNetBufBytesRelease || !pBlock->ReleaseContext) return false;
		const xnetbytes* pBytes = pBlock->ReleaseContext;
		uintptr_t start = (uintptr_t)pBytes->View.Data, data = (uintptr_t)pBlock->External;
		if (data < start || data - start > pBytes->View.Size || pBlock->ExternalSize > pBytes->View.Size - (data - start)) return false;
		return !pVisit || pVisit(xrtNetBytesOwnership(pBytes), pContext);
	}
	return (pBlock->Flags == XRT_NET_BLOCK_OWN_TCP_SEND || pBlock->Flags == XRT_NET_BLOCK_OWN_TCP_BUFFER ||
		pBlock->Flags == XRT_NET_BLOCK_OWN_TCP_REFS) &&
		pNative && pNative(pBlock, pOwner, pVisit, pContext);
}
bool __xrtNetBufOwnershipWalk(const xnetbuf* pBuffer, __xrt_net_block_trace pNative,
	const void* pOwner, xrtownershipvisitor pVisit, ptr pContext)
{
	if (!pBuffer) return false;
	size_t iCount = 0, iSize = 0; const xnetblock* pTail = NULL;
	for (const xnetblock* pBlock = pBuffer->Head; pBlock; pBlock = pBlock->Next) {
		if (++iCount > pBuffer->Blocks || !__xrtNetBlockOwnership(pBlock, pNative, pOwner, pVisit, pContext) ||
			pBlock->End - pBlock->Begin > SIZE_MAX - iSize) return false;
		iSize += pBlock->End - pBlock->Begin; pTail = pBlock;
	}
	if (iCount != pBuffer->Blocks || iSize != pBuffer->Size || pTail != pBuffer->Tail) return false;
	if (pBuffer->Reserved) {
		if (pBuffer->Reserved->Class >= XRT_NET_BLOCK_REF) return false;
		if (pBuffer->ReservedNew) {
			if (pBuffer->Reserved->Next || pBuffer->Reserved == pTail ||
				!__xrtNetBlockOwnership(pBuffer->Reserved, NULL, NULL, pVisit, pContext)) return false;
		} else if (pBuffer->Reserved != pTail) return false;
	} else if (pBuffer->ReservedNew) return false;
	return true;
}

XRT_API bool xrtNetBufOwnershipTrace(const xnetbuf* pBuffer,
    xrtownershipvisitor pVisit, ptr pContext)
{
	return pVisit && __xrtNetBufOwnershipWalk(pBuffer, NULL, NULL, pVisit, pContext);
}


/* 追加文件描述符节点；节点参与缓冲顺序和消费，但不会暴露为内存 Span。 */
bool __xrtNetBufAppendFile(
	xnetbuf* pBuffer,
	ptr pDescriptor,
	size_t iSize,
	xnetreleaseproc pRelease,
	ptr pContext
)
{
	return __xrtNetBufAppendRef(pBuffer, pDescriptor, iSize,
		pRelease, pContext, 0, XRT_NET_BLOCK_FILE);
}



/* 查询文件队首而不泄露内部块结构。 */
bool __xrtNetBufFileFront(
	const xnetbuf* pBuffer,
	ptr* pDescriptor,
	size_t* pOffset,
	size_t* pSize
)
{
	xnetblock* pBlock;

	if ( (pBuffer == NULL) || (pDescriptor == NULL) ||
		(pOffset == NULL) || (pSize == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	pBlock = pBuffer->Head;
	if ( (pBlock == NULL) || (pBlock->Class != XRT_NET_BLOCK_FILE) ) {
		return false;
	}
	*pDescriptor = (ptr)pBlock->External;
	*pOffset = pBlock->Begin;
	*pSize = __xrtNetBlockReadable(pBlock);
	return true;
}



/* 预留至少给定大小的连续尾部空间。 */
XRT_API bool xrtNetBufReserve(xnetbuf* pBuffer,
	size_t iMinimum, xnetwspan* pSpan)
{
	xnetblock* pBlock;

	if ( (pBuffer == NULL) || (pSpan == NULL) || (iMinimum == 0) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( pBuffer->Reserved != NULL ) {
		__xrtNetSetError(XERR_STATE, XNET_ERROR_BUFFER_STATE,
			"reserve-buffer", "network buffer already has a write reservation", 0);
		return false;
	}
	pBlock = pBuffer->Tail;
	if ( __xrtNetBlockWritable(pBlock) >= iMinimum ) {
		pBuffer->Reserved = pBlock;
		pBuffer->ReservedNew = false;
	} else {
		pBlock = __xrtNetBlockAlloc(pBuffer->Pool, iMinimum);
		if ( pBlock == NULL ) {
			return false;
		}
		pBuffer->Reserved = pBlock;
		pBuffer->ReservedNew = true;
	}
	pSpan->Data = pBlock->Data + pBlock->End;
	pSpan->Size = pBlock->Capacity - pBlock->End;
	return true;
}



/* 提交预留空间中的已写字节。 */
XRT_API bool xrtNetBufCommit(xnetbuf* pBuffer, size_t iSize)
{
	xnetblock* pBlock;
	size_t iWritable;

	if ( (pBuffer == NULL) || (pBuffer->Reserved == NULL) ) {
		__xrtNetSetError(XERR_STATE, XNET_ERROR_BUFFER_STATE,
			"commit-buffer", "network buffer has no write reservation", 0);
		return false;
	}
	pBlock = pBuffer->Reserved;
	iWritable = __xrtNetBlockWritable(pBlock);
	if ( iSize > iWritable ) {
		__xrtNetSetError(XERR_RANGE, XNET_ERROR_BUFFER,
			"commit-buffer", "committed byte count exceeds the reservation", 0);
		return false;
	}
	if ( pBuffer->Size > (SIZE_MAX - iSize) ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}
	if ( iSize == 0 ) {
		return xrtNetBufCancel(pBuffer);
	}
	pBlock->End += iSize;
	if ( pBuffer->ReservedNew ) {
		__xrtNetBufLink(pBuffer, pBlock);
		pBuffer->ReservedNew = false;
	}
	pBuffer->Size += iSize;
	pBuffer->Reserved = NULL;
	return true;
}



/* 放弃当前写入预留。 */
XRT_API bool xrtNetBufCancel(xnetbuf* pBuffer)
{
	if ( (pBuffer == NULL) || (pBuffer->Reserved == NULL) ) {
		__xrtNetSetError(XERR_STATE, XNET_ERROR_BUFFER_STATE,
			"cancel-buffer", "network buffer has no write reservation", 0);
		return false;
	}
	if ( pBuffer->ReservedNew ) {
		__xrtNetBlockFreeChain(pBuffer->Reserved);
	}
	pBuffer->Reserved = NULL;
	pBuffer->ReservedNew = false;
	return true;
}



/* 在上层已经验证全部前置条件后移动块链，不重复维护链接细节。 */
void __xrtNetBufMoveTrusted(xnetbuf* pTarget, xnetbuf* pSource)
{
	if ( pSource->Head == NULL ) {
		return;
	}
	if ( pTarget->Tail != NULL ) {
		pTarget->Tail->Next = pSource->Head;
	} else {
		pTarget->Head = pSource->Head;
	}
	pTarget->Tail = pSource->Tail;
	pTarget->Size += pSource->Size;
	pTarget->Blocks += pSource->Blocks;
	pSource->Head = NULL;
	pSource->Tail = NULL;
	pSource->Size = 0;
	pSource->Blocks = 0;
	return;
}



/* 把源缓冲的全部块移动到目标尾部。 */
XRT_API bool xrtNetBufMove(xnetbuf* pTarget, xnetbuf* pSource)
{
	if ( (pTarget == NULL) || (pSource == NULL) || (pTarget == pSource) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( !__xrtNetBufMutable(pTarget, "move-buffer") ||
		!__xrtNetBufMutable(pSource, "move-buffer") ) {
		return false;
	}
	if ( pTarget->Size > (SIZE_MAX - pSource->Size) ) {
		__xrtErrorSetSizeOverflow();
		return false;
	}
	__xrtNetBufMoveTrusted(pTarget, pSource);
	return true;
}



/* 从指定偏移复制数据而不消费。 */
XRT_API size_t xrtNetBufPeek(const xnetbuf* pBuffer,
	size_t iOffset, void* pOutput, size_t iSize)
{
	xnetblock* pBlock;
	bytes pWrite = (bytes)pOutput;
	size_t iCopied = 0;

	if ( (pBuffer == NULL) || ((pOutput == NULL) && (iSize != 0)) ) {
		__xrtErrorSetInvalidArgument();
		return 0;
	}
	if ( (iSize == 0) || (iOffset >= pBuffer->Size) ) {
		return 0;
	}
	pBlock = pBuffer->Head;
	while ( (iCopied < iSize) && (pBlock != NULL) ) {
		if ( (pBlock->Class == XRT_NET_BLOCK_FILE) || (pBlock->Begin > pBlock->End) ) {
			break;
		}
		size_t iReadable = pBlock->End - pBlock->Begin;

		if ( iOffset >= iReadable ) {
			iOffset -= iReadable;
		} else {
			size_t iChunk = iReadable - iOffset;
			if ( iChunk > (iSize - iCopied) ) {
				iChunk = iSize - iCopied;
			}
			memcpy(pWrite + iCopied,
				__xrtNetBlockData(pBlock) + pBlock->Begin + iOffset, iChunk);
			iCopied += iChunk;
			iOffset = 0;
		}
		pBlock = pBlock->Next;
	}
	return iCopied;
}



/* 无池且无回调的块可直接释放，其余块在消费结束后按序回收。 */
#if defined(__MINGW64__) && defined(__x86_64__) && !defined(__clang__) && \
	defined(__GNUC__) && (__GNUC__ >= 8) && defined(__OPTIMIZE__) && !defined(__OPTIMIZE_SIZE__)
	/* 跨块处理单独编译，让首块读取和消费只保存必要的寄存器。 */
	#define XRT_INTERNAL_NET_BUFFER_INLINE_READ
	__attribute__((noinline))
#endif
static size_t __xrtNetBufDrain(
	xnetbuf* pBuffer, size_t iSize, bytes pOutput, bool bWipe
)
{
	xnetblock* pFirst = NULL;
	xnetblock* pLast = NULL;
	size_t iConsumed = 0;

	while ( (pBuffer->Head != NULL) && (iConsumed < iSize) ) {
		xnetblock* pBlock = pBuffer->Head;
		if ( (pBlock->Begin >= pBlock->End) ||
			 (pOutput && pBlock->Class == XRT_NET_BLOCK_FILE) ) {
			break;
		}
		size_t iReadable = pBlock->End - pBlock->Begin;
		size_t iChunk = iSize - iConsumed;
		if ( iChunk > iReadable ) {
			iChunk = iReadable;
		}
		if ( pOutput ) {
			memcpy(pOutput + iConsumed, __xrtNetBlockData(pBlock) + pBlock->Begin, iChunk);
		} else if ( bWipe && pBlock->Class != XRT_NET_BLOCK_REF &&
					pBlock->Class != XRT_NET_BLOCK_FILE ) {
			xrtSecureZero(pBlock->Data + pBlock->Begin, iChunk);
		}
		iConsumed += iChunk;
		pBuffer->Size -= iChunk;
		if ( iChunk < iReadable ) {
			pBlock->Begin += iChunk;
			break;
		}
		pBuffer->Head = pBlock->Next;
		pBuffer->Blocks--;
		if ( !pBuffer->Head ) {
			pBuffer->Tail = NULL;
		}
		if ( pBlock == pBuffer->Reserved ) {
			/* 保持预留地址，提交时重连已读空的尾块。 */
			pBlock->Begin = pBlock->End;
			pBuffer->ReservedNew = true;
			break;
		}
		if ( !pFirst && !pBlock->Release && !pBlock->Pool ) {
			xrtFree(pBlock);
		} else {
			if ( !pFirst ) {
				pFirst = pBlock;
			}
			pLast = pBlock;
		}
	}
	if ( pLast != NULL ) {
		pLast->Next = NULL;
		__xrtNetBlockFreeChain(pFirst);
	}
	return iConsumed;
}



/* 消费缓冲链前若干字节。 */
XRT_API size_t xrtNetBufConsume(xnetbuf* pBuffer, size_t iSize)
{
	if ( pBuffer == NULL ) {
		__xrtErrorSetInvalidArgument();
		return 0;
	}
	xnetblock* pHead = pBuffer->Head;
	if ( !pHead || !iSize ) {
		return 0;
	}
	if ( iSize < pHead->End - pHead->Begin ) {
		pHead->Begin += iSize;
		pBuffer->Size -= iSize;
		return iSize;
	}
	if ( iSize >= pBuffer->Size && !pBuffer->Reserved ) {
		return __xrtNetBufDiscardAll(pBuffer);
	}
	return __xrtNetBufDrain(pBuffer, iSize, NULL, false);
}



/* 清零即将消费的拥有块前缀，不修改外部数据。 */
size_t __xrtNetBufConsumeSecure(xnetbuf* pBuffer, size_t iSize)
{
	if ( pBuffer == NULL ) {
		__xrtErrorSetInvalidArgument();
		return 0;
	}
	return __xrtNetBufDrain(pBuffer, iSize, NULL, true);
}



/* 清零拥有块的完整存储区后按普通清理语义释放全部块。 */
void __xrtNetBufClearSecure(xnetbuf* pBuffer)
{
	xnetblock* pBlock;

	if ( pBuffer == NULL ) {
		return;
	}
	pBlock = pBuffer->Head;
	while ( pBlock != NULL ) {
		if ( (pBlock->Class != XRT_NET_BLOCK_REF) &&
			(pBlock->Class != XRT_NET_BLOCK_FILE) ) {
			xrtSecureZero(pBlock->Data, pBlock->Capacity);
		}
		pBlock = pBlock->Next;
	}
	if ( (pBuffer->Reserved != NULL) && pBuffer->ReservedNew &&
		(pBuffer->Reserved->Class != XRT_NET_BLOCK_REF) ) {
		xrtSecureZero(
			pBuffer->Reserved->Data,
			pBuffer->Reserved->Capacity
		);
	}
	xrtNetBufClear(pBuffer);
}



/* 复制并消费缓冲链前若干字节。 */
XRT_API size_t xrtNetBufRead(xnetbuf* pBuffer, void* pOutput, size_t iSize)
{
	if ( (pBuffer == NULL) || ((pOutput == NULL) && (iSize != 0)) ) {
		__xrtErrorSetInvalidArgument();
		return 0;
	}
	xnetblock* pHead = pBuffer->Head;
	if ( !pHead || !iSize || pHead->Class == XRT_NET_BLOCK_FILE ) {
		return 0;
	}
	if ( iSize < pHead->End - pHead->Begin ) {
		cbytes pData = pHead->Class == XRT_NET_BLOCK_REF ? pHead->External : pHead->Data;
		#if defined(XRT_INTERNAL_NET_BUFFER_INLINE_READ)
			/* MinGW GCC 可内联定长复制。最后一段对齐到请求末端，允许重复写入，避免越界。 */
			cbytes pSource = pData + pHead->Begin;
			bytes pTarget = (bytes)pOutput;
			if ( iSize > 512 ) {
				memcpy(pTarget, pSource, iSize);
			} else if ( iSize >= 16 ) {
				memcpy(pTarget, pSource, 16);
				#pragma GCC unroll 2
				for ( size_t i = 32; i < iSize; i += 16 ) {
					memcpy(pTarget + (i - 16), pSource + (i - 16), 16);
				}
				memcpy(pTarget + (iSize - 16), pSource + (iSize - 16), 16);
			} else if ( iSize >= 8 ) {
				memcpy(pTarget, pSource, 8);
				memcpy(pTarget + (iSize - 8), pSource + (iSize - 8), 8);
			} else if ( iSize >= 4 ) {
				memcpy(pTarget, pSource, 4);
				memcpy(pTarget + (iSize - 4), pSource + (iSize - 4), 4);
			} else {
				pTarget[0] = pSource[0];
				pTarget[iSize / 2] = pSource[iSize / 2];
				pTarget[iSize - 1] = pSource[iSize - 1];
			}
		#else
			memcpy(pOutput, pData + pHead->Begin, iSize);
		#endif
		pHead->Begin += iSize;
		pBuffer->Size -= iSize;
		return iSize;
	}
	return __xrtNetBufDrain(pBuffer, iSize, (bytes)pOutput, false);
}
#undef XRT_INTERNAL_NET_BUFFER_INLINE_READ



/* 查找一个字节并返回链内绝对偏移。 */
XRT_API size_t xrtNetBufFind(const xnetbuf* pBuffer,
	uint8 iByte, size_t iOffset)
{
	xnetblock* pBlock;
	size_t iPosition = iOffset;

	if ( (pBuffer == NULL) || (iOffset >= pBuffer->Size) ) {
		return XRT_NPOS;
	}
	pBlock = pBuffer->Head;
	while ( pBlock != NULL ) {
		if ( (pBlock->Class == XRT_NET_BLOCK_FILE) || (pBlock->Begin > pBlock->End) ) {
			break;
		}
		size_t iReadable = pBlock->End - pBlock->Begin;

		if ( iOffset >= iReadable ) {
			iOffset -= iReadable;
		} else {
			cbytes pData = __xrtNetBlockData(pBlock) + pBlock->Begin + iOffset;
			iReadable -= iOffset;
			iOffset = 0;
			cbytes pFound = (cbytes)memchr(pData, iByte, iReadable);
			if ( pFound != NULL ) {
				return iPosition + (size_t)(pFound - pData);
			}
			iPosition += iReadable;
		}
		pBlock = pBlock->Next;
	}
	return XRT_NPOS;
}



/* 在改变链或分配内存之前，确认整个前缀都可以按字节读取。 */
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)
__attribute__((noinline))
#endif
static bool __xrtNetBufMergePrefix(xnetbuf* pBuffer, size_t iSize, xnetspan* pSpan)
{
	size_t iRemaining = iSize;
	for ( xnetblock* p = pBuffer->Head; ; p = p->Next ) {
		if ( !p || p->Class == XRT_NET_BLOCK_FILE || p->Begin >= p->End ) {
			pSpan->Data = NULL;
			pSpan->Size = 0;
			__xrtNetSetError(XERR_STATE, XNET_ERROR_BUFFER_STATE,
				"pullup-buffer", "buffer prefix contains a file extent", 0);
			return false;
		}
		size_t iReadable = p->End - p->Begin;
		if ( iReadable >= iRemaining ) {
			break;
		}
		iRemaining -= iReadable;
	}

	/* 首块可写时保留已有字节，容量不足才分配新块。 */
	xnetblock* pBlock;
	xnetblock* pFirst = pBuffer->Head;
	size_t iHead = pFirst->End - pFirst->Begin;
	if ( __xrtNetBlockWritable(pFirst) >= iSize - iHead ) {
		pBlock = pFirst;
		pFirst = pFirst->Next;
	} else {
		pBlock = __xrtNetBlockAlloc(pBuffer->Pool, iSize);
		if ( pBlock == NULL ) {
			return false;
		}
		pBuffer->Blocks++;
	}

	/* 前缀已经验证，复制时直接摘下耗尽的块，保留末块未读部分。 */
	xnetblock* pLast = NULL;
	xnetblock* pSource = pFirst;
	iRemaining = iSize - (pBlock->End - pBlock->Begin);
	bytes pWrite = pBlock->Data + pBlock->End;
	while ( iRemaining ) {
		size_t iChunk = pSource->End - pSource->Begin;
		cbytes pData = __xrtNetBlockData(pSource) + pSource->Begin;
		if ( iChunk > iRemaining ) {
			memcpy(pWrite, pData, iRemaining);
			pSource->Begin += iRemaining;
			break;
		}
		memcpy(pWrite, pData, iChunk);
		pWrite += iChunk;
		iRemaining -= iChunk;
		pLast = pSource;
		pSource = pSource->Next;
		pBuffer->Blocks--;
	}
	pBlock->End = pBlock->Begin + iSize;
	pBlock->Next = pSource;
	pBuffer->Head = pBlock;
	if ( !pSource ) {
		pBuffer->Tail = pBlock;
	}
	if ( pLast ) {
		/* 先发布完整前缀。回调可能清空缓冲，池还可能立即复用同一地址。 */
		uintptr_t iAddress = (uintptr_t)pBlock;
		size_t iEnd = pBlock->End;
		pBlock->PullupEnd = iEnd;
		pLast->Next = NULL;
		__xrtNetBlockFreeChain(pFirst);
		pBlock = pBuffer->Head;
		if ( !pBlock || (uintptr_t)pBlock != iAddress ||
			 pBlock->Class >= XRT_NET_BLOCK_REF || pBlock->PullupEnd != iEnd ||
			 pBlock->Begin != iEnd - iSize ) {
			pSpan->Data = NULL;
			pSpan->Size = 0;
			__xrtNetSetError(XERR_STATE, XNET_ERROR_BUFFER_STATE,
				"pullup-buffer", "release callback changed the buffer prefix", 0);
			return false;
		}
		pBlock->PullupEnd = 0;
	}
	pSpan->Data = pBlock->Data + pBlock->Begin;
	pSpan->Size = iSize;
	return true;
}



/* 确保给定长度的缓冲前缀连续。 */
XRT_API bool xrtNetBufPullup(xnetbuf* pBuffer,
	size_t iSize, xnetspan* pSpan)
{
	if ( pSpan == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( !__xrtNetBufMutable(pBuffer, "pullup-buffer") ) {
		return false;
	}
	if ( iSize == 0 ) {
		pSpan->Data = NULL;
		pSpan->Size = 0;
		return true;
	}
	if ( iSize > pBuffer->Size ) {
		__xrtNetSetError(XERR_RANGE, XNET_ERROR_BUFFER,
			"pullup-buffer", "requested prefix exceeds buffered data", 0);
		return false;
	}
	xnetblock* pHead = pBuffer->Head;
	if ( pHead && pHead->Class != XRT_NET_BLOCK_FILE &&
		 pHead->End >= pHead->Begin && pHead->End - pHead->Begin >= iSize ) {
		pSpan->Data = __xrtNetBlockData(pHead) + pHead->Begin;
		pSpan->Size = iSize;
		return true;
	}
	return __xrtNetBufMergePrefix(pBuffer, iSize, pSpan);
}

#endif
