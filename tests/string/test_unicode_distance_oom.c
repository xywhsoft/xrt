#include "../test_allocator.h"



/* 验证编辑距离分配失败和无需分配的阈值快路径。 */
int main(void)
{
	testRequire(testInstallFailAllocator(), "failure allocator install failed");
	testRequire(xrtUtf8Distance(XRT_STR_LITERAL("abcd"), XRT_STR_LITERAL("abce"),
		XRT_NPOS) == XRT_NPOS, "distance OOM must fail");
	testRequire(xrtErrorKind(xrtGetError()) == XERR_MEMORY,
		"distance OOM error mismatch");
	xrtClearError();
	testRequire(xrtUtf8Distance(XRT_STR_LITERAL("abcdefgh"), XRT_STR_LITERAL("a"),
		2) == XRT_NPOS, "distance limit fast path mismatch");
	testRequire(xrtUtf8Distance(XRT_STR_LITERAL("你😀"), XRT_STR_LITERAL("你a😀"), 1) == 1 &&
		xrtUtf8Distance(XRT_STR_LITERAL("你😀"), XRT_STR_LITERAL("你😀"), XRT_NPOS) == 0 &&
		xrtUtf8Similarity(XRT_STR_LITERAL("你a😀b"), XRT_STR_LITERAL("你😀b")) == 0.75,
		"common UTF-8 affixes should need no workspace");
	testRequire(xrtUtf8Distance(XRT_STR_LITERAL("a\0😀"), XRT_STR_LITERAL("a\0😁"), 0) == XRT_NPOS &&
		xrtUtf8Distance(XRT_STR_LITERAL("x"), XRT_STR_LITERAL("中"), 0) == XRT_NPOS &&
		xrtUtf8Distance(XRT_STR_LITERAL("😀"), XRT_STR_LITERAL("😀"), 0) == 0,
		"zero limit must compare validated bytes without allocating");
	testRequire(xrtGetError() == NULL, "distance limit fast path set an error");
	printf("[PASS] unicode-distance-oom\n");
	return 0;
}
