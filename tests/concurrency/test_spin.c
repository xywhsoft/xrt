#include "../test.h"



/* 验证静态、栈上和动态自旋锁的完整生命周期。 */
int main(void)
{
	static xspinlock StaticSpin = XRT_SPIN_INIT;
	xspinlock Spin;
	xspinlock* pDynamic;
	const xerror* pError;

	testRequire(xrtSpinTryLock(&StaticSpin), "static spin try-lock failed");
	testRequire(!xrtSpinTryLock(&StaticSpin), "busy spin try-lock should fail");
	testRequire(xrtGetError() == NULL, "busy spin try-lock set an error");
	testRequire(!xrtSpinTryLock(NULL), "null spin accepted");
	pError = xrtGetError();
	testRequire(xrtErrorKind(pError) == XERR_ARGUMENT, "null spin error mismatch");
	testRequire(!xrtSpinTryLock(&StaticSpin) && xrtGetError() == pError,
		"busy spin try-lock changed the previous error");
	xrtClearError();
	testRequire(xrtSpinUnlock(&StaticSpin), "static spin unlock failed");
	testRequire(xrtSpinUnit(&StaticSpin), "static spin unit failed");

	/* 地址已对齐，但半开区间的末端恰好回绕到零。 */
	testRequire(!xrtSpinInit((xspinlock*)(UINTPTR_MAX - sizeof(Spin) + 1u)) &&
		xrtErrorKind(xrtGetError()) == XERR_ARGUMENT, "wrapping spin storage accepted");
	xrtClearError();
	testRequire(!xrtSpinInit((xspinlock*)((unsigned char*)&Spin + 1u)) &&
		xrtErrorKind(xrtGetError()) == XERR_ARGUMENT, "misaligned spin storage accepted");
	xrtClearError();
	testRequire(xrtSpinInit(&Spin), "spin init failed");

	/* 损坏的状态不能当作忙锁无限等待，也不能被加锁操作覆盖。 */
	xrtAtomic32Store(&Spin.State, 2u, XMEMORY_RELAXED);
	testRequire(!xrtSpinTryLock(&Spin) && xrtErrorKind(xrtGetError()) == XERR_STATE,
		"invalid spin state accepted as busy");
	xrtClearError();
	testRequire(!xrtSpinLock(&Spin) && xrtErrorKind(xrtGetError()) == XERR_STATE,
		"invalid spin state did not fail lock");
	testRequire(xrtAtomic32Load(&Spin.State, XMEMORY_RELAXED) == 2u,
		"invalid spin state overwritten");
	xrtClearError();
	xrtAtomic32Store(&Spin.State, 0u, XMEMORY_RELAXED);

	testRequire(xrtSpinLock(&Spin), "spin lock failed");
	testRequire(!xrtSpinUnit(&Spin), "held spin unit should fail");
	testRequire(xrtErrorKind(xrtGetError()) == XERR_STATE, "held spin unit error mismatch");
	xrtClearError();
	testRequire(xrtSpinUnlock(&Spin), "spin unlock failed");
	testRequire(!xrtSpinUnlock(&Spin), "unlocked spin should reject unlock");
	testRequire(xrtErrorKind(xrtGetError()) == XERR_STATE, "unlocked spin error mismatch");
	xrtClearError();
	testRequire(xrtSpinUnit(&Spin), "spin unit failed");

	pDynamic = xrtSpinCreate();
	testRequire(pDynamic != NULL, "spin create failed");
	testRequire(xrtSpinDestroy(pDynamic), "spin destroy failed");
	printf("[PASS] spin\n");
	return 0;
}
