#include "../test.h"



/* 可切换故障点的分配器用于验证失败原子性。 */
typedef struct test_net_alloc {
	size_t Calls;
	size_t FailAt;
} test_net_alloc;



/* 在指定调用点失败，其余请求使用 C 运行库。 */
static ptr testNetAlloc(ptr pContext, size_t iSize)
{
	test_net_alloc* pState = (test_net_alloc*)pContext;

	pState->Calls++;
	if ( pState->Calls == pState->FailAt ) {
		return NULL;
	}
	return malloc(iSize);
}



/* 重分配遵循同一个故障计数。 */
static ptr testNetRealloc(ptr pContext, ptr pMemory, size_t iSize)
{
	test_net_alloc* pState = (test_net_alloc*)pContext;

	pState->Calls++;
	if ( pState->Calls == pState->FailAt ) {
		return NULL;
	}
	return realloc(pMemory, iSize);
}



/* 释放成功分配的测试内存。 */
static void testNetFree(ptr pContext, ptr pMemory)
{
	(void)pContext;
	free(pMemory);
}



/* OOM 必须保持追加和 Pullup 的逻辑内容不变。 */
int main(void)
{
	test_net_alloc State = { 0, SIZE_MAX };
	xallocator Allocator;
	xnetbuf Buffer;
	xnetspan Span;
	xnetwspan Write;
	char sOutput[16] = { 0 };
	char aLarge[4096];
	char aLeft[800];
	char aRight[800];

	Allocator.Context = &State;
	Allocator.Alloc = testNetAlloc;
	Allocator.Realloc = testNetRealloc;
	Allocator.Free = testNetFree;
	testRequire(xrtSetAllocator(&Allocator),
		"network OOM allocator install failed");
	testRequire(xrtNetBufInit(&Buffer, NULL),
		"network OOM buffer init failed");
	/* 留下四字节尾部空间，跨块追加失败时不能提前写入。 */
	testRequire(xrtNetBufReserve(&Buffer, 8, &Write) && Write.Size == 8,
		"network OOM baseline reserve failed");
	memcpy(Write.Data, "base", 4);
	testRequire(xrtNetBufCommit(&Buffer, 4), "network OOM baseline commit failed");

	memset(aLarge, 'x', sizeof(aLarge));
	State.FailAt = State.Calls + 1;
	testRequire(!xrtNetBufAppend(&Buffer, aLarge, sizeof(aLarge)),
		"network buffer append unexpectedly survived OOM");
	testRequire((xrtNetBufSize(&Buffer) == 4) &&
		(xrtNetBufPeek(&Buffer, 0, sOutput, sizeof(sOutput)) == 4) &&
		(memcmp(sOutput, "base", 4) == 0),
		"failed network buffer append changed contents");
	testRequire(xrtErrorKind(xrtGetError()) == XERR_MEMORY,
		"network buffer append OOM error mismatch");

	State.FailAt = SIZE_MAX;
	testRequire(xrtNetBufAppend(&Buffer, "123456", 6) && xrtNetBufSpanCount(&Buffer) == 2 &&
		xrtNetBufRead(&Buffer, sOutput, sizeof(sOutput)) == 10 &&
		!memcmp(sOutput, "base123456", 10), "retry after split append failure changed data");
	xrtNetBufClear(&Buffer);
	/* 复用有读偏移的首块，合并到尾块中间时不应请求新内存。 */
	testRequire(xrtNetBufReserve(&Buffer, 12, &Write), "pullup head reserve failed");
	memcpy(Write.Data, "xxhead", 6);
	testRequire(xrtNetBufCommit(&Buffer, 6) && xrtNetBufConsume(&Buffer, 2) == 2 &&
		xrtNetBufAppendBorrow(&Buffer, "123", 3) && xrtNetBufAppendBorrow(&Buffer, "456tail", 7),
		"pullup head setup failed");
	State.FailAt = State.Calls + 1;
	testRequire(xrtNetBufPullup(&Buffer, 10, &Span) && Span.Size == 10 &&
		!memcmp(Span.Data, "head123456", 10) && State.Calls < State.FailAt &&
		xrtNetBufSpanCount(&Buffer) == 2 && xrtNetBufRead(&Buffer, sOutput, sizeof(sOutput)) == 14 &&
		!memcmp(sOutput, "head123456tail", 14), "pullup failed to reuse head capacity");
	State.FailAt = SIZE_MAX;

	memset(aLeft, 'L', sizeof(aLeft));
	memset(aRight, 'R', sizeof(aRight));
	testRequire(xrtNetBufAppendBorrow(&Buffer, aLeft, sizeof(aLeft)) &&
		xrtNetBufAppendBorrow(&Buffer, aRight, sizeof(aRight)),
		"network pullup OOM setup failed");
	State.FailAt = State.Calls + 1;
	testRequire(!xrtNetBufPullup(&Buffer, 1200, &Span),
		"network buffer pullup unexpectedly survived OOM");
	testRequire((xrtNetBufSize(&Buffer) == 1600) &&
		(xrtNetBufPeek(&Buffer, 796, sOutput, sizeof(sOutput)) == sizeof(sOutput)) &&
		(memcmp(sOutput, "LLLLRRRRRRRRRRRR", sizeof(sOutput)) == 0),
		"failed network buffer pullup changed contents");
	State.FailAt = SIZE_MAX;
	xrtNetBufClear(&Buffer);
	return 0;
}
