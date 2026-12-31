#include "../internal/xrt_net_buffer.h"



#if defined(XRT_FEATURE_NET_FRAME_LENGTH)

#define XRT_NET_LENGTH_GUARD UINT32_C(0x4C454E47)



/* 报告长度字段无法形成合法本机帧长度。 */
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)
__attribute__((cold))
#endif
static xnetframestatus __xrtNetLengthError(
	xerrkind Kind,
	xneterror Code,
	cstr sMessage
)
{
	__xrtNetSetError(Kind, Code, "length frame", sMessage, 0);
	return XNET_FRAME_ERROR;
}



/* 初始化常见的四字节网络序 payload 长度前缀。 */
XRT_API void xrtNetLengthConfigInit(xnetlengthconfig* pConfig)
{
	if ( pConfig == NULL ) {
		return;
	}
	memset(pConfig, 0, sizeof(*pConfig));
	pConfig->LengthSize = 4;
	pConfig->Strip = 4;
	pConfig->MaxFrame = 1024u * 1024u;
	pConfig->Order = XNET_FRAME_BIG_ENDIAN;
}



/* 预先拒绝字段末端溢出、非法字节序和无效硬上限。 */
XRT_API bool xrtNetLengthInit(
	xnetlengthframer* pFramer,
	const xnetlengthconfig* pConfig
)
{
	xnetlengthframer Next;

	if ( (pFramer == NULL) || (pConfig == NULL) ||
		 (pConfig->LengthSize == 0) || (pConfig->LengthSize > 8) ||
		 (pConfig->LengthSize > pConfig->MaxFrame) ||
		 (pConfig->LengthOffset > pConfig->MaxFrame - pConfig->LengthSize) ||
		 (pConfig->Strip > pConfig->MaxFrame) ||
		 ((pConfig->Order != XNET_FRAME_BIG_ENDIAN) &&
		  (pConfig->Order != XNET_FRAME_LITTLE_ENDIAN)) ) {
		__xrtNetSetError(XERR_ARGUMENT, XNET_ERROR_FRAME_CONFIG,
			"length frame", "invalid length frame configuration", 0);
		return false;
	}
	memset(&Next, 0, sizeof(Next));
	Next.Config = *pConfig;
	Next.Guard = XRT_NET_LENGTH_GUARD;
	*pFramer = Next;
	return true;
}



/* 字段收齐后再进入跨块解码，避免短输入也承担完整解码的寄存器保存开销。 */
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)
__attribute__((noinline))
#endif
static xnetframestatus __xrtNetLengthDecode(
	const xnetlengthconfig* pConfig, const xnetbuf* pInput,
	xnetframe* pFrame, size_t iFieldEnd
)
{
	size_t iWidth = pConfig->LengthSize;
	uint64 iDeclared = 0;
	size_t iOffset = pConfig->LengthOffset;
	size_t iRead = 0;
	for ( const xnetblock* pBlock = pInput->Head; iRead < iWidth;
			pBlock = pBlock->Next ) {
		if ( (pBlock == NULL) || (pBlock->Class == XRT_NET_BLOCK_FILE) ||
			 (pBlock->Begin > pBlock->End) ) {
			return __xrtNetLengthError(XERR_STATE,
				XNET_ERROR_FRAME_STATE, "length field is outside the input");
		}
		size_t iSize = pBlock->End - pBlock->Begin;
		if ( iOffset >= iSize ) {
			iOffset -= iSize;
			continue;
		}
		cbytes pData = __xrtNetBlockData(pBlock) + pBlock->Begin;
		if ( pConfig->Order == XNET_FRAME_BIG_ENDIAN ) {
			do {
				iDeclared = (iDeclared << 8u) | pData[iOffset++];
				iRead++;
			} while ( iRead < iWidth && iOffset < iSize );
		} else {
			do {
				iDeclared |= (uint64)pData[iOffset++] << (iRead * 8u);
				iRead++;
			} while ( iRead < iWidth && iOffset < iSize );
		}
		iOffset = 0;
	}

	if ( iDeclared > (UINT64_MAX - (uint64)iFieldEnd) ) {
		return __xrtNetLengthError(XERR_RANGE,
			XNET_ERROR_FRAME_LENGTH, "declared frame length overflows");
	}
	uint64 iFrame = (uint64)iFieldEnd + iDeclared;
	if ( pConfig->Adjustment >= 0 ) {
		uint64 iAdjustment = (uint64)pConfig->Adjustment;

		if ( iFrame > (UINT64_MAX - iAdjustment) ) {
			return __xrtNetLengthError(XERR_RANGE,
				XNET_ERROR_FRAME_LENGTH, "adjusted frame length overflows");
		}
		iFrame += iAdjustment;
	} else {
		uint64 iAdjustment = 0u - (uint64)pConfig->Adjustment;

		if ( iFrame < iAdjustment ) {
			return __xrtNetLengthError(XERR_VALUE,
				XNET_ERROR_FRAME_LENGTH, "adjusted frame length is negative");
		}
		iFrame -= iAdjustment;
	}
	if ( (iFrame > SIZE_MAX) || (iFrame < iFieldEnd) || (pConfig->Strip > iFrame) ) {
		return __xrtNetLengthError(XERR_RANGE,
			XNET_ERROR_FRAME_LENGTH, "length frame boundaries are invalid");
	}
	if ( iFrame > pConfig->MaxFrame ) {
		return __xrtNetLengthError(XERR_RANGE,
			XNET_ERROR_FRAME_LIMIT, "frame exceeds configured limit");
	}
	if ( pInput->Size < (size_t)iFrame ) {
		return XNET_FRAME_MORE;
	}
	pFrame->PayloadOffset = pConfig->Strip;
	pFrame->PayloadSize = (size_t)iFrame - pConfig->Strip;
	pFrame->FrameSize = (size_t)iFrame;
	pFrame->Declared = iDeclared;
	return XNET_FRAME_READY;
}



/* 验证字段范围，收到完整长度字段后再解析。 */
XRT_API xnetframestatus xrtNetLengthNext(
	const xnetlengthframer* pFramer,
	const xnetbuf* pInput,
	xnetframe* pFrame
)
{
	if ( (pFramer == NULL) || (pInput == NULL) || (pFrame == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return XNET_FRAME_ERROR;
	}
	const xnetlengthconfig* pConfig = &pFramer->Config;
	if ( (pFramer->Guard != XRT_NET_LENGTH_GUARD) ||
		 (pConfig->LengthSize == 0) || (pConfig->LengthSize > 8) ||
		 (pConfig->LengthOffset > SIZE_MAX - pConfig->LengthSize) ) {
		return __xrtNetLengthError(XERR_STATE,
			XNET_ERROR_FRAME_STATE, "invalid length framer state");
	}
	memset(pFrame, 0, sizeof(*pFrame));
	size_t iFieldEnd = pConfig->LengthOffset + pConfig->LengthSize;
	return pInput->Size < iFieldEnd ? XNET_FRAME_MORE :
		__xrtNetLengthDecode(pConfig, pInput, pFrame, iFieldEnd);
}



#undef XRT_NET_LENGTH_GUARD

#endif
