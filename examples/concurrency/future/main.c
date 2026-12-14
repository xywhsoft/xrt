#include <stdio.h>
#include <xrt.h>



/*
 * 范例：concurrency/future —— Future/Promise：完成与借用值读取
 * ----------------------------------------------------------------
 * 演示 API：
 *   Promise 完成入口（发布值）
 *   Future 等待 + 借用值读取
 * 模块宏：XRT_MODULE_FUTURE
 * 从仓库根目录运行 python tools/build.py --compiler gcc --suite future
 * 预期输出：
 *   future value: 42
 *
 * 一对角色：Promise 是"写端"（生产者完成它），
 *   Future 是"读端"（消费者等待它）——值 42 经
 *   发布→等待→借用读取完成一次异步交付。
 */


/* Future/Promise 基础示例直接完成并读取一个借用值。 */
int main(void)
{
	xfuture* pFuture = NULL;
	xpromise* pPromise;
	xfutureresult Result;
	int iStatus = 1;
	int iValue = 42;

	pPromise = xrtPromiseCreate(&pFuture, NULL);
	if ( (pPromise == NULL) || !xrtPromiseResolve(pPromise, &iValue) ) {
		goto cleanup;
	}
	if ( xrtFutureWait(pFuture) != XWAIT_OK ) {
		goto cleanup;
	}
	if ( !xrtFutureResult(pFuture, &Result) || Result.State != XFUTURE_RESOLVED ) {
		goto cleanup;
	}
	/* 成功也可以没有载荷。在释放 Future 前使用借用值。 */
	if ( Result.Value != NULL ) {
		printf("future value: %d\n", *(const int*)Result.Value);
	} else {
		puts("future completed without a value");
	}
	iStatus = 0;
cleanup:
	xrtPromiseDestroy(pPromise);
	xrtFutureDestroy(pFuture);
	return iStatus;
}
