#include "../test.h"



/* 生成可重复的伪随机测试数据。 */
static uint32 testNext(uint32* pState)
{
	uint32 iValue = *pState;

	iValue ^= iValue << 13u;
	iValue ^= iValue >> 17u;
	iValue ^= iValue << 5u;
	*pState = iValue;
	return iValue;
}



/* 使用完整二维动态规划计算短 ASCII 文本的参考距离。 */
static size_t testDistance(cstr sLeft, size_t iLeftSize,
	cstr sRight, size_t iRightSize)
{
	size_t arrDistance[97][97];

	for ( size_t i = 0; i <= iLeftSize; i++ ) {
		arrDistance[i][0] = i;
	}
	for ( size_t j = 0; j <= iRightSize; j++ ) {
		arrDistance[0][j] = j;
	}
	for ( size_t i = 1; i <= iLeftSize; i++ ) {
		for ( size_t j = 1; j <= iRightSize; j++ ) {
			size_t iDelete = arrDistance[i - 1u][j] + 1u;
			size_t iInsert = arrDistance[i][j - 1u] + 1u;
			size_t iReplace = arrDistance[i - 1u][j - 1u] +
				(sLeft[i - 1u] == sRight[j - 1u] ? 0u : 1u);
			size_t iValue = iDelete < iInsert ? iDelete : iInsert;

			if ( iReplace < iValue ) {
				iValue = iReplace;
			}
			arrDistance[i][j] = iValue;
		}
	}
	return arrDistance[iLeftSize][iRightSize];
}



/* 按符号一一映射到 1 到 4 字节的标量，包含相同首字节或尾字节的不同标量。 */
static xstrview testEncode(const char* pInput, size_t n, char* pOut)
{
	static const char* const tokens[] = { "a", "é", "天", "😀", "😁" };
	size_t used = 0;
	for ( size_t i = 0; i < n; ++i ) {
		const char* token = tokens[pInput[i] - 'a'];
		size_t size = strlen(token);
		memcpy(pOut + used, token, size);
		used += size;
	}
	return (xstrview){ pOut, used };
}



/* 随机交叉验证精确距离和全部小阈值带状路径。 */
int main(void)
{
	char arrLeft[16];
	char arrRight[16];
	char encodedLeft[64], encodedRight[64];
	uint32 iState = UINT32_C(0x51A17EED);

	for ( size_t iRound = 0; iRound < 200000u; iRound++ ) {
		size_t iLeftSize = testNext(&iState) % (sizeof(arrLeft) + 1u);
		size_t iRightSize = testNext(&iState) % (sizeof(arrRight) + 1u);
		size_t iExpected;
		xstrview Left;
		xstrview Right;

		for ( size_t i = 0; i < iLeftSize; i++ ) {
			arrLeft[i] = (char)('a' + (testNext(&iState) % 5u));
		}
		for ( size_t i = 0; i < iRightSize; i++ ) {
			arrRight[i] = (char)('a' + (testNext(&iState) % 5u));
		}
		Left = (xstrview){ arrLeft, iLeftSize };
		Right = (xstrview){ arrRight, iRightSize };
		if ( iRound >= 100000u ) {
			Left = testEncode(arrLeft, iLeftSize, encodedLeft);
			Right = testEncode(arrRight, iRightSize, encodedRight);
		}
		iExpected = testDistance(arrLeft, iLeftSize, arrRight, iRightSize);
		testRequire(xrtUtf8Distance(Left, Right, XRT_NPOS) == iExpected,
			"random exact Unicode distance mismatch");
		for ( size_t iLimit = 0; iLimit <= 6u; iLimit++ ) {
			size_t iActual = xrtUtf8Distance(Left, Right, iLimit);
			size_t iLimited = iExpected <= iLimit ? iExpected : XRT_NPOS;

			testRequire(iActual == iLimited,
				"random limited Unicode distance mismatch");
		}
	}
	/* 跨越多轮带状检查，覆盖刚好命中阈值和刚好超限的长输入。 */
	for ( size_t n = 31; n <= 96; ++n ) {
		char a[96], b[96];
		memset(a, 'a', n);
		for ( size_t i = 0; i < n; ++i ) b[i] = (i % 7 == 0 || i + 1 == n) ? 'b' : 'a';
		size_t d = testDistance(a, n, b, n);
		xstrview left = { a, n }, right = { b, n };
		testRequire(xrtUtf8Distance(left, right, d) == d &&
			xrtUtf8Distance(left, right, d - 1) == XRT_NPOS, "band cutoff boundary");
		memset(b, 'b', n);
		testRequire(xrtUtf8Distance(left, right, 2) == XRT_NPOS, "exhausted distance band");
	}
	printf("[PASS] unicode-distance-property\n");
	return 0;
}
