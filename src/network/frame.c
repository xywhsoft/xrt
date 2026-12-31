#include "../internal/xrt_net.h"



#if defined(XRT_FEATURE_NET_FRAME)

/* 校验 payload 与帧边界，返回完整帧长度，失败返回 0。 */
static size_t __xrtNetFrameSize(
	const xnetbuf* pInput,
	const xnetframe* pFrame
)
{
	if ( (pInput == NULL) || (pFrame == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return 0;
	}
	if ( (pFrame->FrameSize == 0) ||
		 (pFrame->PayloadOffset > pFrame->FrameSize) ||
		 (pFrame->PayloadSize >
			(pFrame->FrameSize - pFrame->PayloadOffset)) ||
		 (pFrame->FrameSize > pInput->Size) ) {
		__xrtNetSetError(XERR_STATE, XNET_ERROR_FRAME_STATE,
			"frame", "frame is outside the current input", 0);
		return 0;
	}
	return pFrame->FrameSize;
}



/* 复用网络缓冲的跨块 Peek，并允许调用方按容量读取前缀。 */
XRT_API size_t xrtNetFrameCopy(
	const xnetbuf* pInput,
	const xnetframe* pFrame,
	void* pOutput,
	size_t iCapacity
)
{
	size_t iCopy;

	if ( (pOutput == NULL) && (iCapacity != 0) ) {
		__xrtErrorSetInvalidArgument();
		return 0;
	}
	if ( !__xrtNetFrameSize(pInput, pFrame) ) {
		return 0;
	}
	iCopy = pFrame->PayloadSize;
	if ( iCopy > iCapacity ) {
		iCopy = iCapacity;
	}
	if ( iCopy == 0 ) {
		return 0;
	}
	return xrtNetBufPeek(
		pInput, pFrame->PayloadOffset, pOutput, iCopy
	);
}



/* 拒绝当前输入已无法容纳的帧，避免把输入尾部静默截断。 */
XRT_API bool xrtNetFrameConsume(
	xnetbuf* pInput,
	const xnetframe* pFrame
)
{
	/* 释放块时，回调可能已经复用帧描述所在的内存。 */
	size_t iSize = __xrtNetFrameSize(pInput, pFrame);
	return iSize && xrtNetBufConsume(pInput, iSize) == iSize;
}

#endif
