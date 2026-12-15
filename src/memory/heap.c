#include "../internal/xrt_memory.h"



/* 旧版全局堆使用的尺寸类参数。 */
#define XRT_HEAP_CLASS_STEP		16u
#define XRT_HEAP_CLASS_CUTOFF	1024u
#define XRT_HEAP_CLASS_COUNT		(XRT_HEAP_CLASS_CUTOFF / XRT_HEAP_CLASS_STEP)
#define XRT_HEAP_SPAN_BYTES		4096u
#define XRT_HEAP_SPAN_MIN_BLOCKS	8u
#define XRT_HEAP_SPAN_MAX_BLOCKS	128u
#define XRT_HEAP_CLASS_BACKING	UINT16_MAX
#define XRT_HEAP_CACHE_LIMIT		32u
#if defined(XRT_HEAP_CACHE_BYTES)
	#if XRT_HEAP_CACHE_BYTES < 0
		#error "XRT_HEAP_CACHE_BYTES must be nonnegative"
	#endif
	#define XRT_HEAP_CLASS_LIMIT(c) __xrtHeap.CacheLimit[c]
#else
	#define XRT_HEAP_CLASS_LIMIT(c) XRT_HEAP_CACHE_LIMIT
#endif



/* 空闲块直接把用户区作为单链表节点。 */
typedef struct xrt_heap_free {
	struct xrt_heap_free* Next;
} xrt_heap_free;



/* 一个 span 批量承载同一尺寸类的内存块。 */
typedef struct xrt_heap_span {
	struct xrt_heap_span* Next;
	ptr Allocation;
	uint16 Class;
	uint16 CentralCount;
	uint32 BlockCount;
} xrt_heap_span;



/* 每个尺寸类维护独立中央空闲链，降低锁竞争。 */
typedef struct xrt_heap_class {
	xrt_spinlock Lock;
	xrt_heap_free* Free;
	uint32 FreeCount;
} xrt_heap_class;



/* 每个原生线程缓存少量小块，避免每次操作都竞争中央锁。 */
typedef struct xrt_heap_cache {
	xrt_heap_free* Free[XRT_HEAP_CLASS_COUNT];
	uint16 Count[XRT_HEAP_CLASS_COUNT];
	uint16 Reserved;
} xrt_heap_cache;



/* 全局堆状态不再暴露到公共运行时对象。 */
typedef struct xrt_heap_state {
	#if defined(XRT_HEAP_CACHE_BYTES)
		volatile int32 InitState;
	#endif
	xrt_spinlock SpanLock;
	xrt_heap_span* Spans;
	xrt_heap_class Classes[XRT_HEAP_CLASS_COUNT];
	#if defined(XRT_HEAP_CACHE_BYTES)
		uint8 CacheLimit[XRT_HEAP_CLASS_COUNT];
	#endif
} xrt_heap_state;



static xrt_heap_state __xrtHeap;

#if defined(_WIN32) || defined(_WIN64)
static DWORD __xrtHeapCacheTls = FLS_OUT_OF_INDEXES;
static DWORD __xrtHeapCacheGuardTls = FLS_OUT_OF_INDEXES;
static volatile int32 __xrtHeapCacheTlsState = 0;
static xrt_local_slot __xrtHeapCacheSlot, __xrtHeapCacheGuardSlot;
#else
static pthread_key_t __xrtHeapCacheTls;
static pthread_key_t __xrtHeapCacheGuardTls;
static pthread_once_t __xrtHeapCacheTlsOnce = PTHREAD_ONCE_INIT;
static bool __xrtHeapCacheTlsReady = false;
#endif



/* 前置声明供调试所有权解析在初始化实现之前使用。 */
static void __xrtHeapEnsure(void);

/* The public scope is caller-owned and must be left before its stack frame
 * or thread ends. Budget objects themselves outlive scopes through block refs. */
struct xallocationbudget {
	xrt_spinlock Lock;
	size_t Refs; /* 持有者及作用域。每个活动块由 Info.LiveCount 保活。 */
	xallocationbudgetinfo Info;
};
#if !defined(__TINYC__)
static XRT_THREAD_LOCAL xallocationscope* __xrtBudgetScope;
static xallocationscope* __xrtBudgetTop(void) { return __xrtBudgetScope; }
static bool __xrtBudgetSetTop(xallocationscope* p) { __xrtBudgetScope=p;return true; }
#elif defined(_WIN32) || defined(_WIN64)
static DWORD __xrtBudgetTls=TLS_OUT_OF_INDEXES;
static volatile LONG __xrtBudgetTlsState;
static xrt_local_slot __xrtBudgetSlot;
static xallocationscope* __xrtBudgetTop(void)
{return InterlockedCompareExchange(&__xrtBudgetTlsState,0,0)==2?(xallocationscope*)TlsGetValue(__xrtBudgetTls):NULL;}
static bool __xrtBudgetSetTop(xallocationscope* p)
{
	if(InterlockedCompareExchange(&__xrtBudgetTlsState,1,0)==0){
		__xrtBudgetTls=__xrtLocalSlotAlloc(&__xrtBudgetSlot,NULL,XRT_LOCAL_BORROWED,false);
		InterlockedExchange(&__xrtBudgetTlsState,__xrtBudgetTls==TLS_OUT_OF_INDEXES?3:2);
	}
	while(InterlockedCompareExchange(&__xrtBudgetTlsState,0,0)==1)Sleep(0);
	return InterlockedCompareExchange(&__xrtBudgetTlsState,0,0)==2&&TlsSetValue(__xrtBudgetTls,p);
}
#else
static pthread_key_t __xrtBudgetTls;
static pthread_once_t __xrtBudgetTlsOnce=PTHREAD_ONCE_INIT;
static bool __xrtBudgetTlsReady;
static void __xrtBudgetTlsInit(void) {__xrtBudgetTlsReady=pthread_key_create(&__xrtBudgetTls,NULL)==0;}
static xallocationscope* __xrtBudgetTop(void)
{pthread_once(&__xrtBudgetTlsOnce,__xrtBudgetTlsInit);return __xrtBudgetTlsReady?(xallocationscope*)pthread_getspecific(__xrtBudgetTls):NULL;}
static bool __xrtBudgetSetTop(xallocationscope* p)
{pthread_once(&__xrtBudgetTlsOnce,__xrtBudgetTlsInit);return __xrtBudgetTlsReady&&pthread_setspecific(__xrtBudgetTls,p)==0;}
#endif
static uint64 __xrtBudgetOwner(void)
{
#if defined(_WIN32) || defined(_WIN64)
	return (uint64)GetCurrentThreadId();
#else
	return __xrtNativeThreadId(pthread_self());
#endif
}
/* 只在额度竞争时退避。轮询仅是提示，仍须成功 CAS 才能读写计费状态。 */
#if !defined(__TINYC__)
static void __xrtBudgetWait(xrt_spinlock* pLock)
{
	unsigned delay = 1, rounds = 0;
	do {
		for ( unsigned i = 0; i < delay; ++i ) {
			#if defined(_MSC_VER)
				YieldProcessor();
			#elif defined(__i386__) || defined(__x86_64__)
				__asm__ volatile ("pause");
			#elif defined(__aarch64__)
				__asm__ volatile ("yield");
			#else
				__atomic_signal_fence(__ATOMIC_SEQ_CST);
			#endif
		}
		if ( delay < 16 ) delay *= 2;
		if ( ++rounds == 32 ) {
			#if defined(_WIN32) || defined(_WIN64)
				(void)SwitchToThread();
			#else
				(void)sched_yield();
			#endif
			rounds = 0;
		}
	} while ( __xrtMemoryLoad(&pLock->Value) ||
		__xrtAtomicRefCompareExchange(&pLock->Value, 1, 0) != 0 );
}
#endif

static inline void __xrtBudgetLock(xallocationbudget* p)
{
	#if defined(__TINYC__)
		__xrtSpinLock(&p->Lock);
	#else
		if ( __xrtAtomicRefCompareExchange(&p->Lock.Value, 1, 0) != 0 )
			__xrtBudgetWait(&p->Lock);
	#endif
}

/* 显式引用和块引用沿用原来的合计上限。以下检查均持有额度锁。 */
static bool __xrtBudgetCanRetain(const xallocationbudget* p)
{
	return p->Refs < SIZE_MAX - p->Info.LiveCount;
}

/* 释放锁之后才调用分配器。未计入块的引用和活动块都能独立保活。 */
static void __xrtBudgetUnlockAfterDrop(xallocationbudget* p)
{
	bool destroy = !p->Info.LiveCount && !p->Refs;
	__xrtSpinUnlock(&p->Lock);
	if ( destroy ) {
		__xrtSpinUnit(&p->Lock);
		__xrtBackingFree(p);
	}
}

static void __xrtBudgetDrop(xallocationbudget* p)
{
	if ( !p ) return;
	__xrtBudgetLock(p);
	--p->Refs;
	__xrtBudgetUnlockAfterDrop(p);
}

static bool __xrtBudgetCharge(xallocationbudget* p, size_t bytes)
{
	if ( !p ) return true;
	if ( !bytes ) bytes = 1;
	__xrtBudgetLock(p);
	bool ok = bytes <= p->Info.Limit - p->Info.LiveBytes && __xrtBudgetCanRetain(p);
	if ( ok ) {
		p->Info.LiveBytes += bytes;
		++p->Info.LiveCount;
		if ( p->Info.LiveBytes > p->Info.PeakBytes ) p->Info.PeakBytes = p->Info.LiveBytes;
	} else {
		++p->Info.Rejections;
	}
	__xrtSpinUnlock(&p->Lock);
	if ( !ok ) {
		xallocationscope* scope = __xrtBudgetTop();
		if ( scope ) ++scope->Rejections;
		__xrtErrorSetOutOfMemory();
	}
	return ok;
}

static void __xrtBudgetUncharge(xallocationbudget* p, size_t bytes)
{
	if ( !p ) return;
	if ( !bytes ) bytes = 1;
	__xrtBudgetLock(p);
	p->Info.LiveBytes -= bytes;
	--p->Info.LiveCount;
	__xrtBudgetUnlockAfterDrop(p);
}

XRT_API bool xrtAllocationBudgetCreate(size_t limit,xallocationbudget** out)
{
	if(!out){__xrtErrorSetInvalidArgument();return false;}*out=NULL;
	if(!limit){__xrtErrorSetInvalidArgument();return false;}__xrtHeapEnsure();
	xallocationbudget* p=(xallocationbudget*)__xrtBackingAlloc(sizeof(*p));if(!p){__xrtErrorSetOutOfMemory();return false;}
	memset(p,0,sizeof(*p));__xrtSpinInit(&p->Lock);p->Refs=1;p->Info.Size=sizeof(p->Info);p->Info.Limit=limit;*out=p;return true;
}
XRT_API void xrtAllocationBudgetFree(xallocationbudget* p) {__xrtBudgetDrop(p);}
XRT_API bool xrtAllocationBudgetAddRef(xallocationbudget* p)
{
	if(!p){__xrtErrorSetInvalidArgument();return false;}
	__xrtBudgetLock(p);bool ok=__xrtBudgetCanRetain(p);if(ok)++p->Refs;__xrtSpinUnlock(&p->Lock);
	if(!ok)__xrtErrorSetOutOfMemory();
	return ok;
}
XRT_API bool xrtAllocationBudgetInfo(xallocationbudget* p,xallocationbudgetinfo* out)
{
	if(!p||!out||out->Size!=sizeof(*out)){__xrtErrorSetInvalidArgument();return false;}
	__xrtBudgetLock(p);*out=p->Info;__xrtSpinUnlock(&p->Lock);return true;
}
XRT_API bool xrtAllocationBudgetSetLimit(xallocationbudget* p,size_t limit)
{
	if(!p||!limit){__xrtErrorSetInvalidArgument();return false;}
	__xrtBudgetLock(p);bool ok=limit>=p->Info.LiveBytes;if(ok)p->Info.Limit=limit;__xrtSpinUnlock(&p->Lock);
	if(!ok)__xrtErrorSetInvalidArgument();
	return ok;
}
XRT_API bool xrtAllocationBudgetEnter(xallocationbudget* p,xallocationscope* scope)
{
	if(!p||!scope||scope->Owner||scope->Budget||scope->Previous||scope->Rejections){__xrtErrorSetInvalidArgument();return false;}
	__xrtBudgetLock(p);bool ok=__xrtBudgetCanRetain(p);if(ok)++p->Refs;__xrtSpinUnlock(&p->Lock);
	if(!ok){__xrtErrorSetOutOfMemory();return false;}
	scope->Previous=__xrtBudgetTop();scope->Budget=p;scope->Owner=__xrtBudgetOwner();
	if(!__xrtBudgetSetTop(scope)){memset(scope,0,sizeof(*scope));__xrtBudgetDrop(p);__xrtErrorSetOutOfMemory();return false;}return true;
}
XRT_API bool xrtAllocationBudgetLeave(xallocationscope* scope)
{
	if(!scope||scope!=__xrtBudgetTop()||scope->Owner!=__xrtBudgetOwner()){__xrtErrorSetInvalidArgument();return false;}
	if(!__xrtBudgetSetTop(scope->Previous)){__xrtErrorSetInvalidArgument();return false;}
	xallocationbudget* p=scope->Budget;memset(scope,0,sizeof(*scope));__xrtBudgetDrop(p);return true;
}

#if defined(__TINYC__) && !defined(_WIN32) && !defined(_WIN64)
static pthread_once_t __xrtHeapOnce = PTHREAD_ONCE_INIT;
#endif



/* 将大小向堆对齐单位上取整。 */
static size_t __xrtHeapAlign(size_t iSize)
{
	return (iSize + (XRT_HEAP_ALIGNMENT - 1)) & ~((size_t)XRT_HEAP_ALIGNMENT - 1);
}



/* 在原始分配中计算满足全局堆对齐的地址。 */
static ptr __xrtHeapAlignPointer(ptr pMemory)
{
	uintptr_t iAddress = (uintptr_t)pMemory;

	return (ptr)((iAddress + (XRT_HEAP_ALIGNMENT - 1u)) &
		~((uintptr_t)XRT_HEAP_ALIGNMENT - 1u));
}



/* 返回一个尺寸类包含调试尾边界后的实际用户区容量。 */
static size_t __xrtHeapClassCapacity(uint16 iClass)
{
	return (((size_t)iClass + 1) * XRT_HEAP_CLASS_STEP) + __xrtMemDebugTailSize();
}



/* 返回块头对应的用户地址。 */
static ptr __xrtHeapUser(xrt_heap_header* pHeader)
{
	return (ptr)((unsigned char*)pHeader + __xrtHeapHeaderSize());
}



/* 返回用户地址前的块头。 */
static xrt_heap_header* __xrtHeapHeader(ptr pMemory)
{
	return (xrt_heap_header*)((unsigned char*)pMemory - __xrtHeapHeaderSize());
}



#if defined(XRT_FEATURE_MEMORY_DEBUG)
/* 在已分配 span 中安全解析一个精确的池化块地址。 */
static bool __xrtHeapFindPooledHeader(ptr pMemory, xrt_heap_header** ppHeader)
{
	uintptr_t iAddress = (uintptr_t)pMemory;
	xrt_heap_span* pSpan;
	bool bFound = false;

	__xrtHeapEnsure();
	__xrtSpinLock(&__xrtHeap.SpanLock);
	pSpan = __xrtHeap.Spans;
	while ( pSpan != NULL ) {
		size_t iPayload = __xrtHeapClassCapacity(pSpan->Class);
		size_t iStride = __xrtHeapAlign(__xrtHeapHeaderSize() + iPayload);
		uintptr_t iFirst = (uintptr_t)((unsigned char*)pSpan + __xrtHeapAlign(sizeof(xrt_heap_span)) +
			__xrtHeapHeaderSize());
		uintptr_t iEnd = iFirst + ((uintptr_t)iStride * pSpan->BlockCount);

		if ( (iAddress >= iFirst) && (iAddress < iEnd) && (((iAddress - iFirst) % iStride) == 0) ) {
			*ppHeader = (xrt_heap_header*)(iAddress - __xrtHeapHeaderSize());
			bFound = true;
			break;
		}
		pSpan = pSpan->Next;
	}
	__xrtSpinUnlock(&__xrtHeap.SpanLock);
	return bFound;
}



/* 不读取未知地址，先从调试登记和 span 边界解析块头。 */
static xrt_heap_header* __xrtHeapResolveHeader(ptr pMemory)
{
	xrt_heap_header* pHeader = NULL;

	if ( __xrtMemDebugFindHeader(pMemory, &pHeader) ) {
		return pHeader;
	}
	if ( __xrtHeapFindPooledHeader(pMemory, &pHeader) ) {
		return pHeader;
	}

	return NULL;
}
#endif



/* 验证块头归属和尺寸类边界。 */
static bool __xrtHeapHeaderValid(const xrt_heap_header* pHeader)
{
	if ( (pHeader == NULL) || (pHeader->Magic != XRT_HEAP_MAGIC) ) {
		return false;
	}
	if ( pHeader->Flags == XRT_HEAP_FLAG_POOLED ) {
		return pHeader->Class < XRT_HEAP_CLASS_COUNT;
	}
	if ( pHeader->Flags == XRT_HEAP_FLAG_BACKING ) {
		return pHeader->Class == XRT_HEAP_CLASS_BACKING;
	}

	return false;
}



/* 写入一个正在使用的块头。 */
static void __xrtHeapWriteHeader(xrt_heap_header* pHeader, uint16 iClass, uint16 iFlags, size_t iSize)
{
	pHeader->Magic = XRT_HEAP_MAGIC;
	pHeader->Class = iClass;
	pHeader->Flags = iFlags;
	pHeader->Size = iSize;
	#if defined(XRT_FEATURE_MEMORY_DEBUG)
		pHeader->Allocation = NULL;
	#endif
	pHeader->Budget = NULL;
	#if defined(XRT_FEATURE_MEMORY_DEBUG)
		pHeader->DebugPrev = NULL;
		pHeader->DebugNext = NULL;
		pHeader->AllocFile = NULL;
		pHeader->FreeFile = NULL;
		pHeader->AllocLine = 0;
		pHeader->FreeLine = 0;
		pHeader->DebugState = 0;
	#endif
}



#if defined(XRT_HEAP_CACHE_BYTES) || (defined(__TINYC__) && !defined(_WIN32) && !defined(_WIN64))
/* 缓存预算需要计算槽数，TinyCC POSIX 的锁需要构造 pthread mutex。 */
static void __xrtHeapInit(void)
{
	for ( uint32 i = 0; i < XRT_HEAP_CLASS_COUNT; i++ ) {
		__xrtSpinInit(&__xrtHeap.Classes[i].Lock);
		#if defined(XRT_HEAP_CACHE_BYTES)
			/* 静态平分上限，无需在每次分配或跨线程释放时维护字节计数。 */
			size_t stride = __xrtHeapAlign(__xrtHeapHeaderSize() + __xrtHeapClassCapacity((uint16)i));
			uint64 slots = (uint64)XRT_HEAP_CACHE_BYTES / XRT_HEAP_CLASS_COUNT / stride;
			__xrtHeap.CacheLimit[i] = (uint8)(slots < XRT_HEAP_CACHE_LIMIT ? slots : XRT_HEAP_CACHE_LIMIT);
		#endif
	}
	__xrtSpinInit(&__xrtHeap.SpanLock);
}



/* 线程安全地完成全局堆惰性初始化。 */
static void __xrtHeapEnsure(void)
{
	#if defined(__TINYC__) && !defined(_WIN32) && !defined(_WIN64)
		(void)pthread_once(&__xrtHeapOnce, __xrtHeapInit);
	#else
		if ( __xrtMemoryInitBegin(&__xrtHeap.InitState) == 0 ) {
			__xrtHeapInit();
			__xrtMemoryPublish(&__xrtHeap.InitState, 2);
		}
	#endif
}
#else
/* 默认静态堆的短锁以零为未锁定状态，其他字段同样从零开始。 */
static inline void __xrtHeapEnsure(void) {}
#endif



/* 返回请求大小对应的尺寸类。 */
static uint16 __xrtHeapClass(size_t iSize)
{
	if ( iSize == 0 ) {
		iSize = 1;
	}
	if ( iSize > XRT_HEAP_CLASS_CUTOFF ) {
		return XRT_HEAP_CLASS_BACKING;
	}

	return (uint16)((iSize - 1u) / XRT_HEAP_CLASS_STEP);
}



/* 将一组空闲块压入尺寸类中央链表。 */
static void __xrtHeapPush(uint16 iClass, xrt_heap_free* pHead, xrt_heap_free* pTail, uint32 iCount)
{
	xrt_heap_class* pClass = &__xrtHeap.Classes[iClass];

	__xrtSpinLock(&pClass->Lock);
	pTail->Next = pClass->Free;
	pClass->Free = pHead;
	pClass->FreeCount += iCount;
	__xrtSpinUnlock(&pClass->Lock);
}



/* 从尺寸类中央链表弹出一个空闲块。 */
static xrt_heap_free* __xrtHeapPop(uint16 iClass)
{
	xrt_heap_class* pClass = &__xrtHeap.Classes[iClass];
	xrt_heap_free* pNode;

	__xrtSpinLock(&pClass->Lock);
	pNode = pClass->Free;
	if ( pNode != NULL ) {
		pClass->Free = pNode->Next;
		pClass->FreeCount--;
	}
	__xrtSpinUnlock(&pClass->Lock);

	return pNode;
}



/* 从一个尺寸类批量取得空闲块，减少中央锁获取次数。 */
static xrt_heap_free* __xrtHeapPopBatch(uint16 iClass, uint32 iLimit, uint32* pCount)
{
	xrt_heap_class* pClass = &__xrtHeap.Classes[iClass];
	xrt_heap_free* pHead;
	xrt_heap_free* pTail;
	xrt_heap_free* pNext;
	uint32 iCount = 0;

	__xrtSpinLock(&pClass->Lock);
	pHead = pClass->Free;
	pTail = NULL;
	pNext = pHead;
	while ( (pNext != NULL) && (iCount < iLimit) ) {
		pTail = pNext;
		pNext = pNext->Next;
		iCount++;
	}
	if ( pTail != NULL ) {
		pTail->Next = NULL;
		pClass->Free = pNext;
		pClass->FreeCount -= iCount;
	}
	__xrtSpinUnlock(&pClass->Lock);

	*pCount = iCount;
	return pHead;
}



/* 将一个线程缓存中的指定尺寸类批量归还中央链。 */
static void __xrtHeapCacheDrain(
	xrt_heap_cache* pCache,
	uint16 iClass,
	uint16 iKeep
)
{
	xrt_heap_free* pHead;
	xrt_heap_free* pTail;
	uint32 iCount;

	if ( pCache->Count[iClass] <= iKeep ) {
		return;
	}
	pHead = pCache->Free[iClass];
	pTail = pHead;
	iCount = (uint32)pCache->Count[iClass] - iKeep;
	for ( uint32 i = 1; i < iCount; i++ ) {
		pTail = pTail->Next;
	}
	pCache->Free[iClass] = pTail->Next;
	pTail->Next = NULL;
	pCache->Count[iClass] = iKeep;
	__xrtHeapPush(iClass, pHead, pTail, iCount);
}



/* 在线程退出时归还全部小块并释放缓存元数据。 */
static void __xrtHeapCacheRelease(xrt_heap_cache* pCache)
{
	if ( pCache == NULL ) {
		return;
	}
	for ( uint16 i = 0; i < XRT_HEAP_CLASS_COUNT; i++ ) {
		__xrtHeapCacheDrain(pCache, i, 0);
	}
	__xrtBackingFree(pCache);
}



#if defined(_WIN32) || defined(_WIN64)

/* Windows 在线程退出时禁用缓存重建并归还全部小块。 */
static VOID WINAPI __xrtHeapCacheDestroy(PVOID pValue)
{
	(void)FlsSetValue(__xrtHeapCacheGuardTls, (ptr)(uintptr_t)1);
	__xrtHeapCacheRelease((xrt_heap_cache*)pValue);
}



/* 初始化缓存槽与无析构的退出保护槽。 */
static bool __xrtHeapCacheTlsEnsure(void)
{
	int32 iState = __xrtMemoryInitBegin(&__xrtHeapCacheTlsState);

	if ( iState == 0 ) {
		__xrtHeapCacheTls = __xrtLocalSlotAlloc(&__xrtHeapCacheSlot,
			__xrtHeapCacheDestroy, XRT_LOCAL_HEAP, true);
		__xrtHeapCacheGuardTls = __xrtLocalSlotAlloc(&__xrtHeapCacheGuardSlot,
			NULL, XRT_LOCAL_BORROWED, true);
		if ( (__xrtHeapCacheTls == FLS_OUT_OF_INDEXES) ||
			 (__xrtHeapCacheGuardTls == FLS_OUT_OF_INDEXES) ) {
			if ( __xrtHeapCacheTls != FLS_OUT_OF_INDEXES ) {
				(void)__xrtLocalSlotFree(&__xrtHeapCacheSlot);
			}
			if ( __xrtHeapCacheGuardTls != FLS_OUT_OF_INDEXES ) {
				(void)__xrtLocalSlotFree(&__xrtHeapCacheGuardSlot);
			}
			__xrtHeapCacheTls = FLS_OUT_OF_INDEXES;
			__xrtHeapCacheGuardTls = FLS_OUT_OF_INDEXES;
			__xrtMemoryPublish(&__xrtHeapCacheTlsState, 3);
			return false;
		}
		__xrtMemoryPublish(&__xrtHeapCacheTlsState, 2);
		return true;
	}
	return iState == 2;
}

#else

/* POSIX 在线程退出时禁用缓存重建并归还全部小块。 */
static void __xrtHeapCacheDestroy(ptr pValue)
{
	(void)pthread_setspecific(__xrtHeapCacheGuardTls, (ptr)(uintptr_t)1);
	__xrtHeapCacheRelease((xrt_heap_cache*)pValue);
}



/* 初始化缓存槽与无析构的退出保护槽。 */
static void __xrtHeapCacheTlsInit(void)
{
	if ( pthread_key_create(&__xrtHeapCacheTls, __xrtHeapCacheDestroy) != 0 ) {
		return;
	}
	if ( pthread_key_create(&__xrtHeapCacheGuardTls, NULL) != 0 ) {
		(void)pthread_key_delete(__xrtHeapCacheTls);
		return;
	}
	__xrtHeapCacheTlsReady = true;
}



/* 确保 POSIX 缓存槽只初始化一次。 */
static bool __xrtHeapCacheTlsEnsure(void)
{
	(void)pthread_once(&__xrtHeapCacheTlsOnce, __xrtHeapCacheTlsInit);
	return __xrtHeapCacheTlsReady;
}

#endif



/* 返回当前线程的惰性缓存，系统资源不足时安静退回中央链。 */
static xrt_heap_cache* __xrtHeapCacheGet(bool bCreate)
{
	xrt_heap_cache* pCache;

	if ( !__xrtHeapCacheTlsEnsure() ) {
		return NULL;
	}
	#if defined(_WIN32) || defined(_WIN64)
		if ( FlsGetValue(__xrtHeapCacheGuardTls) != NULL ) {
			return NULL;
		}
		pCache = (xrt_heap_cache*)FlsGetValue(__xrtHeapCacheTls);
	#else
		if ( pthread_getspecific(__xrtHeapCacheGuardTls) != NULL ) {
			return NULL;
		}
		pCache = (xrt_heap_cache*)pthread_getspecific(__xrtHeapCacheTls);
	#endif
	if ( pCache != NULL || !bCreate ) {
		return pCache;
	}

	pCache = (xrt_heap_cache*)__xrtBackingAlloc(sizeof(xrt_heap_cache));
	if ( pCache == NULL ) {
		return NULL;
	}
	memset(pCache, 0, sizeof(xrt_heap_cache));
	#if defined(_WIN32) || defined(_WIN64)
		if ( !FlsSetValue(__xrtHeapCacheTls, pCache) ) {
			__xrtBackingFree(pCache);
			return NULL;
		}
	#else
		if ( pthread_setspecific(__xrtHeapCacheTls, pCache) != 0 ) {
			__xrtBackingFree(pCache);
			return NULL;
		}
	#endif

	return pCache;
}


/* SpanLock 串行化扫描和发布。每次只锁一个尺寸类，仅访问中央链上的槽。
 * 只要有槽仍在使用、转移中或在其他线程的缓存中，整段就不会被摘除。 */
XRT_API size_t xrtHeapTrim(void)
{
#if defined(XRT_FEATURE_MEMORY_DEBUG)
	/* 调试隔离区和指针归属检查需要保留 span。 */
	return 0;
#else
	size_t count = 0;
	xrt_heap_cache* cache = NULL;
	xrt_heap_span* retired = NULL;
	xrt_heap_span** link;

	__xrtHeapEnsure();
	cache = __xrtHeapCacheGet(false);
	if ( cache ) {
		for ( uint16 i = 0; i < XRT_HEAP_CLASS_COUNT; ++i ) __xrtHeapCacheDrain(cache, i, 0);
	}
	__xrtSpinLock(&__xrtHeap.SpanLock);
	for ( uint16 i = 0; i < XRT_HEAP_CLASS_COUNT; ++i ) {
		xrt_heap_class* c = &__xrtHeap.Classes[i];
		bool complete = false;
		__xrtSpinLock(&c->Lock);
		for ( xrt_heap_free* node = c->Free; node; node = node->Next ) {
			xrt_heap_span* span = (xrt_heap_span*)__xrtHeapHeader(node)->Allocation;
			if ( ++span->CentralCount == span->BlockCount ) complete = true;
		}
		/* 没有整段可摘除时，省去锁内的第二遍扫描。 */
		if ( complete ) {
			xrt_heap_free** slot = &c->Free;
			while ( *slot ) {
				xrt_heap_span* span = (xrt_heap_span*)__xrtHeapHeader(*slot)->Allocation;
				if ( span->CentralCount == span->BlockCount ) {
					*slot = (*slot)->Next;
					--c->FreeCount;
				} else {
					slot = &(*slot)->Next;
				}
			}
		}
		__xrtSpinUnlock(&c->Lock);
	}
	link = &__xrtHeap.Spans;
	while ( *link ) {
		xrt_heap_span* span = *link;
		if ( span->CentralCount == span->BlockCount ) {
			*link = span->Next;
			span->Next = retired;
			retired = span;
		} else {
			span->CentralCount = 0;
			link = &span->Next;
		}
	}
	__xrtSpinUnlock(&__xrtHeap.SpanLock);
	/* 自定义分配器回调必须在锁外运行。 */
	while ( retired ) {
		xrt_heap_span* next = retired->Next;
		__xrtBackingFree(retired->Allocation);
		retired = next;
		++count;
	}
	return count;
#endif
}



/* 优先从线程缓存取得小块，空缓存按批从中央链补给。 */
static xrt_heap_free* __xrtHeapTake(uint16 iClass)
{
	uint32 limit = XRT_HEAP_CLASS_LIMIT(iClass);
	xrt_heap_cache* pCache = limit ? __xrtHeapCacheGet(true) : NULL;
	xrt_heap_free* pNode;

	if ( pCache == NULL ) {
		return __xrtHeapPop(iClass);
	}
	if ( pCache->Free[iClass] == NULL ) {
		uint32 iCount = 0;

		pCache->Free[iClass] = __xrtHeapPopBatch(
			iClass,
			(limit + 1u) / 2u,
			&iCount
		);
		pCache->Count[iClass] = (uint16)iCount;
	}
	pNode = pCache->Free[iClass];
	if ( pNode != NULL ) {
		pCache->Free[iClass] = pNode->Next;
		pCache->Count[iClass]--;
		pNode->Next = NULL;
	}

	return pNode;
}



/* 将小块放回线程缓存，超过上限时批量归还一半。 */
static void __xrtHeapReturn(uint16 iClass, xrt_heap_free* pNode)
{
	uint32 limit = XRT_HEAP_CLASS_LIMIT(iClass);
	xrt_heap_cache* pCache = limit ? __xrtHeapCacheGet(true) : NULL;

	if ( pCache == NULL ) {
		pNode->Next = NULL;
		__xrtHeapPush(iClass, pNode, pNode, 1);
		return;
	}
	pNode->Next = pCache->Free[iClass];
	pCache->Free[iClass] = pNode;
	pCache->Count[iClass]++;
	if ( pCache->Count[iClass] > limit ) {
		__xrtHeapCacheDrain(
			pCache,
			iClass,
			(uint16)(limit / 2u)
		);
	}
}



/* 为一个尺寸类分配并切分新的 span，为创建者保留一个块。 */
static xrt_heap_free* __xrtHeapAllocSpan(uint16 iClass)
{
	size_t iPayload = __xrtHeapClassCapacity(iClass);
	size_t iStride = __xrtHeapAlign(__xrtHeapHeaderSize() + iPayload);
	uint32 iBlockCount = (uint32)(XRT_HEAP_SPAN_BYTES / iStride);
	size_t iSpanHeader = __xrtHeapAlign(sizeof(xrt_heap_span));
	size_t iBytes;
	ptr pAllocation;
	xrt_heap_span* pSpan;
	xrt_heap_free* pHead = NULL;
	xrt_heap_free* pTail = NULL;
	unsigned char* pCursor;

	if ( iBlockCount < XRT_HEAP_SPAN_MIN_BLOCKS ) {
		iBlockCount = XRT_HEAP_SPAN_MIN_BLOCKS;
	}
	if ( iBlockCount > XRT_HEAP_SPAN_MAX_BLOCKS ) {
		iBlockCount = XRT_HEAP_SPAN_MAX_BLOCKS;
	}
	if ( iStride > ((SIZE_MAX - iSpanHeader) / iBlockCount) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	iBytes = iSpanHeader + (iStride * iBlockCount);
	if ( iBytes > (SIZE_MAX - (XRT_HEAP_ALIGNMENT - 1u)) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	pAllocation = __xrtBackingAlloc(iBytes + (XRT_HEAP_ALIGNMENT - 1u));
	if ( pAllocation == NULL ) {
		__xrtErrorSetOutOfMemory();
		return NULL;
	}
	if ( (uintptr_t)pAllocation > (UINTPTR_MAX - (XRT_HEAP_ALIGNMENT - 1u)) ) {
		__xrtBackingFree(pAllocation);
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	pSpan = (xrt_heap_span*)__xrtHeapAlignPointer(pAllocation);

	pSpan->Allocation = pAllocation;
	pSpan->Class = iClass;
	pSpan->CentralCount = 0;
	pSpan->BlockCount = iBlockCount;
	pCursor = (unsigned char*)pSpan + iSpanHeader;
	for ( uint32 i = 0; i < iBlockCount; i++ ) {
		xrt_heap_header* pHeader = (xrt_heap_header*)pCursor;
		xrt_heap_free* pNode;

		__xrtHeapWriteHeader(pHeader, iClass, XRT_HEAP_FLAG_POOLED, iPayload);
		#if !defined(XRT_FEATURE_MEMORY_DEBUG)
			/* 池化块复用此字段，重新分配时保留。独立块仍存底层地址。 */
			pHeader->Allocation = pSpan;
		#endif
		pNode = (xrt_heap_free*)__xrtHeapUser(pHeader);
		pNode->Next = NULL;
		if ( pHead == NULL ) {
			pHead = pNode;
		} else {
			pTail->Next = pNode;
		}
		pTail = pNode;
		pCursor += iStride;
	}

	__xrtSpinLock(&__xrtHeap.SpanLock);
	pSpan->Next = __xrtHeap.Spans;
	__xrtHeap.Spans = pSpan;
	__xrtSpinUnlock(&__xrtHeap.SpanLock);

	/* 创建者直接取得第一个块，避免发布后被其他线程整批抢空。 */
	{
		xrt_heap_free* pReserved = pHead;

		pHead = pReserved->Next;
		pReserved->Next = NULL;
		__xrtHeapPush(iClass, pHead, pTail, iBlockCount - 1u);
		return pReserved;
	}
}



/* 从池化尺寸类分配内存。 */
static ptr __xrtHeapAllocPooled(uint16 iClass, size_t iSize, bool bZero, cstr sFile, uint32 iLine)
{
	xrt_heap_free* pNode = __xrtHeapTake(iClass);
	xrt_heap_header* pHeader;
	size_t iCapacity = __xrtHeapClassCapacity(iClass);

	if ( pNode == NULL ) {
		pNode = __xrtHeapAllocSpan(iClass);
		if ( pNode == NULL ) {
			return NULL;
		}
	}

	pHeader = __xrtHeapHeader(pNode);
	__xrtMemDebugReuse(pHeader, pNode, iCapacity, sFile, iLine);
	__xrtHeapWriteHeader(pHeader, iClass, XRT_HEAP_FLAG_POOLED, iSize);
	if ( bZero ) {
		memset(pNode, 0, iCapacity);
	#if defined(XRT_FEATURE_MEMORY_DEBUG)
	} else {
		memset(pNode, 0xCD, iCapacity);
	#endif
	}
	__xrtMemDebugAlloc(pHeader, pNode, iCapacity, sFile, iLine);
	__xrtMemStatsBlockAlloc(iSize, iClass, true);

	return pNode;
}



/* 直接通过底层分配器申请大块内存。 */
static ptr __xrtHeapAllocBacking(size_t iSize, bool bZero, cstr sFile, uint32 iLine)
{
	size_t iPayload = iSize != 0 ? iSize : 1;
	size_t iHeaderSize = __xrtHeapHeaderSize();
	size_t iBytes;
	xrt_heap_header* pHeader;
	ptr pAllocation;
	ptr pMemory;

	if ( iPayload > (SIZE_MAX - __xrtMemDebugTailSize()) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	iPayload += __xrtMemDebugTailSize();
	if ( iPayload > (SIZE_MAX - iHeaderSize) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	iBytes = iHeaderSize + iPayload;
	if ( iBytes > (SIZE_MAX - (XRT_HEAP_ALIGNMENT - 1u)) ) {
		__xrtErrorSetSizeOverflow();
		return NULL;
	}
	pAllocation = __xrtBackingAlloc(iBytes + (XRT_HEAP_ALIGNMENT - 1u));
	if ( pAllocation == NULL ) {
		__xrtErrorSetOutOfMemory();
		return NULL;
	}
	if (
		(uintptr_t)pAllocation >
		(UINTPTR_MAX - iHeaderSize - (XRT_HEAP_ALIGNMENT - 1u))
	) {
		__xrtBackingFree(pAllocation);
		__xrtErrorSetSizeOverflow();
		return NULL;
	}

	pMemory = __xrtHeapAlignPointer((unsigned char*)pAllocation + iHeaderSize);
	pHeader = __xrtHeapHeader(pMemory);
	__xrtHeapWriteHeader(pHeader, XRT_HEAP_CLASS_BACKING, XRT_HEAP_FLAG_BACKING, iSize);
	pHeader->Allocation = pAllocation;
	if ( bZero ) {
		memset(pMemory, 0, iPayload);
	#if defined(XRT_FEATURE_MEMORY_DEBUG)
	} else {
		memset(pMemory, 0xCD, iPayload);
	#endif
	}
	__xrtMemDebugAlloc(pHeader, pMemory, iPayload, sFile, iLine);
	__xrtMemStatsBlockAlloc(iSize, XRT_HEAP_CLASS_BACKING, false);

	return pMemory;
}



/* 执行公共分配和清零的共同路径。 */
static ptr __xrtHeapAllocCharged(size_t iSize, bool bZero, cstr sFile, uint32 iLine,xallocationbudget* pBudget)
{
	uint16 iClass;
	if(!__xrtBudgetCharge(pBudget,iSize))return NULL;
	__xrtHeapEnsure();
	iClass = __xrtHeapClass(iSize);
	ptr pMemory;
	if ( iClass == XRT_HEAP_CLASS_BACKING ) {
		pMemory=__xrtHeapAllocBacking(iSize, bZero, sFile, iLine);
	}else{
		pMemory=__xrtHeapAllocPooled(iClass, iSize, bZero, sFile, iLine);
	}
	if(pMemory)__xrtHeapHeader(pMemory)->Budget=pBudget;else __xrtBudgetUncharge(pBudget,iSize);
	return pMemory;
}
static ptr __xrtHeapAlloc(size_t iSize, bool bZero, cstr sFile, uint32 iLine)
{xallocationscope* scope=__xrtBudgetTop();return __xrtHeapAllocCharged(iSize,bZero,sFile,iLine,scope?scope->Budget:NULL);}



/* 分配至少一个字节的内存。 */
XRT_API ptr (xrtMalloc)(size_t iSize)
{
	__xrtMemStatsRecord(XRT_MEM_STATS_OP_MALLOC, iSize);
	if ( __xrtMemDebugShouldFailAlloc() ) {
		return NULL;
	}
	return __xrtHeapAlloc(iSize, false, NULL, 0);
}



/* 分配并清零内存，乘法溢出时失败。 */
XRT_API ptr (xrtCalloc)(size_t iCount, size_t iSize)
{
	if ( (iCount != 0) && (iSize > (SIZE_MAX / iCount)) ) {
		__xrtMemStatsRecord(XRT_MEM_STATS_OP_CALLOC, SIZE_MAX);
		__xrtErrorSetSizeOverflow();
		return NULL;
	}

	__xrtMemStatsRecord(XRT_MEM_STATS_OP_CALLOC, iCount * iSize);
	if ( __xrtMemDebugShouldFailAlloc() ) {
		return NULL;
	}
	return __xrtHeapAlloc(iCount * iSize, true, NULL, 0);
}



/* 释放内存的共同实现。 */
static bool __xrtHeapFree(ptr pMemory, cstr sFile, uint32 iLine)
{
	xrt_heap_header* pHeader;

	if ( pMemory == NULL ) {
		return true;
	}
	#if defined(XRT_FEATURE_MEMORY_DEBUG)
		pHeader = __xrtHeapResolveHeader(pMemory);
	#else
		pHeader = __xrtHeapHeader(pMemory);
	#endif
	if ( !__xrtHeapHeaderValid(pHeader) ) {
		__xrtMemDebugInvalidFree(pMemory, sFile, iLine);
		__xrtErrorSetInvalidArgument();
		return false;
	}

	if ( (pHeader->Flags & XRT_HEAP_FLAG_POOLED) != 0 ) {
		xrt_heap_free* pNode = (xrt_heap_free*)pMemory;
		size_t iSize = pHeader->Size;
		uint16 iClass = pHeader->Class;
		size_t iCapacity = __xrtHeapClassCapacity(iClass);
		xallocationbudget* pBudget=pHeader->Budget;
		int iDisposition = __xrtMemDebugFree(pHeader, pMemory, iCapacity, sFile, iLine);

		if ( iDisposition == XRT_MEMDEBUG_FREE_INVALID ) {
			return false;
		}
		__xrtMemStatsBlockFree(iSize, iClass, true);
		if ( iDisposition == XRT_MEMDEBUG_FREE_CONSUMED ) {
			__xrtBudgetUncharge(pBudget,iSize);
			return true;
		}

		#if !defined(XRT_FEATURE_MEMORY_DEBUG)
			pHeader->Magic = 0;
		#endif
		__xrtHeapReturn(iClass, pNode);
		__xrtBudgetUncharge(pBudget,iSize);
		return true;
	}
	if ( (pHeader->Flags & XRT_HEAP_FLAG_BACKING) != 0 ) {
		size_t iSize = pHeader->Size;
		uint16 iClass = pHeader->Class;
		ptr pAllocation = pHeader->Allocation;
		xallocationbudget* pBudget=pHeader->Budget;
		size_t iCapacity = (iSize != 0 ? iSize : 1) + __xrtMemDebugTailSize();
		int iDisposition = __xrtMemDebugFree(pHeader, pMemory, iCapacity, sFile, iLine);

		if ( iDisposition == XRT_MEMDEBUG_FREE_INVALID ) {
			return false;
		}
		__xrtMemStatsBlockFree(iSize, iClass, false);
		if ( iDisposition == XRT_MEMDEBUG_FREE_CONSUMED ) {
			__xrtBudgetUncharge(pBudget,iSize);
			return true;
		}
		pHeader->Magic = 0;
		__xrtBackingFree(pAllocation);
		__xrtBudgetUncharge(pBudget,iSize);
		return true;
	}

	__xrtErrorSetInvalidArgument();
	return false;
}



/* 释放内存，允许传入空指针。 */
XRT_API void (xrtFree)(ptr pMemory)
{
	__xrtMemStatsRecord(XRT_MEM_STATS_OP_FREE, 0);
	(void)__xrtHeapFree(pMemory, NULL, 0);
}



/* 调整内存大小的共同实现。 */
static ptr __xrtHeapRealloc(ptr pMemory, size_t iSize, cstr sFile, uint32 iLine)
{
	xrt_heap_header* pHeader;
	uint16 iNewClass;
	ptr pNewMemory;
	size_t iCopySize;

	if ( pMemory == NULL ) {
		if ( __xrtMemDebugShouldFailAlloc() ) {
			return NULL;
		}
		return __xrtHeapAlloc(iSize, false, sFile, iLine);
	}
	if ( iSize == 0 ) {
		__xrtHeapFree(pMemory, sFile, iLine);
		return NULL;
	}

	#if defined(XRT_FEATURE_MEMORY_DEBUG)
		pHeader = __xrtHeapResolveHeader(pMemory);
	#else
		pHeader = __xrtHeapHeader(pMemory);
	#endif
	if ( !__xrtHeapHeaderValid(pHeader) ) {
		__xrtMemDebugInvalidFree(pMemory, sFile, iLine);
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( !__xrtMemDebugCheck(pHeader, pMemory, sFile, iLine) ) {
		return NULL;
	}
	if ( __xrtMemDebugShouldFailAlloc() ) {
		return NULL;
	}
	xallocationscope* scope=__xrtBudgetTop();
	xallocationbudget* pBudget=pHeader->Budget?pHeader->Budget:scope?scope->Budget:NULL;
	if(pBudget){
		pNewMemory=__xrtHeapAllocCharged(iSize,false,sFile,iLine,pBudget);if(!pNewMemory)return NULL;
		iCopySize=pHeader->Size<iSize?pHeader->Size:iSize;if(iCopySize)memcpy(pNewMemory,pMemory,iCopySize);
		__xrtHeapFree(pMemory,sFile,iLine);__xrtMemDebugRealloc(pNewMemory,iSize,sFile,iLine);return pNewMemory;
	}
	iNewClass = __xrtHeapClass(iSize);
	if ( ((pHeader->Flags & XRT_HEAP_FLAG_POOLED) != 0) && (pHeader->Class == iNewClass) ) {
		size_t iOldSize = pHeader->Size;

		pHeader->Size = iSize;
		__xrtMemDebugResize(pHeader, pMemory, iOldSize, sFile, iLine);
		return pMemory;
	}
	#if !defined(XRT_FEATURE_MEMORY_DEBUG)
	if ( ((pHeader->Flags & XRT_HEAP_FLAG_BACKING) != 0) &&
		 (iNewClass == XRT_HEAP_CLASS_BACKING) ) {
		size_t iHeaderSize = __xrtHeapHeaderSize();
		size_t iBytes;
		size_t iOldSize = pHeader->Size;
		size_t iOldOffset;
		size_t iMoveSize;
		ptr pAllocation = pHeader->Allocation;
		ptr pNewAllocation;
		ptr pNewUser;

		if ( iSize > (SIZE_MAX - iHeaderSize) ) {
			__xrtErrorSetSizeOverflow();
			return NULL;
		}
		iBytes = iHeaderSize + iSize;
		if ( iBytes > (SIZE_MAX - (XRT_HEAP_ALIGNMENT - 1u)) ) {
			__xrtErrorSetSizeOverflow();
			return NULL;
		}
		iOldOffset = (size_t)((unsigned char*)pMemory - (unsigned char*)pAllocation);
		pNewAllocation = __xrtBackingRealloc(
			pAllocation,
			iBytes + (XRT_HEAP_ALIGNMENT - 1u)
		);
		if ( pNewAllocation == NULL ) {
			__xrtErrorSetOutOfMemory();
			return NULL;
		}

		/* 原始地址变化时，对齐偏移可能变化，先校正有效数据。 */
		pNewUser = __xrtHeapAlignPointer((unsigned char*)pNewAllocation + iHeaderSize);
		iMoveSize = iOldSize < iSize ? iOldSize : iSize;
		if ( iMoveSize != 0 ) {
			memmove(
				pNewUser,
				(unsigned char*)pNewAllocation + iOldOffset,
				iMoveSize
			);
		}
		pHeader = __xrtHeapHeader(pNewUser);
		__xrtHeapWriteHeader(pHeader, XRT_HEAP_CLASS_BACKING, XRT_HEAP_FLAG_BACKING, iSize);
		pHeader->Allocation = pNewAllocation;
		return pNewUser;
	}
	#endif

	pNewMemory = __xrtHeapAlloc(iSize, false, sFile, iLine);
	if ( pNewMemory == NULL ) {
		return NULL;
	}
	iCopySize = pHeader->Size < iSize ? pHeader->Size : iSize;
	if ( iCopySize != 0 ) {
		memcpy(pNewMemory, pMemory, iCopySize);
	}
	__xrtHeapFree(pMemory, sFile, iLine);
	__xrtMemDebugRealloc(pNewMemory, iSize, sFile, iLine);
	return pNewMemory;
}



/* 调整内存大小，大小为零时释放并返回空指针。 */
XRT_API ptr (xrtRealloc)(ptr pMemory, size_t iSize)
{
	__xrtMemStatsRecord(XRT_MEM_STATS_OP_REALLOC, iSize);
	return __xrtHeapRealloc(pMemory, iSize, NULL, 0);
}



/* 复制一段二进制内存的共同实现。 */
static ptr __xrtHeapMemDup(const void* pData, size_t iSize, cstr sFile, uint32 iLine)
{
	ptr pCopy;

	if ( (pData == NULL) && (iSize != 0) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( __xrtMemDebugShouldFailAlloc() ) {
		return NULL;
	}
	pCopy = __xrtHeapAlloc(iSize, false, sFile, iLine);
	if ( (pCopy != NULL) && (iSize != 0) ) {
		memcpy(pCopy, pData, iSize);
	}

	return pCopy;
}



/* 复制一段二进制内存。 */
XRT_API ptr (xrtMemDup)(const void* pData, size_t iSize)
{
	__xrtMemStatsRecord(XRT_MEM_STATS_OP_MEMDUP, iSize);
	return __xrtHeapMemDup(pData, iSize, NULL, 0);
}



/* 通过 volatile 写入清除敏感内存，避免普通 memset 被死存储优化删除。 */
XRT_API void xrtSecureZero(ptr pData, size_t iSize)
{
	volatile uint8* pWrite = (volatile uint8*)pData;

	if ( iSize == 0 ) {
		return;
	}
	if ( pWrite == NULL ) {
		__xrtErrorSetInvalidArgument();
		return;
	}
	while ( iSize != 0 ) {
		*pWrite++ = 0;
		iSize--;
	}
}



#if defined(XRT_FEATURE_MEMORY_DEBUG)
/* 记录分配调用位置。 */
XRT_API ptr xrtMallocAt(size_t iSize, cstr sFile, uint32 iLine)
{
	__xrtMemStatsRecord(XRT_MEM_STATS_OP_MALLOC, iSize);
	if ( __xrtMemDebugShouldFailAlloc() ) {
		return NULL;
	}
	return __xrtHeapAlloc(iSize, false, sFile, iLine);
}



/* 记录清零分配调用位置。 */
XRT_API ptr xrtCallocAt(size_t iCount, size_t iSize, cstr sFile, uint32 iLine)
{
	if ( (iCount != 0) && (iSize > (SIZE_MAX / iCount)) ) {
		__xrtMemStatsRecord(XRT_MEM_STATS_OP_CALLOC, SIZE_MAX);
		__xrtErrorSetSizeOverflow();
		return NULL;
	}

	__xrtMemStatsRecord(XRT_MEM_STATS_OP_CALLOC, iCount * iSize);
	if ( __xrtMemDebugShouldFailAlloc() ) {
		return NULL;
	}
	return __xrtHeapAlloc(iCount * iSize, true, sFile, iLine);
}



/* 记录重分配调用位置。 */
XRT_API ptr xrtReallocAt(ptr pMemory, size_t iSize, cstr sFile, uint32 iLine)
{
	__xrtMemStatsRecord(XRT_MEM_STATS_OP_REALLOC, iSize);
	return __xrtHeapRealloc(pMemory, iSize, sFile, iLine);
}



/* 记录释放调用位置。 */
XRT_API void xrtFreeAt(ptr pMemory, cstr sFile, uint32 iLine)
{
	__xrtMemStatsRecord(XRT_MEM_STATS_OP_FREE, 0);
	(void)__xrtHeapFree(pMemory, sFile, iLine);
}



/* 记录内存复制分配调用位置。 */
XRT_API ptr xrtMemDupAt(const void* pData, size_t iSize, cstr sFile, uint32 iLine)
{
	__xrtMemStatsRecord(XRT_MEM_STATS_OP_MEMDUP, iSize);
	return __xrtHeapMemDup(pData, iSize, sFile, iLine);
}
#endif
