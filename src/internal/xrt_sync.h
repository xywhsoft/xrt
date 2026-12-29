#ifndef XRT_INTERNAL_SYNC_H
#define XRT_INTERNAL_SYNC_H

#include "xrt_wait.h"

#if !defined(_WIN32) && !defined(_WIN64)
	#include <pthread.h>
#endif



#if defined(XRT_FEATURE_SYNC)

#define XRT_MUTEX_MAGIC UINT32_C(0x58544D58)
#define XRT_COND_MAGIC UINT32_C(0x58544344)
#define XRT_SEM_MAGIC UINT32_C(0x5854534D)
#define XRT_RWLOCK_MAGIC UINT32_C(0x58545257)
#define XRT_EVENT_MAGIC UINT32_C(0x58544556)



#if defined(XRT_FEATURE_MUTEX)
/* Mutex 的平台内部布局。 */
typedef struct xrt_mutex_impl {
	uint32 Magic;
	#if defined(_WIN32) || defined(_WIN64)
		SRWLOCK Lock;
		volatile int32 Owner;
	#else
		pthread_mutex_t Lock;
		uint64 Owner;
	#endif
} xrt_mutex_impl;

typedef char xrt_mutex_storage_check[
	(sizeof(xrt_mutex_impl) <= XRT_MUTEX_STORAGE_SIZE) ? 1 : -1
];



/* 读取互斥锁内部布局。 */
static inline xrt_mutex_impl* __xrtMutexImpl(xmutex* pMutex)
{
	return (xrt_mutex_impl*)pMutex;
}



/* Windows TinyCC 在调用处直接读写对齐的 32 位所有者，用编译器屏障保证顺序。 */
#if defined(__TINYC__) && defined(_WIN32) && (defined(__i386__) || defined(__x86_64__))
#define __xrtMutexOwnerLoad(p) \
	({ uint32 owner = (uint32)(p)->Owner; __asm__ volatile ("" ::: "memory"); owner; })
#define __xrtMutexOwnerStore(p, id) \
	__asm__ volatile ("movl %1, (%0)" : : "r"(&(p)->Owner), "r"((int32)(id)) : "memory")
#else
/* 原子读取互斥锁当前所有者。 */
static inline uint64 __xrtMutexOwnerLoad(const xrt_mutex_impl* pImpl)
{
	#if defined(_WIN32) || defined(_WIN64)
		return (uint32)__xrtMemoryLoad(&pImpl->Owner);
	#elif defined(__GNUC__) || defined(__clang__)
		return __atomic_load_n(&pImpl->Owner, __ATOMIC_ACQUIRE);
	#else
		return pImpl->Owner;
	#endif
}



/* 锁本身由系统同步。所有者只需配对的 acquire/release 读写。 */
static inline void __xrtMutexOwnerStore(xrt_mutex_impl* pImpl, uint64 iOwner)
{
	#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)
		__atomic_store_n(&pImpl->Owner, iOwner, __ATOMIC_RELEASE);
	#elif defined(_WIN32) || defined(_WIN64)
		(void)InterlockedExchange((volatile LONG*)&pImpl->Owner, (LONG)iOwner);
	#else
		pImpl->Owner = iOwner;
	#endif
}
#endif
#endif



#if defined(XRT_FEATURE_COND)
/* 条件变量的平台内部布局。 */
typedef struct xrt_cond_impl {
	uint32 Magic;
	#if defined(_WIN32) || defined(_WIN64)
		CONDITION_VARIABLE Condition;
	#else
		pthread_cond_t Condition;
		bool Monotonic;
	#endif
} xrt_cond_impl;

typedef char xrt_cond_storage_check[
	(sizeof(xrt_cond_impl) <= XRT_COND_STORAGE_SIZE) ? 1 : -1
];



/* 读取条件变量内部布局。 */
static inline xrt_cond_impl* __xrtCondImpl(xcond* pCond)
{
	return (xrt_cond_impl*)pCond;
}
#endif



#if defined(XRT_FEATURE_SEM)
/* 信号量的平台内部布局。 */
typedef struct xrt_sem_impl {
	uint32 Magic;
	uint32 Maximum;
	#if defined(_WIN32) || defined(_WIN64)
		HANDLE Handle;
	#else
		pthread_mutex_t Lock;
		pthread_cond_t Condition;
		uint32 Value;
		bool Monotonic;
	#endif
} xrt_sem_impl;

typedef char xrt_sem_storage_check[
	(sizeof(xrt_sem_impl) <= XRT_SEM_STORAGE_SIZE) ? 1 : -1
];



/* 读取信号量内部布局。 */
static inline xrt_sem_impl* __xrtSemImpl(xsem* pSem)
{
	return (xrt_sem_impl*)pSem;
}
#endif



#if defined(XRT_FEATURE_RWLOCK)
/* 写者优先读写锁的平台内部布局。 */
typedef struct xrt_rwlock_impl {
	uint32 Magic;
	uint32 Readers;
	uint32 WaitingReaders;
	uint32 WaitingWriters;
	uint64 WriterId;
	bool Writer;
	#if defined(_WIN32) || defined(_WIN64)
		CRITICAL_SECTION Lock;
		CONDITION_VARIABLE ReadCondition;
		CONDITION_VARIABLE WriteCondition;
	#else
		pthread_mutex_t Lock;
		pthread_cond_t ReadCondition;
		pthread_cond_t WriteCondition;
	#endif
} xrt_rwlock_impl;

typedef char xrt_rwlock_storage_check[
	(sizeof(xrt_rwlock_impl) <= XRT_RWLOCK_STORAGE_SIZE) ? 1 : -1
];



/* 读取读写锁内部布局。 */
static inline xrt_rwlock_impl* __xrtRWLockImpl(xrwlock* pLock)
{
	return (xrt_rwlock_impl*)pLock;
}
#endif



#if defined(XRT_FEATURE_EVENT)
/* 事件的平台内部布局。 */
typedef struct xrt_event_impl {
	uint32 Magic;
	bool ManualReset;
	#if defined(_WIN32) || defined(_WIN64)
		HANDLE Handle;
	#else
		pthread_mutex_t Lock;
		pthread_cond_t Condition;
		bool Signaled;
		bool Monotonic;
	#endif
} xrt_event_impl;

typedef char xrt_event_storage_check[
	(sizeof(xrt_event_impl) <= XRT_EVENT_STORAGE_SIZE) ? 1 : -1
];



/* 读取事件内部布局。 */
static inline xrt_event_impl* __xrtEventImpl(xevent* pEvent)
{
	return (xrt_event_impl*)pEvent;
}
#endif



/* 设置同步原语的平台错误。 */
void __xrtSyncSetSystemError(cstr sOperation, int iCode, cstr sMessage);



#if (defined(_WIN32) || defined(_WIN64)) && (defined(XRT_FEATURE_EVENT) || defined(XRT_FEATURE_SEM))
/* 事件和信号量即使已到期也要尝试消费一次。长等待分段后复核原截止时间。 */
static inline xwaitresult __xrtSyncWaitHandle(
	HANDLE hObject, double iDeadline, cstr sOperation, cstr sMessage
)
{
	for ( ;; ) {
		DWORD iMilliseconds, iResult;

		if ( iDeadline == INFINITY ) {
			iMilliseconds = INFINITE;
		} else if ( iDeadline == 0 ) {
			iMilliseconds = 0;
		} else {
			int64 iRemaining = __xrtWaitRemaining(iDeadline);
			if ( iRemaining < 0 ) return XWAIT_ERROR;
			iMilliseconds = __xrtWaitMilliseconds(iRemaining);
		}
		iResult = WaitForSingleObject(hObject, iMilliseconds);
		if ( iResult == WAIT_OBJECT_0 ) return XWAIT_OK;
		if ( iResult != WAIT_TIMEOUT ) {
			__xrtSyncSetSystemError(sOperation, (int)GetLastError(), sMessage);
			return XWAIT_ERROR;
		}
		if ( !iMilliseconds || __xrtWaitExpired(iDeadline) ) return XWAIT_TIMEOUT;
	}
}
#endif


#endif

#endif
