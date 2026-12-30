/* MSVC 对 getenv/sscanf 等标准 CRT 报弃用警告，属工具链噪音。 */
#if defined(_MSC_VER)
	#ifndef _CRT_SECURE_NO_WARNINGS
		#define _CRT_SECURE_NO_WARNINGS
	#endif
#endif

#ifndef XRT_INTERNAL_H
#define XRT_INTERNAL_H

#if !defined(_WIN32) && !defined(_WIN64)
	#if defined(__linux__) && !defined(_GNU_SOURCE)
		#define _GNU_SOURCE 1
	#endif
	#if !defined(_POSIX_C_SOURCE)
		#define _POSIX_C_SOURCE 200809L
	#endif
#endif

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER)
	#include <intrin.h>
#endif

#if defined(_WIN32) || defined(_WIN64)
	#if defined(__TINYC__)
		#if defined(XRT_FEATURE_NET)
			#include <winapi/winsock2.h>
			#include <winapi/ws2tcpip.h>
			#if defined(XRT_FEATURE_NET_SOCKET)
				#include <winapi/mswsock.h>
				#ifndef WSAID_WSASENDMSG
					typedef INT (WINAPI *LPFN_WSASENDMSG)(
						SOCKET Socket,
						LPWSAMSG pMessage,
						DWORD iFlags,
						LPDWORD pSent,
						LPWSAOVERLAPPED pOverlapped,
						LPWSAOVERLAPPED_COMPLETION_ROUTINE pCompletion
					);
					#define WSAID_WSASENDMSG \
						{0xa441e712, 0x754f, 0x43ca, \
						 {0x84, 0xa7, 0x0d, 0xee, 0x44, 0xcf, 0x60, 0x6d}}
				#endif
			#endif
		#endif
		#include <winapi/windows.h>
		/* TinyCC 自带 Win32 头缺少 Vista 之后的轻量同步声明。 */
		#ifndef XRT_WIN_SYNC_TYPES
			#define XRT_WIN_SYNC_TYPES
			typedef struct { PVOID Ptr; } SRWLOCK, *PSRWLOCK;
			typedef struct { PVOID Ptr; } CONDITION_VARIABLE, *PCONDITION_VARIABLE;
			#ifndef SRWLOCK_INIT
				#define SRWLOCK_INIT { 0 }
			#endif
			void WINAPI InitializeConditionVariable(PCONDITION_VARIABLE pCondition);
			void WINAPI WakeConditionVariable(PCONDITION_VARIABLE pCondition);
			void WINAPI WakeAllConditionVariable(PCONDITION_VARIABLE pCondition);
			BOOL WINAPI SleepConditionVariableCS(
				PCONDITION_VARIABLE pCondition,
				PCRITICAL_SECTION pCriticalSection,
				DWORD iMilliseconds
			);
			BOOL WINAPI SleepConditionVariableSRW(
				PCONDITION_VARIABLE pCondition,
				PSRWLOCK pLock,
				DWORD iMilliseconds,
				ULONG iFlags
			);
			void WINAPI InitializeSRWLock(PSRWLOCK pLock);
			void WINAPI AcquireSRWLockExclusive(PSRWLOCK pLock);
			void WINAPI ReleaseSRWLockExclusive(PSRWLOCK pLock);
			BOOLEAN WINAPI TryAcquireSRWLockExclusive(PSRWLOCK pLock);
		#endif
		#ifndef FLS_OUT_OF_INDEXES
			#define FLS_OUT_OF_INDEXES ((DWORD)0xffffffffu)
			typedef VOID (WINAPI *XRT_FLS_CALLBACK)(PVOID pValue);
			DWORD WINAPI FlsAlloc(XRT_FLS_CALLBACK pCallback);
			BOOL WINAPI FlsFree(DWORD iIndex);
			PVOID WINAPI FlsGetValue(DWORD iIndex);
			BOOL WINAPI FlsSetValue(DWORD iIndex, PVOID pValue);
		#endif
		#if defined(XRT_FEATURE_NET_PORT_IOCP)
			/* TinyCC Win32 头缺少 Vista 引入的精确 Overlapped 取消入口。 */
			BOOL WINAPI CancelIoEx(HANDLE hFile, LPOVERLAPPED pOverlapped);
		#endif
	#else
		#if (defined(_WIN32_WINNT) && _WIN32_WINNT < 0x0600) || (defined(WINVER) && WINVER < 0x0600)
			#error "XRT needs SRWLock and FLS. Set _WIN32_WINNT >= 0x0600 before system headers."
		#endif
		#if defined(XRT_FEATURE_NET)
			#include <winsock2.h>
			#include <ws2tcpip.h>
			#if defined(XRT_FEATURE_NET_SOCKET)
				#include <mswsock.h>
			#endif
		#endif
		#include <windows.h>
	#endif
#else
	#include <pthread.h>
	#include <sched.h>
	#if defined(__linux__) && !defined(__cplusplus)
		#include <time.h>
		/* 严格 C 模式可能隐藏这些稳定 Linux/POSIX ABI 声明。 */
		#ifndef CLOCK_REALTIME
			#define CLOCK_REALTIME 0
		#endif
		#ifndef CLOCK_MONOTONIC
			#define CLOCK_MONOTONIC 1
		#endif
		extern int clock_gettime(int iClock, struct timespec* pTime);
		extern int nanosleep(
			const struct timespec* pRequest,
			struct timespec* pRemaining
		);
		extern int pthread_condattr_setclock(
			pthread_condattr_t* pAttributes,
			int iClock
		);
	#endif
#endif

#include <xrt.h>

#if defined(XRT_FEATURE_NET_TCP_RETIRE)
/* Borrow only from the current native XRT thread after exact entry identity.
 * Proc/Data are immutable throughout that thread body and its exit cleanup. */
ptr __xrtThreadCurrentDataFor(xthreadproc Proc);
#endif

/* A private body preserves its existing early-return/error contract while one
 * outer scope covers the COMPLETE edge/count transition, before any object
 * lock and through callback/rollback tails. The failure value is explicit:
 * enum zero can mean READY/success, not an admission error. Waiting/parking
 * APIs must instead scope only their graph mutations, never the whole wait. */
#define XRT_OWNERSHIP_MUTATION_RETURN(Type, Failure, Call) do { \
	xrtownershipscope Scope = {0}; \
	Type Result; \
	if (!xrtOwnershipMutationBegin(&Scope)) return (Failure); \
	Result = (Call); \
	if (!xrtOwnershipScopeEnd(&Scope)) abort(); \
	return Result; \
} while (0)
#define XRT_OWNERSHIP_MUTATION_RETURN_VOID(Call) do { \
	xrtownershipscope Scope = {0}; \
	if (!xrtOwnershipMutationBegin(&Scope)) return; \
	Call; \
	if (!xrtOwnershipScopeEnd(&Scope)) abort(); \
	return; \
} while (0)

#if defined(_WIN32) || defined(_WIN64)
/* Static, allocation-free registrations owned by each lazy initializer.
 * Payloads retire before errors, then the heap cache, then borrowed/guard
 * slots. This dependency order is independent of first-use order. */
typedef struct xrt_local_slot {
	struct xrt_local_slot* Next;
	DWORD Index;
	DWORD Error;
	volatile int32 InitState;
	uint8 Order;
	bool Fiber;
} xrt_local_slot;
enum {
	XRT_LOCAL_PAYLOAD = 0,
	XRT_LOCAL_ERROR = 1,
	XRT_LOCAL_HEAP = 2,
	XRT_LOCAL_BORROWED = 3
};
DWORD __xrtLocalSlotAlloc(xrt_local_slot* pSlot,
	VOID (WINAPI *pDestroy)(PVOID), unsigned iOrder, bool bFiber);
bool __xrtLocalSlotEnsure(xrt_local_slot* pSlot,
	VOID (WINAPI *pDestroy)(PVOID), unsigned iOrder, bool bFiber);
bool __xrtLocalSlotFree(xrt_local_slot* pSlot);
#endif



/* 编译器线程局部存储用于非 TinyCC 构建。 */
#if defined(_MSC_VER)
	#define XRT_THREAD_LOCAL __declspec(thread)
#elif !defined(__TINYC__)
	#define XRT_THREAD_LOCAL __thread
#endif



#if !defined(_WIN32) && !defined(_WIN64)
/* 把 POSIX 线程句柄折叠为进程内稳定的非零标识。 */
static inline uint64 __xrtNativeThreadId(pthread_t tThread)
{
	uint64 iId = 0;
	size_t iSize = sizeof(tThread) < sizeof(iId)
		? sizeof(tThread)
		: sizeof(iId);

	memcpy(&iId, &tThread, iSize);
	return iId != 0 ? iId : UINT64_C(1);
}
#define __xrtCurrentThreadId() __xrtNativeThreadId(pthread_self())
#else
#define __xrtCurrentThreadId() ((uint64)GetCurrentThreadId())
#endif



/* 内部紧凑布局使用目标 ABI 的真实类型对齐，不假设 64 位标量在 32 位平台只需四字节对齐。 */
#if defined(_MSC_VER)
	#define XRT_INTERNAL_ALIGNOF(Type) __alignof(Type)
#elif defined(__GNUC__) || defined(__clang__) || defined(__TINYC__)
	#define XRT_INTERNAL_ALIGNOF(Type) __alignof__(Type)
#elif defined(__cplusplus)
	#define XRT_INTERNAL_ALIGNOF(Type) alignof(Type)
#else
	#define XRT_INTERNAL_ALIGNOF(Type) _Alignof(Type)
#endif



/*
	TCC i386 会为含 64 位成员的聚合报告八字节对齐，但嵌套栈帧实际只保证
	指针对齐。公开对象必须接受编译器自身生成的自动存储。
*/
#if defined(__TINYC__) && defined(__i386__)
	#define XRT_INTERNAL_OBJECT_ALIGNOF(Type) \
		((XRT_INTERNAL_ALIGNOF(Type) > sizeof(void*)) ? \
		 sizeof(void*) : XRT_INTERNAL_ALIGNOF(Type))
#else
	#define XRT_INTERNAL_OBJECT_ALIGNOF(Type) XRT_INTERNAL_ALIGNOF(Type)
#endif



/* 内部二进制协议统一按目标字节序读取未对齐的小端整数。 */
#if defined(_WIN32) || defined(_WIN64) || defined(__LITTLE_ENDIAN__) || \
	defined(__i386__) || defined(__x86_64__) || \
	(defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__))
	#define XRT_INTERNAL_LITTLE_ENDIAN 1
#elif defined(__BIG_ENDIAN__) || \
	(defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__))
	#define XRT_INTERNAL_LITTLE_ENDIAN 0
#else
	#error "XRT cannot determine target byte order"
#endif



/* 未对齐读取 16 位小端整数，不违反严格别名规则。 */
static inline uint16 __xrtReadLe16(const void* pData)
{
	uint16 iValue;

	memcpy(&iValue, pData, sizeof(iValue));
#if XRT_INTERNAL_LITTLE_ENDIAN
	return iValue;
#elif defined(__GNUC__) || defined(__clang__)
	return __builtin_bswap16(iValue);
#elif defined(_MSC_VER)
	return _byteswap_ushort(iValue);
#else
	return (uint16)((iValue << 8) | (iValue >> 8));
#endif
}



/* 未对齐读取 32 位小端整数，不违反严格别名规则。 */
static inline uint32 __xrtReadLe32(const void* pData)
{
	uint32 iValue;

	memcpy(&iValue, pData, sizeof(iValue));
#if XRT_INTERNAL_LITTLE_ENDIAN
	return iValue;
#elif defined(__GNUC__) || defined(__clang__)
	return __builtin_bswap32(iValue);
#elif defined(_MSC_VER)
	return _byteswap_ulong(iValue);
#else
	return ((iValue & UINT32_C(0x000000FF)) << 24) |
		((iValue & UINT32_C(0x0000FF00)) << 8) |
		((iValue & UINT32_C(0x00FF0000)) >> 8) |
		((iValue & UINT32_C(0xFF000000)) >> 24);
#endif
}



/* 未对齐读取 64 位小端整数，不违反严格别名规则。 */
static inline uint64 __xrtReadLe64(const void* pData)
{
	uint64 iValue;

	memcpy(&iValue, pData, sizeof(iValue));
#if XRT_INTERNAL_LITTLE_ENDIAN
	return iValue;
#elif defined(__GNUC__) || defined(__clang__)
	return __builtin_bswap64(iValue);
#elif defined(_MSC_VER)
	return _byteswap_uint64(iValue);
#else
	return ((iValue & UINT64_C(0x00000000000000FF)) << 56) |
		((iValue & UINT64_C(0x000000000000FF00)) << 40) |
		((iValue & UINT64_C(0x0000000000FF0000)) << 24) |
		((iValue & UINT64_C(0x00000000FF000000)) << 8) |
		((iValue & UINT64_C(0x000000FF00000000)) >> 8) |
		((iValue & UINT64_C(0x0000FF0000000000)) >> 24) |
		((iValue & UINT64_C(0x00FF000000000000)) >> 40) |
		((iValue & UINT64_C(0xFF00000000000000)) >> 56);
#endif
}



/* 内部实现与扩展库共用同一份公共范围检查语义。 */
#define __xrtRangesOverlap xrtMemRangesOverlap
#define __xrtRangeValid xrtMemRangeValid



#if defined(XRT_FEATURE_MAP) || defined(XRT_FEATURE_SET) || defined(XRT_FEATURE_POOL)
/* 内部分配的保守半开区间。移除时不缩小，重建时重新计算。 */
typedef struct xrtallocationbounds {
	uintptr_t First;
	uintptr_t Limit;
} xrtallocationbounds;

static inline void __xrtBoundsInclude(xrtallocationbounds* pBounds, const void* pData, size_t iSize)
{
	uintptr_t iStart = (uintptr_t)pData;

	if ( !__xrtRangeValid(pData, iSize) ) {
		pBounds->First = 0;
		pBounds->Limit = UINTPTR_MAX;
		return;
	}
	if ( iStart < pBounds->First ) pBounds->First = iStart;
	if ( iStart + iSize > pBounds->Limit ) pBounds->Limit = iStart + iSize;
}

/* 调用方先验证输出区间。索引尾部按字节存取，不额外要求对齐。 */
static inline bool __xrtBoundsOutside(const void* pTail, const void* pData, size_t iSize)
{
	xrtallocationbounds Bounds;
	uintptr_t iStart = (uintptr_t)pData;

	memcpy(&Bounds, pTail, sizeof(Bounds));
	return iStart >= Bounds.Limit || iStart + iSize <= Bounds.First;
}
#endif

#if defined(XRT_FEATURE_MAP) || defined(XRT_FEATURE_SET)
/* 一般桶组从此规模开始记录范围，指针宽度的 Map 提前记录。 */
#define XRT_BUCKET_BOUNDS_MIN 512u
/* 两种布局使用不同的内部标志，禁止把短记录当成长记录读取。 */
#ifndef XRT_BUCKET_TAKE_CACHE
#define XRT_BUCKET_TAKE_CACHE 0
#endif
#define XRT_BUCKET_CACHE_FLAG 0x0020u
#if XRT_BUCKET_TAKE_CACHE
#define XRT_BUCKET_BOUNDS_FLAG XRT_BUCKET_CACHE_FLAG
#define XRT_BUCKET_TAIL_SIZE (sizeof(xrtallocationbounds) + sizeof(uintptr_t))
#else
#define XRT_BUCKET_BOUNDS_FLAG 0x0010u
#define XRT_BUCKET_TAIL_SIZE sizeof(xrtallocationbounds)
#endif

/* 仅固定长度的公开 Take 可以读写。记录地址数值，不持有接收区。 */
static inline uintptr_t __xrtBucketLastTake(const void* pTail)
{
	uintptr_t iLast;
	memcpy(&iLast, (cbytes)pTail + sizeof(xrtallocationbounds), sizeof(iLast));
	return iLast;
}

static inline bool __xrtBucketTakeHit(const void* pTail, const void* pData)
{
	return __xrtBucketLastTake(pTail) == (uintptr_t)pData;
}

static inline void __xrtBucketRememberTake(ptr pTail, const void* pData)
{
	uintptr_t iLast = (uintptr_t)pData;
	memcpy((bytes)pTail + sizeof(xrtallocationbounds), &iLast, sizeof(iLast));
}

/* Set 链接新条目后不再复用旧输出地址。 */
static inline void __xrtBucketLinkBounds(ptr pTail, const xrtallocationbounds* pBounds)
{
	memcpy(pTail, pBounds, sizeof(*pBounds));
#if XRT_BUCKET_TAKE_CACHE
	__xrtBucketRememberTake(pTail, NULL);
#endif
}
#endif



/* 返回短缓冲失败前真正属于调用方输出区的检查前缀。 */
static inline size_t __xrtOutputCheckSize(
	size_t iRequired,
	size_t iCapacity
)
{
	return (iCapacity < iRequired) ? iCapacity : iRequired;
}



/* 错误执行上下文由协程和任务调度器切换。 */
typedef struct xrt_error_context {
	xerror* Error;
	const struct xrt_key_scope* Keys;
} xrt_error_context;



/* 内部短临界区锁在 TinyCC POSIX 上使用 pthread mutex。 */
#if defined(__TINYC__) && !defined(_WIN32) && !defined(_WIN64)
	#define XRT_INTERNAL_SPIN_PTHREAD 1
	#define XRT_INTERNAL_SPIN_INIT { PTHREAD_MUTEX_INITIALIZER }
typedef struct xrt_spinlock {
	pthread_mutex_t Mutex;
} xrt_spinlock;
#else
	#define XRT_INTERNAL_SPIN_INIT { 0 }
typedef struct xrt_spinlock {
	volatile int32 Value;
} xrt_spinlock;
#endif



/* 初始化内部短临界区锁。 */
static inline void __xrtSpinInit(xrt_spinlock* pLock)
{
	#if defined(XRT_INTERNAL_SPIN_PTHREAD)
		(void)pthread_mutex_init(&pLock->Mutex, NULL);
	#else
		pLock->Value = 0;
	#endif
}



/* 释放内部短临界区锁占用的平台资源。 */
static inline void __xrtSpinUnit(xrt_spinlock* pLock)
{
	#if defined(XRT_INTERNAL_SPIN_PTHREAD)
		(void)pthread_mutex_destroy(&pLock->Mutex);
	#else
		(void)pLock;
	#endif
}



/* 离开内部短临界区。 */
static inline void __xrtSpinUnlock(xrt_spinlock* pLock)
{
	#if defined(XRT_INTERNAL_SPIN_PTHREAD)
		(void)pthread_mutex_unlock(&pLock->Mutex);
	#elif defined(_MSC_VER)
		(void)_InterlockedExchange((volatile long*)&pLock->Value, 0);
	#elif defined(__TINYC__) && (defined(__x86_64__) || defined(__i386__))
		/* x86 自然对齐的 32 位写入提供 release 顺序，屏障避免编译器跨越解锁重排。 */
		__asm__ volatile ("" ::: "memory");
		pLock->Value = 0;
	#elif defined(__TINYC__) && (defined(_WIN32) || defined(_WIN64))
		(void)InterlockedExchange((volatile LONG*)&pLock->Value, 0);
	#else
		__sync_lock_release(&pLock->Value);
	#endif
}



/* 原子读取 32 位引用计数。 */
static inline int32 __xrtAtomicRefLoad(const volatile int32* pValue)
{
	#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)
		/* 保留顺序一致性，无需通过 CAS 写回相同值。 */
		return __atomic_load_n(pValue, __ATOMIC_SEQ_CST);
	#elif defined(_MSC_VER)
		return (int32)_InterlockedCompareExchange((volatile long*)pValue, 0, 0);
	#elif defined(__TINYC__) && (defined(_WIN32) || defined(_WIN64))
		return (int32)InterlockedCompareExchange((volatile LONG*)pValue, 0, 0);
	#elif defined(__TINYC__) && (defined(__x86_64__) || defined(_M_X64))
		int32 iActual;

		__asm__ volatile (
			"lock; cmpxchgl %2, %1"
			: "=a"(iActual), "+m"(*(volatile int32*)pValue)
			: "r"(0), "0"(0)
			: "cc", "memory"
		);
		return iActual;
	#else
		return (int32)__sync_val_compare_and_swap((volatile int32*)pValue, 0, 0);
	#endif
}



/* 原子比较并交换 32 位引用计数，返回交换前的值。 */
static inline int32 __xrtAtomicRefCompareExchange(volatile int32* pValue, int32 iValue, int32 iExpected)
{
	#if defined(_MSC_VER)
		return (int32)_InterlockedCompareExchange((volatile long*)pValue, (long)iValue, (long)iExpected);
	#elif defined(__TINYC__) && (defined(_WIN32) || defined(_WIN64))
		return (int32)InterlockedCompareExchange((volatile LONG*)pValue, (LONG)iValue, (LONG)iExpected);
	#elif defined(__TINYC__) && (defined(__x86_64__) || defined(_M_X64))
		int32 iActual;

		__asm__ volatile (
			"lock; cmpxchgl %2, %1"
			: "=a"(iActual), "+m"(*pValue)
			: "r"(iValue), "0"(iExpected)
			: "cc", "memory"
		);
		return iActual;
	#else
		return (int32)__sync_val_compare_and_swap(pValue, iExpected, iValue);
	#endif
}



#if !defined(__TINYC__) || defined(_WIN32) || defined(_WIN64)
/* 私有对齐状态字。热路径只读，发布前的写入对观察者可见。 */
static inline int32 __xrtMemoryLoad(const volatile int32* pState)
{
	#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)
		return __atomic_load_n(pState, __ATOMIC_ACQUIRE);
	#elif defined(__TINYC__) && (defined(__x86_64__) || defined(__i386__))
		/* x86 自然对齐的 32 位读取具有 acquire 顺序。 */
		int32 iState;
		__asm__ volatile ("movl (%1), %0" : "=r"(iState) : "r"(pState) : "memory");
		return iState;
	#elif defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64)) && !defined(_M_ARM64EC)
		int32 iState = *pState;
		_ReadWriteBarrier();
		return iState;
	#else
		return __xrtAtomicRefLoad(pState);
	#endif
}
#endif



/* 冻结尝试不排队，普通加锁也只在首次尝试失败时退避。 */
#if defined(XRT_INTERNAL_SPIN_PTHREAD)
	#define __xrtSpinTryLock(pLock) (pthread_mutex_trylock(&(pLock)->Mutex) == 0)
#elif defined(__TINYC__) && (defined(_WIN32) || defined(_WIN64))
	#define __xrtSpinTryLock(pLock) (InterlockedCompareExchange((volatile LONG*)&(pLock)->Value, 1, 0) == 0)
#else
	#define __xrtSpinTryLock(pLock) (__xrtAtomicRefCompareExchange(&(pLock)->Value, 1, 0) == 0)
#endif

/* 竞争路径只保留一份，避免在每个调用点展开退避循环。 */
#if !defined(XRT_INTERNAL_SPIN_PTHREAD)
void __xrtSpinWait(xrt_spinlock* pLock);
#endif

static inline void __xrtSpinLock(xrt_spinlock* pLock)
{
	#if defined(XRT_INTERNAL_SPIN_PTHREAD)
		(void)pthread_mutex_lock(&pLock->Mutex);
	#else
		if ( !__xrtSpinTryLock(pLock) ) __xrtSpinWait(pLock);
	#endif
}



/* 无分配地设置内存不足错误。 */
void __xrtErrorSetOutOfMemory(void);



/* 无分配地设置参数错误。 */
void __xrtErrorSetInvalidArgument(void);



/* 无分配地设置类型不匹配错误。 */
void __xrtErrorSetType(void);



/* 无分配地设置非法值错误。 */
void __xrtErrorSetValue(void);
void __xrtErrorSetValueCycle(void);



/* 无分配地设置状态错误。 */
void __xrtErrorSetInvalidState(void);



/* 无分配地设置大小溢出错误。 */
void __xrtErrorSetSizeOverflow(void);



/* 无分配地设置索引越界错误。 */
void __xrtErrorSetRange(void);



/* 无分配地设置暂时无法继续错误。 */
void __xrtErrorSetAgain(void);



/* 无分配地设置不支持错误。 */
void __xrtErrorSetUnsupported(void);



/* 无分配地设置资源或键已经存在错误。 */
void __xrtErrorSetExists(void);



/* 无分配地设置操作已取消错误。 */
void __xrtErrorSetCancelled(void);



/* 无分配地设置操作超时错误。 */
void __xrtErrorSetTimeout(void);



/* 无分配地设置资源已经关闭错误。 */
void __xrtErrorSetClosed(void);



/* 无分配地设置内部契约错误。 */
void __xrtErrorSetInternal(void);



/* 将错误所有权转移到当前执行上下文。 */
void __xrtErrorSetOwned(xerror* pError);



/* 静默交换引用。成功返回旧引用，失败退回传入引用，均由调用方接管。 */
xerror* __xrtErrorSwapOwned(xerror* pError);

/* 静默恢复已经报告过的错误，接管引用并释放被替换的错误。 */
void __xrtErrorRestoreOwned(xerror* pError);

/* 只在有历史错误时取走引用。回调即使重复报告同一静态错误也可识别。 */
static inline xerror* __xrtErrorCallbackBegin(void)
{
	return xrtGetError() != NULL ? xrtTakeError() : NULL;
}

/* 回调成功且没有新错误时，静默恢复调用方的历史错误。 */
static inline void __xrtErrorCallbackSuccess(xerror* pPrior)
{
	if ( pPrior == NULL ) return;
	if ( xrtGetError() == NULL ) __xrtErrorRestoreOwned(pPrior);
	else xrtErrorFree(pPrior);
}




/* 构建并安装带稳定域、代码和可选原因链的结构化错误。 */
void __xrtErrorSetDetail(
	xerrkind Kind,
	cstr sDomain,
	int32 iCode,
	cstr sOperation,
	cstr sMessage,
	const xerror* pCause
);



/* 构建并安装保留原生错误码的结构化系统错误。 */
void __xrtErrorSetSystem(
	cstr sDomain,
	int32 iCode,
	cstr sOperation,
	int iSystemCode,
	cstr sMessage
);



/* 取得当前错误并用指定结构化错误包装，构建失败时恢复原错误。 */
void __xrtErrorWrapDetail(
	xerrkind DefaultKind,
	cstr sDomain,
	int32 iCode,
	cstr sOperation,
	cstr sMessage
);



/* 把当前平台系统错误代码映射为跨模块稳定类别。 */
xerrkind __xrtSystemErrorKind(int iCode);



/* 返回当前系统可用于调度的逻辑处理器数量。 */
uint32 __xrtProcessorCount(void);



/* 借用当前协程或任务的绑定，原生线程未绑定时返回空。 */
xrt_error_context* __xrtErrorContextCurrent(void);

/* 为协程或任务切换错误执行上下文。 */
xrt_error_context* __xrtErrorContextSwap(xrt_error_context* pContext);



#if defined(XRT_FEATURE_MAP) || defined(XRT_FEATURE_SET)
/* 键回调栈跟随协程或任务，未绑定时归当前线程。 */
typedef struct xrt_key_scope {
	const void* Owner;
	const struct xrt_key_scope* Previous;
	xrt_error_context* Context;
	xrt_error_context Saved;
} xrt_key_scope;

bool __xrtKeyCanRead(const void* pOwner);
bool __xrtKeyBegin(xrt_key_scope* pScope, const void* pOwner);
bool __xrtKeyEnd(xrt_key_scope* pScope, bool bOk);
#endif


#endif
