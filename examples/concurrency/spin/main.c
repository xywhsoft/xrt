#include <xrt.h>

#include <stdio.h>



/*
 * 自旋锁适合保护计数器更新等短操作。等待时会消耗 CPU，持锁期间应避免阻塞。
 * 在仓库根目录使用单头文件编译（Windows）：
 *   gcc -O2 -DXRT_IMPLEMENTATION -DXRT_MODULE_SPIN -I single examples/concurrency/spin/main.c -o spin.exe
 * 预期输出：
 *   counter=1
 *   heap try=0/1 destroy ok
 */


/* 展示栈上短临界区锁的生命周期。 */
int main(void)
{
	xspinlock Spin;
	uint64 iCounter = 0u;

	if ( !xrtSpinInit(&Spin) ) {
		return 1;
	}
	if ( !xrtSpinLock(&Spin) ) {
		return 2;
	}
	iCounter++;
	if ( !xrtSpinUnlock(&Spin) || !xrtSpinUnit(&Spin) ) {
		return 3;
	}
	printf("counter=%llu\n", (unsigned long long)iCounter);

	/* 清除旧错误后，区分锁忙和参数或状态异常。 */
	{
		xspinlock* pHeap = xrtSpinCreate();

		if ( pHeap == NULL ) {
			return 4;
		}
		xrtClearError();
		if ( !xrtSpinLock(pHeap) ||
			xrtSpinTryLock(pHeap) || xrtGetError() != NULL ||
			!xrtSpinUnlock(pHeap) ||
			!xrtSpinTryLock(pHeap) ||
			!xrtSpinUnlock(pHeap) ||
			!xrtSpinDestroy(pHeap) ) {
			return 5;
		}
	}
	printf("heap try=0/1 destroy ok\n");
	return 0;
}
