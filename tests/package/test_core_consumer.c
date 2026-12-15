#include <xrt/core.h>
#include <xrt/memory.h>

#include <string.h>



/* 验证发布库公开符号可以从独立消费者链接并执行。 */
int main(void)
{
	if ( strcmp(xrtVersion(), XRT_VERSION_TEXT) != 0 ) {
		return 1;
	}
	unsigned char* block = (unsigned char*)xrtMalloc(64);
	if ( !block ) return 2;
	block[63] = 73;
	(void)xrtHeapTrim();
	if ( block[63] != 73 ) return 3;
	xrtFree(block);
	(void)xrtHeapTrim();
	return 0;
}
