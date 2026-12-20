#ifndef XRT_INTERNAL_STRING_H
#define XRT_INTERNAL_STRING_H

#include "xrt_internal.h"



#if defined(XRT_FEATURE_STRING)

enum { XRT_STR_LONG_MIN = 8 };



/* 在已经检查过的非空剩余区间内查找字节。 */
static inline size_t __xrtStrFindByte(xstrview Text, unsigned char iByte, size_t iStart)
{
	cstr sFound = (cstr)memchr(Text.Data + iStart, iByte, Text.Size - iStart);

	return sFound ? (size_t)(sFound - Text.Data) : XRT_NPOS;
}



size_t __xrtStrNextLong(xstrview Text, xstrview Part, size_t iStart,
	uint32 arrShift[256]);



/* 替换和一次性拆分从零开始，后续查找使用同一张表。 */
static inline size_t __xrtStrNextMatch(xstrview Text, xstrview Part,
	size_t iStart, uint32 arrShift[256])
{
	if ( Part.Size == 1 ) return __xrtStrFindByte(Text, (unsigned char)Part.Data[0], iStart);
	return Part.Size < XRT_STR_LONG_MIN ? xrtStrFind(Text, Part, iStart) :
		__xrtStrNextLong(Text, Part, iStart, arrShift);
}



/* 向新分配的结果循环写入指定字节数，非空输出要求非空填充串。 */
void __xrtStrWriteFill(str sOutput, size_t iSize, xstrview Fill);



/* 判断一个字节是否属于 XRT 统一的 ASCII 空白集合。 */
static inline bool __xrtStrAsciiSpace(unsigned char iByte)
{
	return (iByte == (unsigned char)' ') || (iByte == (unsigned char)'\t') ||
		(iByte == (unsigned char)'\r') || (iByte == (unsigned char)'\n') ||
		(iByte == (unsigned char)'\v') || (iByte == (unsigned char)'\f');
}



/* 检查字符串视图的指针与长度组合是否合法。 */
static inline bool __xrtStrViewValid(xstrview Text)
{
	if ( (Text.Data == NULL) && (Text.Size != 0) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	return true;
}



/* 返回 ASCII 小写字节，不受进程区域设置影响。 */
static inline unsigned char __xrtStrAsciiLower(unsigned char iByte)
{
	if ( (iByte >= (unsigned char)'A') && (iByte <= (unsigned char)'Z') ) {
		return (unsigned char)(iByte + ((unsigned char)'a' - (unsigned char)'A'));
	}
	return iByte;
}



/* 设置字符串模块的结构化值错误。 */
static inline void __xrtStrSetValueError(int32 iCode, cstr sOperation, cstr sMessage)
{
	xerrordesc tDesc;
	xerror* pError;

	memset(&tDesc, 0, sizeof(tDesc));
	tDesc.Kind = XERR_VALUE;
	tDesc.Domain = "xrt.string";
	tDesc.Code = iCode;
	tDesc.Operation = sOperation;
	tDesc.Message = sMessage;
	pError = xrtErrorBuild(&tDesc);
	if ( pError != NULL ) {
		__xrtErrorSetOwned(pError);
	}
}

#endif

#endif
