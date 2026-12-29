#include "../internal/xrt_internal.h"

#if !defined(_WIN32) && !defined(_WIN64)
	#include <pthread.h>
#endif



/* 错误对象内部标志。 */
#define XRT_ERROR_STATIC 0x01u



/* 不可变错误对象的内部布局。 */
struct xerror {
	volatile int32 RefCount;
	uint32 Flags;
	xerrkind Kind;
	int32 Code;
	int32 SystemCode;
	xstrview Domain;
	xstrview Operation;
	xstrview Message;
	xstrview Data;
	xstrview File;
	int32 Line;
	int32 Column;
	xerror* Cause;
};



static bool __xrtErrorOwnershipCount(const void* pData, size_t* pCount)
{
	const xerror* pError = (const xerror*)pData;
	int32 iCount;
	if (pError == NULL || pCount == NULL) return false;
	iCount = __xrtAtomicRefLoad(&pError->RefCount);
	if (iCount <= 0) return false;
	*pCount = (size_t)iCount; return true;
}

static bool __xrtErrorOwnershipTrace(const void* pData, xrtownershipvisitor pVisit, ptr pContext)
{
	const xerror* pError = (const xerror*)pData;
	if (pError == NULL || pVisit == NULL) return false;
	return pError->Cause == NULL || pVisit(xrtErrorOwnership(pError->Cause), pContext);
}

static const xrtownershipops __xrtErrorOwnershipOps = {
	__xrtErrorOwnershipCount, __xrtErrorOwnershipTrace
};

XRT_API xrtownershipref xrtErrorOwnership(const xerror* pError)
{
	xrtownershipref Result = {NULL, NULL};
	if (pError != NULL && !(pError->Flags & XRT_ERROR_STATIC)) {
		Result.Data = pError; Result.Ops = &__xrtErrorOwnershipOps;
	}
	return Result;
}

/* Errors are immutable native DAG tails: only the real atomic strong count
 * changes after publication, and Cause points only to another owned error.
 * They cannot point back into a collected Value/module or run user code.
 * Clear therefore keeps the actual Cause edge until last Drop, like any
 * immutable retired tail. Concurrent plans may safely pin the same error;
 * no destructive claim, weak lock, custom callback or generated code exists. */
static bool __xrtErrorAdapterHold(const void* pData)
{ return xrtErrorRef((const xerror*)pData) != NULL; }
static void __xrtErrorAdapterDrop(const void* pData)
{ xrtErrorFree((xerror*)pData); }
static bool __xrtErrorAdapterClaim(const void* pData, const void* pToken)
{ return pData != NULL && pToken != NULL; }
static void __xrtErrorAdapterKeep(const void* pData, const void* pToken)
{ (void)pData; (void)pToken; }
XRT_API const xrtownershipadapterv1* xrtErrorOwnershipAdapterV1(xrtownershipref Reference)
{
	static const xrtownershipadapterv1 Adapter = {sizeof(Adapter),
		__xrtErrorAdapterHold, __xrtErrorAdapterDrop, __xrtErrorAdapterClaim,
		__xrtErrorAdapterKeep, NULL, __xrtErrorAdapterKeep, NULL};
	if (Reference.Ops != &__xrtErrorOwnershipOps || Reference.Data == NULL) return NULL;
	const xerror* pError = (const xerror*)Reference.Data;
	return !(pError->Flags & XRT_ERROR_STATIC) && __xrtAtomicRefLoad(&pError->RefCount) > 0 ? &Adapter : NULL;
}

/* 核心错误使用静态对象，保证分配失败时仍能报告。 */
#define XRT_ERROR_LITERAL(Text) { (Text), sizeof(Text) - 1u }
#define XRT_STATIC_ERROR(Kind, Code, Domain, Operation, Message) \
	{ INT32_MAX, XRT_ERROR_STATIC, (Kind), (Code), 0, \
	  XRT_ERROR_LITERAL(Domain), XRT_ERROR_LITERAL(Operation), \
	  XRT_ERROR_LITERAL(Message), XRT_ERROR_LITERAL(""), XRT_ERROR_LITERAL(""), \
	  0, 0, NULL }
static xerror __xrtOutOfMemoryError = {
	INT32_MAX, XRT_ERROR_STATIC, XERR_MEMORY, 1, 0,
	XRT_ERROR_LITERAL("xrt.memory"), XRT_ERROR_LITERAL("allocate"),
	XRT_ERROR_LITERAL("memory allocation failed"), XRT_ERROR_LITERAL(""), XRT_ERROR_LITERAL(""), 0, 0, NULL
};
static xerror __xrtIoErrorStatic = XRT_STATIC_ERROR(XERR_IO, 1, "xrt.io", "io", "input or output operation failed");
static xerror __xrtNotFoundErrorStatic = XRT_STATIC_ERROR(XERR_NOT_FOUND, 1, "xrt.core", "lookup", "requested value was not found");
static xerror __xrtPermissionErrorStatic = XRT_STATIC_ERROR(XERR_PERMISSION, 1, "xrt.core", "access", "operation is not permitted");
static xerror __xrtProtocolErrorStatic = XRT_STATIC_ERROR(XERR_PROTOCOL, 1, "xrt.core", "protocol", "protocol contract was violated");
static xerror __xrtInvalidArgumentError = XRT_STATIC_ERROR(XERR_ARGUMENT, 1, "xrt.core", "validate", "invalid argument");
static xerror __xrtTypeError = XRT_STATIC_ERROR(XERR_TYPE, 1, "xrt.core", "type", "value has an incompatible type");
static xerror __xrtValueCycleError = XRT_STATIC_ERROR(XERR_VALUE, 1, "xrt.core", "value", "storing this value would create a reference cycle");
static xerror __xrtValueError = XRT_STATIC_ERROR(XERR_VALUE, 1, "xrt.core", "value", "value is not valid for this operation");
static xerror __xrtInvalidStateError = XRT_STATIC_ERROR(XERR_STATE, 1, "xrt.core", "state", "operation is not valid in the current state");
static xerror __xrtSizeOverflowError = XRT_STATIC_ERROR(XERR_RANGE, 1, "xrt.memory", "size", "memory size overflow");
static xerror __xrtRangeError = XRT_STATIC_ERROR(XERR_RANGE, 2, "xrt.core", "index", "index or range is out of bounds");
static xerror __xrtAgainError = XRT_STATIC_ERROR(XERR_AGAIN, 1, "xrt.core", "capacity", "operation cannot continue without available capacity");
static xerror __xrtUnsupportedError = XRT_STATIC_ERROR(XERR_UNSUPPORTED, 1, "xrt.core", "operation", "operation is not supported");
static xerror __xrtExistsError = XRT_STATIC_ERROR(XERR_EXISTS, 1, "xrt.core", "insert", "value already exists");
static xerror __xrtCancelledError = XRT_STATIC_ERROR(XERR_CANCELLED, 1, "xrt.core", "cancel", "operation was cancelled");
static xerror __xrtTimeoutError = XRT_STATIC_ERROR(XERR_TIMEOUT, 1, "xrt.core", "wait", "operation timed out");
static xerror __xrtClosedError = XRT_STATIC_ERROR(XERR_CLOSED, 1, "xrt.core", "close", "resource is closed");
static xerror __xrtInternalError = XRT_STATIC_ERROR(XERR_INTERNAL, 1, "xrt.core", "invariant", "internal contract was violated");
#undef XRT_STATIC_ERROR
#undef XRT_ERROR_LITERAL



/* 进程级错误处理器不拥有错误对象。 */
static xerrorhandler __xrtErrorHandler = NULL;
static ptr __xrtErrorHandlerData = NULL;
static xrt_spinlock __xrtErrorHandlerLock = XRT_INTERNAL_SPIN_INIT;



/* 未安装处理器时只读状态字。指针和用户数据始终在同一把锁内读写。 */
#if !defined(XRT_INTERNAL_SPIN_PTHREAD)
static volatile int32 __xrtErrorHandlerEnabled;
#endif



enum {
	XRT_ERROR_TLS_COLD,
	XRT_ERROR_TLS_INITIALIZING,
	XRT_ERROR_TLS_FAILED,
	XRT_ERROR_TLS_DEFAULT,
	XRT_ERROR_TLS_CONTEXT
};

#if defined(_WIN32) || defined(_WIN64)

/* Windows 默认错误使用 FLS 析构，显式执行上下文必须跨 Fiber 可见。 */
static DWORD __xrtErrorTlsError = FLS_OUT_OF_INDEXES;
static DWORD __xrtErrorTlsContext = TLS_OUT_OF_INDEXES;
static DWORD __xrtErrorTlsHandler = FLS_OUT_OF_INDEXES;
static volatile LONG __xrtErrorTlsState = XRT_ERROR_TLS_COLD;
static xrt_local_slot __xrtErrorSlot, __xrtErrorContextSlot, __xrtErrorHandlerSlot;

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__) || defined(__TINYC__))
	/* 只跟踪默认槽是否可能非空；错误内容仍由 OS 按 fiber 隔离。 */
	#define XRT_ERROR_TRACK_DEFAULT_SLOTS 1
	#define XRT_ERROR_SHARD_MASK 3u
	_Static_assert(_Alignof(xerror) >= 4u, "default error slot tag requires alignment");
	typedef struct xrt_default_error_shard {
		volatile uint64 Count;
		unsigned char Padding[64u - sizeof(uint64)];
	} xrt_default_error_shard;
	_Static_assert(sizeof(xrt_default_error_shard) == 64u, "default error slot counters are cache-line spaced");
	static _Alignas(64) xrt_default_error_shard __xrtDefaultErrorSlots[4];
	static volatile LONG __xrtDefaultErrorDestroying;
	/* 任意尚有错误的调用方，其槽对应的计数在整个读取期间非零。
	 * 其他 fiber 同时在不同分片增减，不需要全局一致快照。 */
	#if defined(__TINYC__)
		#define XRT_DEFAULT_ERROR_SLOTS() __extension__ ({ \
			uint64 iSlots; \
			__asm__ volatile ("movq (%1), %0\n\torq 64(%1), %0\n\torq 128(%1), %0\n\torq 192(%1), %0" \
				: "=&r"(iSlots) : "r"(&__xrtDefaultErrorSlots) : "cc", "memory"); \
			iSlots; \
		})
		#define XRT_DEFAULT_ERROR_DESTROYING() \
			(InterlockedCompareExchange(&__xrtDefaultErrorDestroying, 0, 0) != 0)
	#else
		#define XRT_DEFAULT_ERROR_SLOTS() \
			(__atomic_load_n(&__xrtDefaultErrorSlots[0].Count, __ATOMIC_ACQUIRE) | \
			 __atomic_load_n(&__xrtDefaultErrorSlots[1].Count, __ATOMIC_ACQUIRE) | \
			 __atomic_load_n(&__xrtDefaultErrorSlots[2].Count, __ATOMIC_ACQUIRE) | \
			 __atomic_load_n(&__xrtDefaultErrorSlots[3].Count, __ATOMIC_ACQUIRE))
		#define XRT_DEFAULT_ERROR_DESTROYING() \
			(__atomic_load_n(&__xrtDefaultErrorDestroying, __ATOMIC_ACQUIRE) != 0)
	#endif

	static inline void __xrtDefaultErrorAdjustSlots(unsigned iShard, uint64 iChange)
	{
		volatile uint64* pCount = &__xrtDefaultErrorSlots[iShard].Count;

		#if defined(__TINYC__)
			__asm__ volatile ("lock; addq %1, (%0)" ::
				"r"(pCount), "r"(iChange) : "cc", "memory");
		#else
			(void)__atomic_fetch_add(pCount, iChange, __ATOMIC_ACQ_REL);
		#endif
	}
	#define XRT_THREAD_ERROR_VALUE(slot) ((xerror*)((uintptr_t)(slot) & ~(uintptr_t)XRT_ERROR_SHARD_MASK))
#else
	#define XRT_THREAD_ERROR_VALUE(slot) ((xerror*)(slot))
#endif



/* 释放线程退出时仍未取走或清除的错误对象。 */
static VOID WINAPI __xrtErrorTlsDestroy(PVOID pValue)
{
	#if defined(XRT_ERROR_TRACK_DEFAULT_SLOTS)
		if ( pValue == NULL ) return;
		(void)InterlockedIncrement(&__xrtDefaultErrorDestroying);
	#endif
	xrtErrorFree(XRT_THREAD_ERROR_VALUE(pValue));
	#if defined(XRT_ERROR_TRACK_DEFAULT_SLOTS)
		__xrtDefaultErrorAdjustSlots((unsigned)((uintptr_t)pValue & XRT_ERROR_SHARD_MASK), UINT64_MAX);
		(void)InterlockedDecrement(&__xrtDefaultErrorDestroying);
	#endif
}



/* 初始化两个 FLS 槽和一个 TLS 槽，失败时释放全部已取得资源。 */
static int __xrtErrorTlsInitialize(void)
{
	LONG iState = InterlockedCompareExchange(&__xrtErrorTlsState,
		XRT_ERROR_TLS_INITIALIZING, XRT_ERROR_TLS_COLD);

	if ( iState == XRT_ERROR_TLS_COLD ) {
		__xrtErrorTlsError = __xrtLocalSlotAlloc(&__xrtErrorSlot,
			__xrtErrorTlsDestroy, XRT_LOCAL_ERROR, true);
		__xrtErrorTlsContext = __xrtLocalSlotAlloc(&__xrtErrorContextSlot,
			NULL, XRT_LOCAL_BORROWED, false);
		__xrtErrorTlsHandler = __xrtLocalSlotAlloc(&__xrtErrorHandlerSlot,
			NULL, XRT_LOCAL_BORROWED, true);
		if ( (__xrtErrorTlsError == FLS_OUT_OF_INDEXES) ||
			 (__xrtErrorTlsContext == TLS_OUT_OF_INDEXES) ||
			 (__xrtErrorTlsHandler == FLS_OUT_OF_INDEXES) ) {
			if ( __xrtErrorTlsError != FLS_OUT_OF_INDEXES ) {
				(void)__xrtLocalSlotFree(&__xrtErrorSlot);
			}
			if ( __xrtErrorTlsContext != TLS_OUT_OF_INDEXES ) {
				(void)__xrtLocalSlotFree(&__xrtErrorContextSlot);
			}
			if ( __xrtErrorTlsHandler != FLS_OUT_OF_INDEXES ) {
				(void)__xrtLocalSlotFree(&__xrtErrorHandlerSlot);
			}
			__xrtErrorTlsError = FLS_OUT_OF_INDEXES;
			__xrtErrorTlsContext = TLS_OUT_OF_INDEXES;
			__xrtErrorTlsHandler = FLS_OUT_OF_INDEXES;
			(void)InterlockedExchange(&__xrtErrorTlsState, XRT_ERROR_TLS_FAILED);
			return XRT_ERROR_TLS_FAILED;
		}
		(void)InterlockedExchange(&__xrtErrorTlsState, XRT_ERROR_TLS_DEFAULT);
		return XRT_ERROR_TLS_DEFAULT;
	}
	while ( (iState = InterlockedCompareExchange(&__xrtErrorTlsState,
		XRT_ERROR_TLS_COLD, XRT_ERROR_TLS_COLD)) == XRT_ERROR_TLS_INITIALIZING ) {
		(void)SwitchToThread();
	}

	return (int)iState;
}



/* 一次 acquire 读取同时确定键是否可用及是否需要查显式上下文。 */
static inline int __xrtErrorTlsLoadState(void)
{
	LONG iState;
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)
	iState = __atomic_load_n(&__xrtErrorTlsState, __ATOMIC_ACQUIRE);
#elif defined(__TINYC__) && (defined(__x86_64__) || defined(__i386__))
	/* x86 自然对齐的 32 位读取具有 acquire 顺序。 */
	__asm__ volatile ("movl (%1), %0"
		: "=r"(iState) : "r"(&__xrtErrorTlsState) : "memory");
#else
	iState = InterlockedCompareExchange(&__xrtErrorTlsState, 0, 0);
#endif
	return (int)iState;
}



static inline int __xrtErrorTlsGetState(void)
{
	int iState = __xrtErrorTlsLoadState();
	return iState >= XRT_ERROR_TLS_FAILED ? iState : __xrtErrorTlsInitialize();
}



/* 调用方已经确认键初始化成功。非零计数仍然查当前 fiber 的 OS 槽。 */
#define XRT_THREAD_ERROR_SLOT() FlsGetValue(__xrtErrorTlsError)
#if defined(XRT_ERROR_TRACK_DEFAULT_SLOTS)
	#define XRT_THREAD_ERROR_GET() \
		(XRT_DEFAULT_ERROR_SLOTS() ? XRT_THREAD_ERROR_SLOT() : NULL)
#else
	#define XRT_THREAD_ERROR_GET() XRT_THREAD_ERROR_SLOT()
#endif


/* 写入当前线程错误。 */
static bool __xrtThreadErrorSet(ptr pPrevious, xerror* pError)
{
	#if defined(XRT_ERROR_TRACK_DEFAULT_SLOTS)
		/* 析构器可通过底层分配器回调重新进入。此时保守保留旧槽的
		 * 计数，并为非空写入单独预留，避免把正在析构的槽扣两次。 */
		bool bDestroying = pPrevious != NULL && XRT_DEFAULT_ERROR_DESTROYING();
		bool bReserve = pError != NULL && (pPrevious == NULL || bDestroying);
		/* 非空槽的标签随 fiber 保存。线程或 CPU 迁移后仍归还原分片。 */
		unsigned iShard = pPrevious != NULL ? (unsigned)((uintptr_t)pPrevious & XRT_ERROR_SHARD_MASK) : 0u;
		if ( bReserve ) {
			if ( pPrevious == NULL ) iShard = GetCurrentProcessorNumber() & XRT_ERROR_SHARD_MASK;
			__xrtDefaultErrorAdjustSlots(iShard, 1);
		}
		ptr pSlot = pError != NULL ? (ptr)((uintptr_t)pError | iShard) : NULL;
		if ( !FlsSetValue(__xrtErrorTlsError, pSlot) ) {
			if ( bReserve ) __xrtDefaultErrorAdjustSlots(iShard, UINT64_MAX);
			return false;
		}
		if ( pPrevious != NULL && pError == NULL && !bDestroying ) {
			__xrtDefaultErrorAdjustSlots(iShard, UINT64_MAX);
		}
		return true;
	#else
		(void)pPrevious;
		return FlsSetValue(__xrtErrorTlsError, pError) != 0;
	#endif
}



/* 读取当前错误执行上下文。 */
static xrt_error_context* __xrtBoundErrorContextGet(int iState)
{
	return iState == XRT_ERROR_TLS_CONTEXT ?
		(xrt_error_context*)TlsGetValue(__xrtErrorTlsContext) : NULL;
}



/* 写入当前错误执行上下文。 */
static void __xrtBoundErrorContextSet(int iState, xrt_error_context* pContext)
{
	/* 首次发布非空绑定之前启用 TLS 查询。解绑不撤销该状态。 */
	if ( pContext != NULL && iState == XRT_ERROR_TLS_DEFAULT ) {
		(void)InterlockedExchange(&__xrtErrorTlsState, XRT_ERROR_TLS_CONTEXT);
	}
	(void)TlsSetValue(__xrtErrorTlsContext, pContext);
}



/* 仅在错误槽写入成功后调用。无法建立递归保护时跳过本次通知。 */
static bool __xrtErrorHandlerEnter(void)
{
	return !FlsGetValue(__xrtErrorTlsHandler) &&
		FlsSetValue(__xrtErrorTlsHandler, (ptr)(uintptr_t)1) != 0;
}



static void __xrtErrorHandlerLeave(void)
{
	(void)FlsSetValue(__xrtErrorTlsHandler, NULL);
}

#else

/* POSIX pthread key 在线程退出时释放仍由线程错误槽持有的对象。 */
static pthread_key_t __xrtErrorTlsError;
#if defined(XRT_THREAD_LOCAL)
/* 绑定只借用上下文。原生错误仍由 pthread key 独占，空槽提示不保存对象地址。 */
static XRT_THREAD_LOCAL xrt_error_context* __xrtErrorTlsContext;
static XRT_THREAD_LOCAL bool __xrtThreadErrorPresent;
#else
static pthread_key_t __xrtErrorTlsContext;
#endif
static pthread_key_t __xrtErrorTlsHandler;
static pthread_once_t __xrtErrorTlsOnce = PTHREAD_ONCE_INIT;
static bool __xrtErrorTlsReady = false;


/* 释放线程退出时仍未取走或清除的错误对象。 */
static void __xrtErrorTlsDestroy(ptr pValue)
{
#if defined(XRT_THREAD_LOCAL)
	__xrtThreadErrorPresent = false;
#endif
	xrtErrorFree((xerror*)pValue);
}



/* 初始化 pthread key，失败时不遗留已创建的 key。 */
static void __xrtErrorTlsInit(void)
{
	if ( pthread_key_create(
		&__xrtErrorTlsError,
		__xrtErrorTlsDestroy
	) != 0 ) {
		return;
	}
#if !defined(XRT_THREAD_LOCAL)
	if ( pthread_key_create(&__xrtErrorTlsContext, NULL) != 0 ) {
		(void)pthread_key_delete(__xrtErrorTlsError);
		return;
	}
#endif
	if ( pthread_key_create(&__xrtErrorTlsHandler, NULL) != 0 ) {
#if !defined(XRT_THREAD_LOCAL)
		(void)pthread_key_delete(__xrtErrorTlsContext);
#endif
		(void)pthread_key_delete(__xrtErrorTlsError);
		return;
	}
	__xrtErrorTlsReady = true;
}



/* 确保 POSIX TLS 已经初始化。 */
static inline int __xrtErrorTlsGetState(void)
{
	(void)pthread_once(&__xrtErrorTlsOnce, __xrtErrorTlsInit);
	return __xrtErrorTlsReady ? XRT_ERROR_TLS_CONTEXT : XRT_ERROR_TLS_FAILED;
}



/* 读写键的内部调用者已经确认初始化成功。 */
#define XRT_THREAD_ERROR_SLOT() pthread_getspecific(__xrtErrorTlsError)
#define XRT_THREAD_ERROR_GET() XRT_THREAD_ERROR_SLOT()
#define XRT_THREAD_ERROR_VALUE(slot) ((xerror*)(slot))



/* 写入当前线程错误。 */
static bool __xrtThreadErrorSet(ptr pPrevious, xerror* pError)
{
	(void)pPrevious;
	if ( pthread_setspecific(__xrtErrorTlsError, pError) != 0 ) return false;
#if defined(XRT_THREAD_LOCAL)
	__xrtThreadErrorPresent = pError != NULL;
#endif
	return true;
}



/* 读取当前错误执行上下文。 */
static xrt_error_context* __xrtBoundErrorContextGet(int iState)
{
	(void)iState;
#if defined(XRT_THREAD_LOCAL)
	return __xrtErrorTlsContext;
#else
	return (xrt_error_context*)pthread_getspecific(__xrtErrorTlsContext);
#endif
}



/* 写入当前错误执行上下文。 */
static void __xrtBoundErrorContextSet(int iState, xrt_error_context* pContext)
{
	(void)iState;
#if defined(XRT_THREAD_LOCAL)
	__xrtErrorTlsContext = pContext;
#else
	(void)pthread_setspecific(__xrtErrorTlsContext, pContext);
#endif
}



/* 仅在错误槽写入成功后调用。无法建立递归保护时跳过本次通知。 */
static bool __xrtErrorHandlerEnter(void)
{
	return !pthread_getspecific(__xrtErrorTlsHandler) &&
		pthread_setspecific(__xrtErrorTlsHandler, (ptr)(uintptr_t)1) == 0;
}



static void __xrtErrorHandlerLeave(void)
{
	(void)pthread_setspecific(__xrtErrorTlsHandler, NULL);
}

#endif



/* C-string entry points explicitly measure once; view entry points never do. */
static xstrview __xrtErrorCStringView(cstr sText)
{
	xstrview Text = { sText != NULL ? sText : "", sText != NULL ? strlen(sText) : 0 };
	return Text;
}

/* Sizes and NULL spans have already been checked by the single constructor. */
static xstrview __xrtErrorCopyText(char** pWrite, xstrview Text)
{
	xstrview Result = { *pWrite, Text.Size };
	if (Text.Size != 0) memcpy(*pWrite, Text.Data, Text.Size);
	(*pWrite)[Text.Size] = '\0';
	*pWrite += Text.Size + 1;
	return Result;
}



/* 写入失败时退回传入引用，槽保留旧引用。只有发布成功才置位通知标志。 */
static xerror* __xrtErrorExchangeOwned(xerror* pError, bool* pInstalled)
{
	int iState = __xrtErrorTlsGetState();
	if ( iState == XRT_ERROR_TLS_FAILED ) return pError;
	xrt_error_context* pContext = __xrtBoundErrorContextGet(iState);
	xerror* pPrevious;

	if ( pContext != NULL ) {
		pPrevious = pContext->Error;
		pContext->Error = pError;
	} else {
		ptr pSlot = pError ? XRT_THREAD_ERROR_SLOT() : XRT_THREAD_ERROR_GET();
		if ( !pSlot && !pError ) return NULL;
		pPrevious = XRT_THREAD_ERROR_VALUE(pSlot);
		/* 重复的静态错误无需回写，通知仍逐次送达。 */
		if ( pPrevious != pError || (pError && !(pError->Flags & XRT_ERROR_STATIC)) ) {
			if ( !__xrtThreadErrorSet(pSlot, pError) ) return pError;
		}
	}
	if ( pInstalled ) *pInstalled = true;
	return pPrevious;
}



void __xrtErrorSetOwned(xerror* pError)
{
	bool bInstalled = false;
	xerror* pPrevious = __xrtErrorExchangeOwned(pError, &bInstalled);
	if ( bInstalled && pError
		#if !defined(XRT_INTERNAL_SPIN_PTHREAD)
			&& __xrtMemoryLoad(&__xrtErrorHandlerEnabled)
		#endif
	) {
		xerrorhandler pHandler;
		ptr pUserData;

		__xrtSpinLock(&__xrtErrorHandlerLock);
		pHandler = __xrtErrorHandler;
		pUserData = __xrtErrorHandlerData;
		__xrtSpinUnlock(&__xrtErrorHandlerLock);
		if ( pHandler && __xrtErrorHandlerEnter() ) {
			/* 回调可以取走或覆盖主错误，保留独立引用用于静默恢复。 */
			xerror* pObserved = xrtErrorRef(pError);
			if ( pObserved ) pHandler(pObserved, pUserData);
			__xrtErrorHandlerLeave();
			if ( pObserved ) __xrtErrorRestoreOwned(pObserved);
		}
	}
	xrtErrorFree(pPrevious);
}



xerror* __xrtErrorSwapOwned(xerror* pError)
{
	return __xrtErrorExchangeOwned(pError, NULL);
}



/* 无分配地设置内存不足错误。 */
void __xrtErrorSetOutOfMemory(void)
{
	__xrtErrorSetOwned(&__xrtOutOfMemoryError);
}



/* 构建并安装带稳定元数据和可选原因链的结构化错误。 */
void __xrtErrorSetDetail(
	xerrkind Kind,
	cstr sDomain,
	int32 iCode,
	cstr sOperation,
	cstr sMessage,
	const xerror* pCause
)
{
	xerrordesc Desc;
	xerror* pError;

	memset(&Desc, 0, sizeof(Desc));
	Desc.Kind = Kind;
	Desc.Domain = sDomain;
	Desc.Code = iCode;
	Desc.Operation = sOperation;
	Desc.Message = sMessage;
	Desc.Cause = pCause;
	pError = xrtErrorBuild(&Desc);
	if ( pError != NULL ) {
		__xrtErrorSetOwned(pError);
	}
}



/* 构建并安装同时保留稳定模块代码与原生系统代码的错误。 */
void __xrtErrorSetSystem(
	cstr sDomain,
	int32 iCode,
	cstr sOperation,
	int iSystemCode,
	cstr sMessage
)
{
	xerrordesc Desc;
	xerror* pError;

	memset(&Desc, 0, sizeof(Desc));
	Desc.Kind = __xrtSystemErrorKind(iSystemCode);
	Desc.Domain = sDomain;
	Desc.Code = iCode;
	Desc.SystemCode = iSystemCode;
	Desc.Operation = sOperation;
	Desc.Message = sMessage;
	pError = xrtErrorBuild(&Desc);
	if ( pError != NULL ) {
		__xrtErrorSetOwned(pError);
	}
}



/* 取得当前错误并包装，包装分配失败时保留原错误或内存错误。 */
void __xrtErrorWrapDetail(
	xerrkind DefaultKind,
	cstr sDomain,
	int32 iCode,
	cstr sOperation,
	cstr sMessage
)
{
	xerror* pCause = xrtTakeError();
	xerrkind Kind = pCause != NULL ?
		xrtErrorKind(pCause) : DefaultKind;

	__xrtErrorSetDetail(
		Kind,
		sDomain,
		iCode,
		sOperation,
		sMessage,
		pCause
	);
	if ( (xrtGetError() == NULL) && (pCause != NULL) ) {
		xrtSetError(pCause);
	}
	xrtErrorFree(pCause);
}



/* 无分配地设置参数错误。 */
void __xrtErrorSetInvalidArgument(void)
{
	__xrtErrorSetOwned(&__xrtInvalidArgumentError);
}



/* 无分配地设置类型不匹配错误。 */
void __xrtErrorSetType(void)
{
	__xrtErrorSetOwned(&__xrtTypeError);
}



/* 无分配地设置非法值错误。 */
void __xrtErrorSetValue(void)
{
	__xrtErrorSetOwned(&__xrtValueError);
}

void __xrtErrorSetValueCycle(void)
{
	__xrtErrorSetOwned(&__xrtValueCycleError);
}



/* 无分配地设置状态错误。 */
void __xrtErrorSetInvalidState(void)
{
	__xrtErrorSetOwned(&__xrtInvalidStateError);
}



/* 无分配地设置大小溢出错误。 */
void __xrtErrorSetSizeOverflow(void)
{
	__xrtErrorSetOwned(&__xrtSizeOverflowError);
}



/* 无分配地设置索引越界错误。 */
void __xrtErrorSetRange(void)
{
	__xrtErrorSetOwned(&__xrtRangeError);
}



/* 无分配地设置暂时无法继续错误。 */
void __xrtErrorSetAgain(void)
{
	__xrtErrorSetOwned(&__xrtAgainError);
}



/* 无分配地设置不支持错误。 */
void __xrtErrorSetUnsupported(void)
{
	__xrtErrorSetOwned(&__xrtUnsupportedError);
}



/* 无分配地设置资源或键已经存在错误。 */
void __xrtErrorSetExists(void)
{
	__xrtErrorSetOwned(&__xrtExistsError);
}



/* 无分配地设置操作已取消错误。 */
void __xrtErrorSetCancelled(void)
{
	__xrtErrorSetOwned(&__xrtCancelledError);
}



/* 无分配地设置操作超时错误。 */
void __xrtErrorSetTimeout(void)
{
	__xrtErrorSetOwned(&__xrtTimeoutError);
}



/* 无分配地设置资源已经关闭错误。 */
void __xrtErrorSetClosed(void)
{
	__xrtErrorSetOwned(&__xrtClosedError);
}



/* 无分配地设置内部契约错误。 */
void __xrtErrorSetInternal(void)
{
	__xrtErrorSetOwned(&__xrtInternalError);
}



/* 借用当前绑定，不改变原生线程的错误槽。 */
xrt_error_context* __xrtErrorContextCurrent(void)
{
#if !defined(_WIN32) && !defined(_WIN64) && defined(XRT_THREAD_LOCAL)
	return __xrtErrorTlsContext;
#else
	int iState = __xrtErrorTlsGetState();

	return iState == XRT_ERROR_TLS_FAILED ? NULL : __xrtBoundErrorContextGet(iState);
#endif
}



/* 为协程或任务切换错误执行上下文。 */
xrt_error_context* __xrtErrorContextSwap(xrt_error_context* pContext)
{
	int iState = __xrtErrorTlsGetState();
	if ( iState == XRT_ERROR_TLS_FAILED ) return NULL;
	xrt_error_context* pPrevious = __xrtBoundErrorContextGet(iState);

	__xrtBoundErrorContextSet(iState, pContext);
	return pPrevious;
}



/* 从完整描述创建一个错误对象。 */
XRT_API xerror* xrtErrorBuild(const xerrordesc* pDesc)

{
	return xrtErrorBuildAt(pDesc, NULL);
}



/* 从完整描述和可选源码位置创建一个错误对象。 */
XRT_API xerror* xrtErrorBuildAt(
	const xerrordesc* pDesc,
	const xerrorlocation* pLocation
)
{
	xerrordescview Desc;
	xerrorlocationview Location;
	if (pDesc == NULL) { __xrtErrorSetInvalidArgument(); return NULL; }
	Desc.Kind = pDesc->Kind;
	Desc.Code = pDesc->Code;
	Desc.SystemCode = pDesc->SystemCode;
	Desc.Domain = __xrtErrorCStringView(pDesc->Domain);
	Desc.Operation = __xrtErrorCStringView(pDesc->Operation);
	Desc.Message = __xrtErrorCStringView(pDesc->Message);
	Desc.Data = __xrtErrorCStringView(pDesc->Data);
	Desc.Cause = pDesc->Cause;
	if (pLocation != NULL) {
		Location.File = __xrtErrorCStringView(pLocation->File);
		Location.Line = pLocation->Line;
		Location.Column = pLocation->Column;
	}
	return xrtErrorBuildViewAt(&Desc, pLocation != NULL ? &Location : NULL);
}

XRT_API xerror* xrtErrorBuildView(const xerrordescview* pDesc)
{ return xrtErrorBuildViewAt(pDesc, NULL); }

XRT_API xerror* xrtErrorBuildViewAt(
	const xerrordescview* pDesc,
	const xerrorlocationview* pLocation
)
{
	size_t iAllocationSize = sizeof(xerror);
	size_t i;
	xstrview Text[5];
	xerror* pError;
	char* pWrite;

	if ( pDesc == NULL ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( (pDesc->Kind <= XERR_NONE) || (pDesc->Kind > XERR_INTERNAL) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( (pLocation != NULL) &&
		 ((pLocation->Line < 0) || (pLocation->Column < 0)) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}

	Text[0] = pDesc->Domain;
	Text[1] = pDesc->Operation;
	Text[2] = pDesc->Message;
	Text[3] = pDesc->Data;
	Text[4] = pLocation != NULL ? pLocation->File : (xstrview){ NULL, 0 };
	for (i = 0; i < 5; ++i) {
		if (Text[i].Data == NULL && Text[i].Size != 0) {
			__xrtErrorSetInvalidArgument(); return NULL;
		}
		/* Every copied span also needs its C-interoperability terminator. */
		if (Text[i].Size >= SIZE_MAX - iAllocationSize) {
			__xrtErrorSetSizeOverflow(); return NULL;
		}
		iAllocationSize += Text[i].Size + 1;
	}

	pError = (xerror*)xrtMalloc(iAllocationSize);
	if ( pError == NULL ) {
		return NULL;
	}
	memset(pError, 0, sizeof(xerror));
	pError->RefCount = 1;
	pError->Kind = pDesc->Kind;
	pError->Code = pDesc->Code;
	pError->SystemCode = pDesc->SystemCode;
	pError->Line = pLocation != NULL ? pLocation->Line : 0;
	pError->Column = pLocation != NULL ? pLocation->Column : 0;
	pError->Cause = xrtErrorRef(pDesc->Cause);
	if ( (pDesc->Cause != NULL) && (pError->Cause == NULL) ) {
		xrtFree(pError);
		__xrtErrorSetInvalidState();
		return NULL;
	}
	pWrite = (char*)(pError + 1);
	pError->Domain = __xrtErrorCopyText(&pWrite, pDesc->Domain);
	pError->Operation = __xrtErrorCopyText(&pWrite, pDesc->Operation);
	pError->Message = __xrtErrorCopyText(&pWrite, pDesc->Message);
	pError->Data = __xrtErrorCopyText(&pWrite, pDesc->Data);
	pError->File = __xrtErrorCopyText(&pWrite, Text[4]);

	return pError;
}



/* 创建一个常用错误对象。 */
XRT_API xerror* xrtErrorCreate(xerrkind Kind, cstr sDomain, int32 iCode, cstr sMessage)
{
	xerrordesc tDesc;

	memset(&tDesc, 0, sizeof(tDesc));
	tDesc.Kind = Kind;
	tDesc.Domain = sDomain;
	tDesc.Code = iCode;
	tDesc.Message = sMessage;

	return xrtErrorBuild(&tDesc);
}



/* 创建带有原因链的错误对象。 */
XRT_API xerror* xrtErrorWrap(const xerror* pCause, xerrkind Kind, cstr sDomain, int32 iCode, cstr sMessage)
{
	xerrordesc tDesc;

	memset(&tDesc, 0, sizeof(tDesc));
	tDesc.Kind = Kind;
	tDesc.Domain = sDomain;
	tDesc.Code = iCode;
	tDesc.Message = sMessage;
	tDesc.Cause = pCause;

	return xrtErrorBuild(&tDesc);
}



/* 增加错误对象引用并返回原指针。 */
XRT_API xerror* xrtErrorRef(const xerror* pError)
{
	if ( (pError != NULL) && ((pError->Flags & XRT_ERROR_STATIC) == 0) ) {
		xrtownershipscope Mutation = {0};
		int32 iReferences;
		if (!xrtOwnershipMutationBegin(&Mutation)) return NULL;
		iReferences = xrtRefRetain((volatile int32*)&pError->RefCount);
		if (!xrtOwnershipScopeEnd(&Mutation)) abort();
		if ( iReferences < 0 ) {
			return NULL;
		}
	}

	return (xerror*)pError;
}



/* 释放错误对象引用。 */
XRT_API void xrtErrorFree(xerror* pError)
{
	xrtownershipscope Mutation = {0};
	if ( (pError == NULL) || ((pError->Flags & XRT_ERROR_STATIC) != 0) ) {
		return;
	}
	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	while ( (pError != NULL) &&
		 ((pError->Flags & XRT_ERROR_STATIC) == 0) &&
		 (xrtRefRelease(&pError->RefCount) == 0) ) {
		xerror* pCause = pError->Cause;

		xrtFree(pError);
		pError = pCause;
	}
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
}



/* 返回错误的通用类别。 */
XRT_API xerrkind xrtErrorKind(const xerror* pError)
{
	return pError != NULL ? pError->Kind : XERR_NONE;
}



/* 返回错误所属的稳定域。 */
XRT_API cstr xrtErrorDomain(const xerror* pError)
{
	return pError != NULL ? pError->Domain.Data : "";
}



/* 返回模块定义的错误代码。 */
XRT_API int32 xrtErrorCode(const xerror* pError)
{
	return pError != NULL ? pError->Code : 0;
}



/* 返回操作系统或外部库错误代码。 */
XRT_API int32 xrtErrorSystemCode(const xerror* pError)
{
	return pError != NULL ? pError->SystemCode : 0;
}



/* 返回发生错误的操作名称。 */
XRT_API cstr xrtErrorOperation(const xerror* pError)
{
	return pError != NULL ? pError->Operation.Data : "";
}



/* 返回错误消息。 */
XRT_API cstr xrtErrorMessage(const xerror* pError)
{
	return pError != NULL ? pError->Message.Data : "";
}



/* 返回可选的机器可读附加数据。 */
XRT_API cstr xrtErrorData(const xerror* pError)
{
	return pError != NULL ? pError->Data.Data : "";
}



/* 返回可选的源码文件名。 */
XRT_API cstr xrtErrorFile(const xerror* pError)
{
	return pError != NULL ? pError->File.Data : "";
}

XRT_API xstrview xrtErrorDomainView(const xerror* pError)
{ return pError != NULL ? pError->Domain : (xstrview){ "", 0 }; }
XRT_API xstrview xrtErrorOperationView(const xerror* pError)
{ return pError != NULL ? pError->Operation : (xstrview){ "", 0 }; }
XRT_API xstrview xrtErrorMessageView(const xerror* pError)
{ return pError != NULL ? pError->Message : (xstrview){ "", 0 }; }
XRT_API xstrview xrtErrorDataView(const xerror* pError)
{ return pError != NULL ? pError->Data : (xstrview){ "", 0 }; }
XRT_API xstrview xrtErrorFileView(const xerror* pError)
{ return pError != NULL ? pError->File : (xstrview){ "", 0 }; }



/* 返回一基源码行号；零表示未知。 */
XRT_API int32 xrtErrorLine(const xerror* pError)
{
	return pError != NULL ? pError->Line : 0;
}



/* 返回一基源码列号；零表示未知。 */
XRT_API int32 xrtErrorColumn(const xerror* pError)
{
	return pError != NULL ? pError->Column : 0;
}



/* 返回借用的原因错误。 */
XRT_API const xerror* xrtErrorCause(const xerror* pError)
{
	return pError != NULL ? pError->Cause : NULL;
}



/* 沿原因链查找指定通用类别，返回借用的错误对象。 */
XRT_API const xerror* xrtErrorIs(const xerror* pError, xerrkind Kind)
{
	while ( pError != NULL ) {
		if ( pError->Kind == Kind ) {
			return pError;
		}
		pError = pError->Cause;
	}
	return NULL;
}



/* 沿原因链查找完全匹配的错误域和代码，返回借用的错误对象。 */
XRT_API const xerror* xrtErrorFind(const xerror* pError, cstr sDomain, int32 iCode)
{
	size_t iDomainSize;
	if ( sDomain == NULL ) {
		return NULL;
	}
	iDomainSize = strlen(sDomain);
	while ( pError != NULL ) {
		if ( (pError->Code == iCode) && pError->Domain.Size == iDomainSize &&
			 (iDomainSize == 0 || memcmp(pError->Domain.Data, sDomain, iDomainSize) == 0) ) {
			return pError;
		}
		pError = pError->Cause;
	}
	return NULL;
}



/* 返回当前执行上下文借用的错误对象。 */
XRT_API const xerror* xrtGetError(void)
{
#if defined(_WIN32) || defined(_WIN64)
	int iState = __xrtErrorTlsLoadState();
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)
	if ( __builtin_expect(iState != XRT_ERROR_TLS_CONTEXT, 0) ) {
#else
	if ( iState != XRT_ERROR_TLS_CONTEXT ) {
#endif
		/* 观察到冷启动状态的线程尚未完成过显式绑定。 */
		if ( iState == XRT_ERROR_TLS_DEFAULT ||
			(iState < XRT_ERROR_TLS_FAILED && __xrtErrorTlsInitialize() >= XRT_ERROR_TLS_DEFAULT) ) {
			return XRT_THREAD_ERROR_VALUE(XRT_THREAD_ERROR_GET());
		}
		return NULL;
	}
	xrt_error_context* pContext = __xrtBoundErrorContextGet(iState);
	return pContext != NULL ? pContext->Error : XRT_THREAD_ERROR_VALUE(XRT_THREAD_ERROR_GET());
#elif defined(XRT_THREAD_LOCAL)
	/* 只有本线程成功写过非空错误才需要访问原生键，此时初始化已完成。 */
	if ( __xrtErrorTlsContext != NULL ) return __xrtErrorTlsContext->Error;
	return __xrtThreadErrorPresent ? XRT_THREAD_ERROR_VALUE(XRT_THREAD_ERROR_GET()) : NULL;
#else
	int iState = __xrtErrorTlsGetState();
	if ( iState == XRT_ERROR_TLS_FAILED ) return NULL;
	xrt_error_context* pContext = __xrtBoundErrorContextGet(iState);
	return pContext != NULL ? pContext->Error : XRT_THREAD_ERROR_VALUE(XRT_THREAD_ERROR_GET());
#endif
}



/* 取走当前执行上下文的错误对象。 */
XRT_API xerror* xrtTakeError(void)
{
	return __xrtErrorExchangeOwned(NULL, NULL);
}

XRT_API bool xrtTrySwapErrorTake(xerror* pError,xerror** pPrevious)
{
	if (pPrevious==NULL || !xrtMemRangeValid(pPrevious,sizeof(*pPrevious))) return false;
	int iState=__xrtErrorTlsGetState();
	if (iState==XRT_ERROR_TLS_FAILED) return false;
	xrt_error_context* pContext=__xrtBoundErrorContextGet(iState);
	ptr pSlot=pContext!=NULL ? NULL : XRT_THREAD_ERROR_SLOT();
	xerror* pOld=pContext!=NULL ? pContext->Error : XRT_THREAD_ERROR_VALUE(pSlot);
	if ((pError!=NULL && xrtMemRangesOverlap(pPrevious,sizeof(*pPrevious),pError,sizeof(*pError))) ||
		(pOld!=NULL && xrtMemRangesOverlap(pPrevious,sizeof(*pPrevious),pOld,sizeof(*pOld))) ||
		(pContext!=NULL && xrtMemRangesOverlap(pPrevious,sizeof(*pPrevious),pContext,sizeof(*pContext)))) return false;
	if (pContext!=NULL) pContext->Error=pError;
	else if (!__xrtThreadErrorSet(pSlot,pError)) return false;
	*pPrevious=pOld;
	return true;
}



/* 恢复已通知的错误，避免清理和回调退出时重复通知处理器。 */
void __xrtErrorRestoreOwned(xerror* pError)
{
	xrtErrorFree(__xrtErrorExchangeOwned(pError, NULL));
}



/* 将错误对象设置到当前执行上下文，函数会增加引用。 */
XRT_API void xrtSetError(const xerror* pError)
{
	__xrtErrorSetOwned(xrtErrorRef((xerror*)pError));
}



/* 将错误对象所有权转移到当前执行上下文。 */
XRT_API void xrtSetErrorTake(xerror* pError)
{
	__xrtErrorSetOwned(pError);
}



/* 创建常用错误并直接设置到当前执行上下文。 */
XRT_API void xrtSetErrorInfo(
	xerrkind Kind,
	cstr sDomain,
	int32 iCode,
	cstr sMessage
)
{
	xerror* pError = xrtErrorCreate(Kind, sDomain, iCode, sMessage);

	if ( pError != NULL ) {
		__xrtErrorSetOwned(pError);
	}
}



/* 以静态对象发布稳定类别，确保 OOM 和终态路径无需再次分配。 */
XRT_API void xrtSetErrorKind(xerrkind Kind)
{
	xerror* pError = NULL;

	switch ( Kind ) {
		case XERR_NONE:
			break;
		case XERR_ARGUMENT:
			pError = &__xrtInvalidArgumentError;
			break;
		case XERR_TYPE:
			pError = &__xrtTypeError;
			break;
		case XERR_VALUE:
			pError = &__xrtValueError;
			break;
		case XERR_RANGE:
			pError = &__xrtRangeError;
			break;
		case XERR_STATE:
			pError = &__xrtInvalidStateError;
			break;
		case XERR_MEMORY:
			pError = &__xrtOutOfMemoryError;
			break;
		case XERR_IO:
			pError = &__xrtIoErrorStatic;
			break;
		case XERR_NOT_FOUND:
			pError = &__xrtNotFoundErrorStatic;
			break;
		case XERR_EXISTS:
			pError = &__xrtExistsError;
			break;
		case XERR_PERMISSION:
			pError = &__xrtPermissionErrorStatic;
			break;
		case XERR_AGAIN:
			pError = &__xrtAgainError;
			break;
		case XERR_TIMEOUT:
			pError = &__xrtTimeoutError;
			break;
		case XERR_CANCELLED:
			pError = &__xrtCancelledError;
			break;
		case XERR_CLOSED:
			pError = &__xrtClosedError;
			break;
		case XERR_PROTOCOL:
			pError = &__xrtProtocolErrorStatic;
			break;
		case XERR_UNSUPPORTED:
			pError = &__xrtUnsupportedError;
			break;
		case XERR_INTERNAL:
			pError = &__xrtInternalError;
			break;
		default:
			pError = &__xrtInvalidArgumentError;
			break;
	}
	__xrtErrorSetOwned(pError);
}



/* 清除只取走并释放当前错误，无需读取进程级通知处理器。 */
XRT_API void xrtClearError(void)
{
	xerror* pError = xrtTakeError();
	if ( pError ) xrtErrorFree(pError);
}



/* 设置进程级错误通知处理器。 */
XRT_API void xrtSetErrorHandler(xerrorhandler pHandler, ptr pUserData)
{
	__xrtSpinLock(&__xrtErrorHandlerLock);
	__xrtErrorHandlerData = pUserData;
	__xrtErrorHandler = pHandler;
	#if !defined(XRT_INTERNAL_SPIN_PTHREAD)
		/* 写者持锁，状态只有 0 和 1，CAS 未命中时已是目标值。 */
		int32 iEnabled = pHandler != NULL;
		(void)__xrtAtomicRefCompareExchange(&__xrtErrorHandlerEnabled, iEnabled, !iEnabled);
	#endif
	__xrtSpinUnlock(&__xrtErrorHandlerLock);
}
