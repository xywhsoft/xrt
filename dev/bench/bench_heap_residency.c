/* 仅在独立探针的静止点读取私有布局。主线程不使用 XRT 堆。 */
#define XRT_MODULE_MEMORY_STATS
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%s failed\n", #expr); exit(1); } } while (0)

static size_t stride(uint16 c)
{
	return __xrtHeapAlign(__xrtHeapHeaderSize() + __xrtHeapClassCapacity(c));
}

/* 线程缓存与中央链是 span 的子集，不能重复计入后备总量。 */
static void sample(const char* phase, size_t live, const xrt_heap_cache* cache)
{
	size_t spans = 0, slots = 0, bytes = 0;
	size_t local = 0, central = 0, localBytes = 0, centralBytes = 0;
	xmemstats stats;

	xrtMemStatsGet(&stats);
	for (const xrt_heap_span* p = __xrtHeap.Spans; p; p = p->Next) {
		++spans;
		slots += p->BlockCount;
		bytes += __xrtHeapAlign(sizeof(*p)) + stride(p->Class) * p->BlockCount +
			XRT_HEAP_ALIGNMENT - 1;
	}
	for (uint16 c = 0; c < XRT_HEAP_CLASS_COUNT; ++c) {
		size_t count = cache ? cache->Count[c] : 0;
		local += count;
		localBytes += count * stride(c);
		central += __xrtHeap.Classes[c].FreeCount;
		centralBytes += __xrtHeap.Classes[c].FreeCount * stride(c);
	}
	CHECK(slots == live + local + central);
	CHECK(stats.BlockAllocCalls - stats.BlockFreeCalls == live);
	CHECK(stats.BackingReallocCalls == 0);
	printf("%s,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%llu,%llu,%llu\n", phase, live, spans,
		bytes, local, localBytes, central, centralBytes, cache ? sizeof(*cache) : 0,
		(unsigned long long)stats.BackingAllocCalls, (unsigned long long)stats.BackingAllocBytes,
		(unsigned long long)stats.BackingFreeCalls);
}

#if defined(_WIN32) || defined(_WIN64)
static DWORD WINAPI waves(void* arg)
#else
static void* waves(void* arg)
#endif
{
	const size_t count = *(const size_t*)arg;
	ptr* items = calloc(count, sizeof(*items));
	CHECK(items);
	for (unsigned wave = 0; wave < 2; ++wave) {
		for (size_t i = 0; i < count; ++i) {
			size_t n = count == 65536 ? 64 : (1 + i % XRT_HEAP_CLASS_COUNT) * XRT_HEAP_CLASS_STEP;
			items[i] = xrtMalloc(n);
			CHECK(items[i]);
			*(unsigned char*)items[i] = (unsigned char)i;
		}
		xrt_heap_cache* cache = __xrtHeapCacheGet();
		CHECK(cache);
		sample(wave ? "peak2" : "peak1", count, cache);
		for (size_t i = 0; i < count; ++i) {
			CHECK(*(unsigned char*)items[i] == (unsigned char)i);
			xrtFree(items[i]);
		}
		sample(wave ? "idle2" : "idle1", 0, cache);
	}
	free(items);
	return 0;
}

int main(int argc, char** argv)
{
	size_t count = 65536;
	if (argc == 2 && !strcmp(argv[1], "classes")) count = XRT_HEAP_CLASS_COUNT * 32;
	else CHECK(argc == 1);
	xrtMemStatsEnable(true);
	puts("phase,live,spans,span_bytes,local_slots,local_bytes,central_slots,central_bytes,"
		"cache_metadata,backing_allocs,backing_bytes,backing_frees");
	#if defined(_WIN32) || defined(_WIN64)
		HANDLE thread = CreateThread(NULL, 0, waves, &count, 0, NULL);
		CHECK(thread && WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0);
		CHECK(CloseHandle(thread));
	#else
		pthread_t thread;
		CHECK(pthread_create(&thread, NULL, waves, &count) == 0);
		CHECK(pthread_join(thread, NULL) == 0);
	#endif
	sample("exit", 0, NULL);
	return 0;
}
