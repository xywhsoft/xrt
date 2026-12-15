#include "../bench_common.h"

#define XRT_MODULE_MAP
#define XRT_IMPLEMENTATION
#include "../../../single/xrt.h"



/* 自定义策略与默认策略采用相同的哈希和比较，另用固定哈希测试桶链。 */
static uint64 benchMapHash(xbytesview Key, ptr pData)
{
	(void)pData;
	return xrtHash64(Key.Data, Key.Size);
}

static uint64 benchMapCollision(xbytesview Key, ptr pData)
{
	(void)Key;
	(void)pData;
	return 0;
}

static bool benchMapEqual(xbytesview A, xbytesview B, ptr pData)
{
	(void)pData;
	return A.Size == B.Size && memcmp(A.Data, B.Data, A.Size) == 0;
}



/* 键为 32 位整数。命中逐项校验值，未命中也要检查错误槽。 */
static bool benchMapLookup(cstr sName, xmaphash pHash, uint32 iCount, uint32 iQueries)
{
	xmap Map;
	bool bOk = false;

	if ( !xrtMapInit(&Map, sizeof(uint32)) ) return false;
	if ( pHash && !xrtMapSetKeyPolicy(&Map, pHash, benchMapEqual, NULL) ) goto done;
	for ( uint32 i = 0; i < iCount; ++i ) {
		if ( !xrtMapSet(&Map, (xbytesview){ (cbytes)&i, sizeof(i) }, &i) ) goto done;
	}
	for ( uint32 miss = 0; miss <= 1; ++miss ) {
		uint64 iStart = xbenchNowNs();
		for ( uint32 i = 0; i < iQueries; ++i ) {
			uint32 k = (i & (iCount - 1)) + miss * iCount;
			xbytesview Key = { (cbytes)&k, sizeof(k) };
			const uint32* p = (const uint32*)xrtMapConstGet(&Map, Key);
			if ( miss ? p != NULL : (!p || *p != k) ) goto done;
		}
		uint64 iElapsed = xbenchNowNs() - iStart;
		if ( xrtGetError() != NULL ) goto done;
		printf("%s_%s_ns=%.3f\n", sName, miss ? "miss" : "hit", (double)iElapsed / iQueries);
	}
	bOk = xrtMapCount(&Map) == iCount;
done:
	xrtMapUnit(&Map);
	return bOk;
}



int main(int argc, char** argv)
{
	uint32 n = xbenchArgU32(argc, argv, 1, 1500000u);

	xbenchApplyCpuPinFromEnv();
	return n && benchMapLookup("default", NULL, 256, n) &&
		benchMapLookup("custom", benchMapHash, 256, n) &&
		benchMapLookup("collision", benchMapCollision, 16, n / 4 + (n % 4 != 0)) ? 0 : 1;
}
