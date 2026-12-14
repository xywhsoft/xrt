#define XRT_MODULE_THREAD
#define XRT_MODULE_ATOMIC
#define XRT_MODULE_TIME
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%s failed\n", #expr); exit(1); } } while (0)

typedef struct {
	uint32 Count;
	size_t Size;
	double End;
	uint64 Sum;
	xallocationbudget* Budget;
} worker;

static xatomic32 Ready, Start;

/* Size 为零时轮换 64 个活动块，覆盖池化边界及底层分配。 */
static int32 run(ptr arg)
{
	static const size_t sizes[] = {8,16,24,32,48,64,80,96,128,160,256,384,512,1024,1025,4096};
	worker* w = arg;
	ptr live[64] = {0};
	uint32 random = 17;
	uint64 sum = 0;
	xallocationscope scope = {0};

	if (w->Budget) CHECK(xrtAllocationBudgetEnter(w->Budget, &scope));

	for (unsigned i = 0; i < 256; ++i) {
		ptr p = xrtMalloc(w->Size ? w->Size : sizes[i % 16]);
		CHECK(p);
		xrtFree(p);
	}
	xrtAtomic32FetchAdd(&Ready, 1, XMEMORY_RELEASE);
	while (!xrtAtomic32Load(&Start, XMEMORY_ACQUIRE)) xrtThreadYield();
	for (uint32 i = 0; i < w->Count; ++i) {
		size_t n = w->Size;
		if (!n) {
			random = random * 1664525u + 1013904223u;
			n = sizes[random >> 28];
			xrtFree(live[i % 64]);
		}
		ptr p = xrtMalloc(n);
		CHECK(p);
		volatile unsigned char* bytes = p;
		bytes[0] = (unsigned char)i;
		bytes[n-1] = (unsigned char)(255u - i);
		sum += bytes[0] + bytes[n-1];
		if (w->Size) xrtFree(p);
		else live[i % 64] = p;
	}
	if (!w->Size) for (unsigned i = 0; i < 64; ++i) xrtFree(live[i]);
	w->End = xrtTimer();
	w->Sum = sum;
	if (w->Budget) CHECK(xrtAllocationBudgetLeave(&scope));
	return 0;
}

enum budgetMode { NONE, PRIVATE_BUDGET, SHARED_BUDGET };

static void measure(const char* name, size_t size, uint32 threads, uint32 count, enum budgetMode mode)
{
	xthread* handles[8];
	worker workers[8] = {0};

	xrtAtomic32Init(&Ready, 0);
	xrtAtomic32Init(&Start, 0);
	for (uint32 i = 0; i < threads; ++i) {
		if (mode == SHARED_BUDGET && i) workers[i].Budget = workers[0].Budget;
		else if (mode != NONE) CHECK(xrtAllocationBudgetCreate(64 * threads, &workers[i].Budget));
		workers[i].Size = size;
		workers[i].Count = count;
		handles[i] = xrtThreadCreate(run, &workers[i], 0);
		CHECK(handles[i]);
	}
	while (xrtAtomic32Load(&Ready, XMEMORY_ACQUIRE) != threads) xrtThreadYield();
	double start = xrtTimer(), end = start;
	xrtAtomic32Store(&Start, 1, XMEMORY_RELEASE);
	for (uint32 i = 0; i < threads; ++i) {
		CHECK(xrtThreadWait(handles[i]) == XWAIT_OK);
		xrtThreadDestroy(handles[i]);
		CHECK(workers[i].Sum == (uint64)count * 255);
		if (end < workers[i].End) end = workers[i].End;
	}
	CHECK(end > start);
	for (uint32 i = 0; i < threads && mode != NONE; ++i) {
		xallocationbudgetinfo info = {0};
		info.Size = sizeof(info);
		CHECK(xrtAllocationBudgetInfo(workers[i].Budget, &info));
		CHECK(info.PeakBytes && info.PeakBytes <= info.Limit && !info.LiveBytes &&
			!info.LiveCount && !info.Rejections);
		xrtAllocationBudgetFree(workers[i].Budget);
		if (mode == SHARED_BUDGET) break;
	}
	printf("%s_%u=%.0f\n", name, (unsigned)threads, (double)count * threads / (end - start));
}

int main(int argc, char** argv)
{
	uint32 count = argc > 1 ? (uint32)strtoul(argv[1], NULL, 10) : 240000u;
	CHECK(count >= 64 && count <= 10000000);
	for (uint32 t = 1; t <= 8; t *= 8) {
		uint32 n = t == 1 ? count * 10 : count;
		measure("heap64", 64, t, n, NONE);
		measure("heap1024", 1024, t, n, NONE);
		measure("heap1025", 1025, t, n, NONE);
		measure("mixed", 0, t, n, NONE);
		measure("private64", 64, t, n / 2, PRIVATE_BUDGET);
		measure("shared64", 64, t, n / 2, SHARED_BUDGET);
	}
	return 0;
}
