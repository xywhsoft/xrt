/* 默认用小上限覆盖零槽及非整批上限，构建器可另传 0 或更大预算。 */
#ifndef XRT_HEAP_CACHE_BYTES
#define XRT_HEAP_CACHE_BYTES 32768
#endif
#ifndef XRT_HEAP_TRIM_ON_THREAD_EXIT
#define XRT_HEAP_TRIM_ON_THREAD_EXIT 1
#endif
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"

int main(void)
{
	ptr slots[40];
	size_t bound = 0;
	__xrtHeapEnsure();
	for (size_t n = 0; n <= 4096; ++n) {
		uint16 expected = n > 1024 ? XRT_HEAP_CLASS_BACKING : (uint16)(n ? (n + 15) / 16 - 1 : 0);
		if (__xrtHeapClass(n) != expected) return 6;
	}
	if (__xrtHeapClass(SIZE_MAX) != XRT_HEAP_CLASS_BACKING) return 7;
	for (uint16 c = 0; c < XRT_HEAP_CLASS_COUNT; ++c) {
		size_t size = (c + 1u) * XRT_HEAP_CLASS_STEP;
		for (size_t j = 0; j < 40; ++j) {
			slots[j] = xrtMalloc(size);
			if (!slots[j]) return 1;
		}
		for (size_t j = 0; j < 40; ++j) xrtFree(slots[j]);
		size_t stride = __xrtHeapAlign(__xrtHeapHeaderSize() + __xrtHeapClassCapacity(c));
		size_t expected = (uint64)XRT_HEAP_CACHE_BYTES / XRT_HEAP_CLASS_COUNT / stride;
		if (expected > XRT_HEAP_CACHE_LIMIT) expected = XRT_HEAP_CACHE_LIMIT;
		if (__xrtHeap.CacheLimit[c] != expected) return 2;
		bound += expected * stride;
	}
	if (bound > (uint64)XRT_HEAP_CACHE_BYTES) return 3;
	if (bound) {
		xrt_heap_cache* cache = __xrtHeapCacheGet();
		if (!cache) return 4;
		for (uint16 c = 0; c < XRT_HEAP_CLASS_COUNT; ++c) {
			if (cache->Count[c] > __xrtHeap.CacheLimit[c]) return 5;
		}
	}
	#if XRT_HEAP_TRIM_ENABLED
		/* 保留一个活动槽，其余槽分别在本地和中央链，跨两次扫描再回收。 */
		unsigned char* live = xrtMalloc(64);
		if (!live) return 8;
		live[63] = 73;
		__xrtHeapTrimCentral();
		if (live[63] != 73) return 9;
		if (bound) {
			xrt_heap_cache* cache = __xrtHeapCacheGet();
			for (uint16 c = 0; c < XRT_HEAP_CLASS_COUNT; ++c) __xrtHeapCacheDrain(cache, c, 0);
		}
		__xrtHeapTrimCentral();
		if (!__xrtHeap.Spans || __xrtHeap.Spans->Next || live[63] != 73) return 10;
		xrtFree(live);
		if (bound) __xrtHeapCacheDrain(__xrtHeapCacheGet(), __xrtHeapClass(64), 0);
		__xrtHeapTrimCentral();
		if (__xrtHeap.Spans) return 11;
		for (uint16 c = 0; c < XRT_HEAP_CLASS_COUNT; ++c)
			if (__xrtHeap.Classes[c].Free || __xrtHeap.Classes[c].FreeCount) return 12;
	#endif
	return 0;
}
