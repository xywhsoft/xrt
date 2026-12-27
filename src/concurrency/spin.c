#include "../internal/xrt_atomic.h"

#include <xrt/spin.h>



#if defined(XRT_FEATURE_SPIN)

#define XRT_SPIN_PAUSE_ROUNDS 64u

/* Windows 上的 TinyCC x86 和 x64 在持续竞争时更早让出时间片，减少空转。 */
#if defined(__TINYC__) && defined(_WIN32) && (defined(__i386__) || defined(__x86_64__))
	#define XRT_SPIN_YIELD_ROUNDS 8u
#else
	#define XRT_SPIN_YIELD_ROUNDS 16u
#endif



enum xrt_spincheck { XRT_SPIN_STORAGE, XRT_SPIN_READY, XRT_SPIN_TRY, XRT_SPIN_HELD, XRT_SPIN_FREE };



/* 校验失败时统一设置错误，让正常加锁路径保持紧凑。 */
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)
__attribute__((cold))
#endif
static bool __xrtSpinError(void (*SetError)(void))
{
	SetError();
	return false;
}



/* 初始化只要求存储有效，其他操作还要检查标记和各自的状态前提。 */
static inline bool __xrtSpinRequire(const xspinlock* pSpin, enum xrt_spincheck Check)
{
	/* 无符号地址减一后，空指针和末端回绕可用同一次比较排除。 */
	if ( ((uintptr_t)pSpin & 3u) != 0u ||
		(uintptr_t)pSpin - 1u >= UINTPTR_MAX - sizeof(*pSpin) ) {
		return __xrtSpinError(__xrtErrorSetInvalidArgument);
	}
	if ( (Check != XRT_SPIN_STORAGE && pSpin->Magic != XRT_SPIN_MAGIC) ||
		(Check == XRT_SPIN_HELD && __xrtAtomic32LoadValue(&pSpin->State.Value, XMEMORY_RELAXED) != 1u) ||
		(Check == XRT_SPIN_FREE && __xrtAtomic32LoadValue(&pSpin->State.Value, XMEMORY_ACQUIRE) != 0u) ) {
		return __xrtSpinError(__xrtErrorSetInvalidState);
	}
	return Check != XRT_SPIN_TRY || __xrtAtomic32LoadValue(&pSpin->State.Value, XMEMORY_RELAXED) != 1u;
}



/* 在持续竞争时主动让出处理器时间片。 */
static void __xrtSpinYield(void)
{
	#if defined(_WIN32) || defined(_WIN64)
		(void)SwitchToThread();
	#else
		(void)sched_yield();
	#endif
}



/* 初始化调用方提供的自旋锁存储。 */
XRT_API bool xrtSpinInit(xspinlock* pSpin)
{
	if ( !__xrtSpinRequire(pSpin, XRT_SPIN_STORAGE) ) {
		return false;
	}
	pSpin->State.Value = 0u;
	pSpin->Magic = XRT_SPIN_MAGIC;
	return true;
}



/* 释放未被持有的自旋锁状态。 */
XRT_API bool xrtSpinUnit(xspinlock* pSpin)
{
	if ( !__xrtSpinRequire(pSpin, XRT_SPIN_FREE) ) {
		return false;
	}
	pSpin->Magic = 0u;
	return true;
}



/* 创建动态自旋锁。 */
XRT_API xspinlock* xrtSpinCreate(void)
{
	xspinlock* pSpin = (xspinlock*)xrtMalloc(sizeof(*pSpin));

	if ( pSpin == NULL ) {
		return NULL;
	}
	if ( !xrtSpinInit(pSpin) ) {
		xrtFree(pSpin);
		return NULL;
	}
	return pSpin;
}



/* 销毁动态自旋锁。 */
XRT_API bool xrtSpinDestroy(xspinlock* pSpin)
{
	if ( pSpin == NULL ) {
		return true;
	}
	if ( !xrtSpinUnit(pSpin) ) {
		return false;
	}
	xrtFree(pSpin);
	return true;
}



/* 只有状态 1 表示锁被持有，非法状态不能作为竞争继续等待。 */
static inline bool __xrtSpinEnter(xspinlock* pSpin, bool bWait)
{
	uint32 iRounds = 0u;

	if ( !__xrtSpinRequire(pSpin, bWait ? XRT_SPIN_READY : XRT_SPIN_TRY) ) {
		return false;
	}
	for ( ;; ) {
		uint32 iState = __xrtAtomic32CompareValue(
			&pSpin->State.Value, 0u, 1u, XMEMORY_ACQUIRE, XMEMORY_RELAXED
		);

#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)
		if ( __builtin_expect(iState == 0u, 1) ) {
#else
		if ( iState == 0u ) {
#endif
			return true;
		}
		if ( iState != 1u ) {
			return __xrtSpinError(__xrtErrorSetInvalidState);
		}
		if ( !bWait ) {
			return false;
		}
		for ( uint32 i = 0u; i < XRT_SPIN_PAUSE_ROUNDS; i++ ) {
			if ( __xrtAtomic32LoadValue(&pSpin->State.Value, XMEMORY_RELAXED) == 0u ) {
				break;
			}
			__xrtAtomicPause();
		}
		iRounds++;
		if ( iRounds >= XRT_SPIN_YIELD_ROUNDS ) {
			__xrtSpinYield();
			iRounds = 0u;
		}
	}
}



/* 尝试进入短临界区。 */
XRT_API bool xrtSpinTryLock(xspinlock* pSpin)
{
	return __xrtSpinEnter(pSpin, false);
}



/* 先短暂自旋，再在长期竞争时让出处理器。 */
XRT_API bool xrtSpinLock(xspinlock* pSpin)
{
	return __xrtSpinEnter(pSpin, true);
}



/* 以 Release 顺序离开短临界区。 */
XRT_API bool xrtSpinUnlock(xspinlock* pSpin)
{
	if ( !__xrtSpinRequire(pSpin, XRT_SPIN_HELD) ) {
		return false;
	}
	__xrtAtomic32StoreValue(&pSpin->State.Value, 0u, XMEMORY_RELEASE);
	return true;
}

#endif
