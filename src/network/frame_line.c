#include "../internal/xrt_net_buffer.h"



#if defined(XRT_FEATURE_NET_FRAME_LINE)

#define XRT_NET_LINE_GUARD UINT32_C(0x4C494E45)



/* 初始化适合文本协议的安全默认配置。 */
XRT_API void xrtNetLineConfigInit(xnetlineconfig* pConfig)
{
	static const uint8 Delimiter[] = { '\n' };

	if ( pConfig == NULL ) {
		return;
	}
	memset(pConfig, 0, sizeof(*pConfig));
	pConfig->Delimiter.Data = Delimiter;
	pConfig->Delimiter.Size = sizeof(Delimiter);
	pConfig->MaxPayload = 8192;
}



/* 验证借用分隔符并一次提交可复用状态。 */
XRT_API bool xrtNetLineInit(
	xnetlineframer* pFramer,
	const xnetlineconfig* pConfig
)
{
	xnetlineframer Next;

	if ( (pFramer == NULL) || (pConfig == NULL) ||
		 !__xrtRangeValid(
			pConfig->Delimiter.Data, pConfig->Delimiter.Size
		) || (pConfig->Delimiter.Size == 0) ) {
		__xrtNetSetError(XERR_ARGUMENT, XNET_ERROR_FRAME_CONFIG,
			"line frame", "invalid line frame configuration", 0);
		return false;
	}
	memset(&Next, 0, sizeof(Next));
	Next.Config = *pConfig;
	Next.Guard = XRT_NET_LINE_GUARD;
	*pFramer = Next;
	return true;
}



/* 保留经过验证的配置，清空只与当前输入前缀有关的状态。 */
XRT_API bool xrtNetLineReset(xnetlineframer* pFramer)
{
	if ( (pFramer == NULL) ||
		 (pFramer->Guard != XRT_NET_LINE_GUARD) ) {
		__xrtNetSetError(XERR_STATE, XNET_ERROR_FRAME_STATE,
			"line frame", "invalid line framer state", 0);
		return false;
	}
	pFramer->Input = NULL;
	pFramer->Cursor = NULL;
	pFramer->CursorOffset = 0;
	pFramer->Search = 0;
	pFramer->PreviousSize = 0;
	return true;
}



/* 从上次未决候选继续搜索，避免每次追加后重新扫描完整前缀。 */
XRT_API xnetframestatus xrtNetLineNext(
	xnetlineframer* pFramer,
	const xnetbuf* pInput,
	xnetframe* pFrame
)
{
	size_t iSize;
	xbytesview Delimiter;

	if ( (pFramer == NULL) || (pInput == NULL) || (pFrame == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return XNET_FRAME_ERROR;
	}
	if ( (pFramer->Guard != XRT_NET_LINE_GUARD) ||
		 !__xrtRangeValid(
			pFramer->Config.Delimiter.Data,
			pFramer->Config.Delimiter.Size
		) || (pFramer->Config.Delimiter.Size == 0) ) {
		__xrtNetSetError(XERR_STATE, XNET_ERROR_FRAME_STATE,
			"line frame", "invalid line framer state", 0);
		return XNET_FRAME_ERROR;
	}
	memset(pFrame, 0, sizeof(*pFrame));
	iSize = pInput->Size;
	Delimiter = pFramer->Config.Delimiter;
	if ( (pFramer->Input != NULL) &&
		(pFramer->Input != pInput) &&
		(pFramer->PreviousSize != 0) ) {
		__xrtNetSetError(XERR_STATE, XNET_ERROR_FRAME_STATE,
			"line frame", "line input changed before reset", 0);
		return XNET_FRAME_ERROR;
	}
	if ( iSize < pFramer->PreviousSize ) {
		__xrtNetSetError(XERR_STATE, XNET_ERROR_FRAME_STATE,
			"line frame", "line input prefix was consumed before reset", 0);
		return XNET_FRAME_ERROR;
	}
	if ( iSize == pFramer->PreviousSize ) {
		return XNET_FRAME_MORE;
	}

	xnetblock* pBlock = pFramer->Cursor ? pFramer->Cursor : pInput->Head;
	size_t iOffset = pFramer->CursorOffset;
	size_t iSearch = pFramer->Search;
	size_t iMatched = pFramer->PreviousSize - iSearch;

	/* 尾块仍在原位增长时，未收齐的分隔符只需核对新增字节。 */
	if ( iMatched && pBlock == pInput->Tail && iSize - iSearch < Delimiter.Size ) {
		size_t iAdded = iSize - pFramer->PreviousSize;
		cbytes pData = __xrtNetBlockData(pBlock) + pBlock->Begin + iOffset;
		if ( (iAdded == 1) ? *pData == Delimiter.Data[iMatched] :
			memcmp(pData, Delimiter.Data + iMatched, iAdded) == 0 ) {
			pFramer->CursorOffset += iAdded;
			pFramer->PreviousSize = iSize;
			return XNET_FRAME_MORE;
		}
	}

	while ( pBlock != NULL ) {
		if ( pBlock->Class == XRT_NET_BLOCK_FILE ) {
			xrtNetLineReset(pFramer);
			__xrtNetSetError(XERR_STATE, XNET_ERROR_FRAME_STATE,
				"line frame", "line input contains a file extent", 0);
			return XNET_FRAME_ERROR;
		}
		size_t iSizeInBlock = pBlock->End - pBlock->Begin;
		cbytes pData = __xrtNetBlockData(pBlock) + pBlock->Begin;

		if ( !iMatched && iOffset < iSizeInBlock ) {
			/* 起点可以恰好位于上限，之后的字节无需搜索。 */
			size_t iLeft = pFramer->Config.MaxPayload - iSearch;
			size_t iCount = iSizeInBlock - iOffset;
			cbytes pStart = pData + iOffset;
			if ( iCount > iLeft ) {
				iCount = iLeft + 1;
			}
			cbytes pFound = (iCount == 1) ? (*pStart == *Delimiter.Data ? pStart : NULL) :
				(cbytes)memchr(pStart, Delimiter.Data[0], iCount);
			if ( pFound ) {
				iSearch += (size_t)(pFound - pStart);
				iOffset = (size_t)(pFound - pData) + 1;
				iMatched = 1;
			} else {
				if ( iCount > iLeft ) {
					goto Limit;
				}
				iSearch += iCount;
				iOffset = iSizeInBlock;
			}
		}
		if ( iOffset < iSizeInBlock && iMatched < Delimiter.Size ) {
			size_t iChunk = iSizeInBlock - iOffset;
			if ( iChunk > Delimiter.Size - iMatched ) {
				iChunk = Delimiter.Size - iMatched;
			}
			if ( (iChunk == 1) ? pData[iOffset] != Delimiter.Data[iMatched] :
				memcmp(pData + iOffset, Delimiter.Data + iMatched, iChunk) != 0 ) {
				/* 已读部分等于分隔符前缀，在其中保留最长的可重叠后缀，不回扫块链。 */
				size_t iSkip = 1;
				while ( iSkip < iMatched && memcmp(Delimiter.Data + iSkip,
						Delimiter.Data, iMatched - iSkip) != 0 ) {
					iSkip++;
				}
				if ( iSkip > pFramer->Config.MaxPayload - iSearch ) {
					goto Limit;
				}
				iSearch += iSkip;
				iMatched -= iSkip;
				continue;
			}
			iMatched += iChunk;
			iOffset += iChunk;
		}
		if ( iMatched == Delimiter.Size ) {
			size_t iFrameSize = iSearch + iMatched;
			pFrame->PayloadSize = pFramer->Config.IncludeDelimiter ? iFrameSize : iSearch;
			pFrame->FrameSize = iFrameSize;
			pFrame->Declared = (uint64)iSearch;
			if ( pFramer->Input ) {
				xrtNetLineReset(pFramer);
			}
			return XNET_FRAME_READY;
		}
		if ( pBlock->Next == NULL ) {
			break;
		}
		pBlock = pBlock->Next;
		iOffset = 0;
	}
	pFramer->Input = pInput;
	pFramer->Cursor = pBlock;
	pFramer->CursorOffset = iOffset;
	pFramer->Search = iSearch;
	pFramer->PreviousSize = iSize;
	return XNET_FRAME_MORE;

Limit:
	xrtNetLineReset(pFramer);
	__xrtNetSetError(XERR_RANGE, XNET_ERROR_FRAME_LIMIT,
		"line frame", "line payload exceeds configured limit", 0);
	return XNET_FRAME_ERROR;
}



#undef XRT_NET_LINE_GUARD

#endif
