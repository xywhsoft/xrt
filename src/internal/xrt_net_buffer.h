#ifndef XRT_INTERNAL_NET_BUFFER_H
#define XRT_INTERNAL_NET_BUFFER_H

#include "xrt_net.h"



#if defined(XRT_FEATURE_NET_BUFFER)

/* 块分类编号四个缓存类，后跟动态块和外部引用块。 */
#define XRT_NET_BLOCK_DYNAMIC XNET_BUFFER_CLASS_COUNT
#define XRT_NET_BLOCK_REF (XNET_BUFFER_CLASS_COUNT + 1u)
#define XRT_NET_BLOCK_FILE (XNET_BUFFER_CLASS_COUNT + 2u)
/* Explicit resident origin tags, never inferred from a user callback address.
 * Flags is private reserved storage; legal block moves preserve the tag. */
enum {
	XRT_NET_BLOCK_OWN_TAKE = 1u,
	XRT_NET_BLOCK_OWN_BYTES = 2u,
	XRT_NET_BLOCK_OWN_TCP_SEND = 3u,
	XRT_NET_BLOCK_OWN_TCP_BUFFER = 4u,
	XRT_NET_BLOCK_OWN_TCP_REFS = 5u
};



/* 块头同时承担链节点；拥有块的数据紧随结构，引用块只保存外部视图。 */
struct xnetblock {
	xnetblock* Next;
	xnetbufpool* Pool;
	cbytes External;
	xnetreleaseproc Release;
	ptr ReleaseContext;
	size_t Begin;
	size_t End;
	size_t Capacity;
	union {
		size_t ExternalSize;
		size_t PullupEnd; /* 拥有块合并前缀时的末端，重新分配时清零。 */
	};
	uint32 Class;
	uint32 Flags;
	uint8 Data[1];
};



/* 缓冲池不加锁，由一个 worker 或一个调用线程独占。 */
struct xnetbufpool {
	/* Creator and EACH live block hold actual references. A block's lease
	 * ends only after its release callback and final pool access complete. */
	volatile int32 References;
	volatile int32 OwnershipActive;
	size_t Leases;
	const void* OwnershipClaim;
	bool CreatorOwned;
	bool Retired;
	bool OwnershipCleared;
	#if defined(XRT_FEATURE_NET_ENGINE)
		xnetengine* ParentEngine; /* borrowed while empty, real owner if ParentHeld */
		bool ParentHeld;
	#endif
	xnetbufpoolconfig Config;
	xnetblock* Free[XNET_BUFFER_CLASS_COUNT];
	size_t Cached[XNET_BUFFER_CLASS_COUNT];
	xnetbufpoolinfo Info;
};



/* 拥有型网络字节把引用、只读视图和载荷放在同一块内存中。 */
struct xnetbytes {
	xbytesview View;
	volatile int32 References;
	uint8 Data[];
};

/* Enter/leave are short freeze-domain publications, not enclosing locks.
 * Acquire adds a REAL block lease and opens an allocation entry; success
 * leaves the lease in place. Release consumes it at the last pool access. */
bool __xrtNetBufPoolAcquire(xnetbufpool* pPool);
bool __xrtNetBufPoolEnterTerminal(xnetbufpool* pPool);
void __xrtNetBufPoolLeave(xnetbufpool* pPool);
void __xrtNetBufPoolRelease(xnetbufpool* pPool, size_t iCount);
void __xrtNetBufPoolDrop(const void* pData);
typedef bool (*__xrt_net_block_trace)(const xnetblock*, const void*, xrtownershipvisitor, ptr);
bool __xrtNetBufOwnershipWalk(const xnetbuf* pBuffer, __xrt_net_block_trace pNative,
	const void* pOwner, xrtownershipvisitor pVisit, ptr pContext);
bool __xrtNetBufAppendNative(xnetbuf* pBuffer, const void* pData, size_t iSize,
	xnetreleaseproc pRelease, ptr pContext, uint32 iOrigin);
#if defined(XRT_FEATURE_NET_ENGINE)
bool __xrtNetEnginePoolRetain(xnetengine* pEngine);
void __xrtNetEnginePoolRelease(xnetengine* pEngine);
#endif



/* 分配指定长度的拥有型网络字节，并返回仅供初始化阶段使用的可写视图。 */
xnetbytes* __xrtNetBytesAlloc(size_t iSize, xnetwspan* pSpan);



/* 返回拥有块或外部引用块的只读数据起点。 */
static inline cbytes __xrtNetBlockData(const xnetblock* pBlock)
{
	return ((pBlock->Class == XRT_NET_BLOCK_REF) ||
		(pBlock->Class == XRT_NET_BLOCK_FILE)) ?
		pBlock->External : pBlock->Data;
}



/* 返回块当前可读字节数。 */
static inline size_t __xrtNetBlockReadable(const xnetblock* pBlock)
{
	return (pBlock != NULL) && (pBlock->End >= pBlock->Begin) ?
		pBlock->End - pBlock->Begin : 0;
}



/* 在 [iOffset, iLimit) 内找首个连续的 CRLF 对，返回分隔符之后的绝对偏移。 */
static inline size_t __xrtNetBufFindDoubleCrlf(
	const xnetbuf* pBuffer, size_t iOffset, size_t iLimit
)
{
	size_t iPosition = iOffset;
	size_t iPrevious = 0;
	bool bCR = false;

	for ( const xnetblock* pBlock = pBuffer->Head;
		(pBlock != NULL) && (iPosition < iLimit); pBlock = pBlock->Next ) {
		if ( pBlock->Class == XRT_NET_BLOCK_FILE ) {
			break;
		}
		size_t iSize = __xrtNetBlockReadable(pBlock);
		if ( iOffset >= iSize ) {
			iOffset -= iSize;
			continue;
		}
		cbytes pData = __xrtNetBlockData(pBlock) + pBlock->Begin + iOffset;
		iSize -= iOffset;
		iOffset = 0;
		if ( iSize > iLimit - iPosition ) {
			iSize = iLimit - iPosition;
		}
		size_t i = 0;
		while ( i < iSize ) {
			cbytes pLF = (cbytes)memchr(pData + i, '\n', iSize - i);
			if ( pLF == NULL ) {
				break;
			}
			i = (size_t)(pLF - pData);
			if ( i ? pData[i - 1] == '\r' : bCR ) {
				size_t iEnd = iPosition + i + 1;
				if ( iPrevious && (iEnd - iPrevious == 2) ) {
					return iEnd;
				}
				iPrevious = iEnd;
			}
			i++;
		}
		bCR = pData[iSize - 1] == '\r';
		iPosition += iSize;
	}
	return XRT_NPOS;
}



/* 验证缓冲池尺寸类和缓存预算，供拥有缓冲池的上层模块复用。 */
bool __xrtNetBufPoolConfigValid(const xnetbufpoolconfig* pConfig);



/* 追加一个只由 TCP 文件发送路径解释的文件区间节点。 */
bool __xrtNetBufAppendFile(
	xnetbuf* pBuffer,
	ptr pDescriptor,
	size_t iSize,
	xnetreleaseproc pRelease,
	ptr pContext
);



/* 返回队首文件节点的描述符和已发送偏移；队首不是文件时返回 false。 */
bool __xrtNetBufFileFront(
	const xnetbuf* pBuffer,
	ptr* pDescriptor,
	size_t* pOffset,
	size_t* pSize
);



/* 在调用方已经验证两端可变且容量可相加后，无失败地移动全部块。 */
void __xrtNetBufMoveTrusted(xnetbuf* pTarget, xnetbuf* pSource);



/* 清零拥有块中即将消费的前缀，再按普通消费语义释放或推进块。 */
size_t __xrtNetBufConsumeSecure(xnetbuf* pBuffer, size_t iSize);



/* 清零全部拥有块后释放缓冲；外部借用和引用数据不会被修改。 */
void __xrtNetBufClearSecure(xnetbuf* pBuffer);

#endif

#endif
