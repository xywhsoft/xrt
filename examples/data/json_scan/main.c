#include <stdio.h>
#include <xrt.h>

/* XRT_MODULE_JSON_SCAN
 * 从仓库根目录运行 python tools/build.py --compiler gcc --suite json_scan
 * 读取数组首个数字的原文，保留超出 uint64 范围的十进制数字。 */
static xjsonvisitaction exampleNumber(const xjsonscanevent* pEvent, ptr pData)
{
	if ( pEvent->Type == XJSON_SCAN_NUMBER && pEvent->Depth == 1 &&
		!pEvent->HasName && pEvent->Index == 0 ) {
		*(xstrview*)pData = pEvent->Raw;
	}
	return XJSON_VISIT_NEXT;
}

int main(void)
{
	xstrview Input = XRT_STR_LITERAL("[18446744073709551616, 2]");
	xstrview Number = {0};
	xjsonreadconfig Config;

	xrtJsonReadConfigInit(&Config);
	if ( xrtJsonScan(Input, &Config, exampleNumber, &Number) != XJSON_VISIT_DONE ||
		Number.Size == 0 ) {
		return 1;
	}
	/* 只有完整文档通过验证后才输出。Number 借用仍有效的输入，末尾没有独立的零。 */
	if ( fwrite(Number.Data, 1, Number.Size, stdout) != Number.Size ) {
		return 1;
	}
	return putchar('\n') == EOF;
}
