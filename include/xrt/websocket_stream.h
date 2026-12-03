#ifndef XRT_WEBSOCKET_STREAM_H
#define XRT_WEBSOCKET_STREAM_H

#include <xrt/websocket.h>

#if defined(XRT_FEATURE_WEBSOCKET_STREAM_WRITE_PROGRESS) && !defined(XRT_FEATURE_WEBSOCKET_STREAM)
	#error "XRT_DEPENDENCY:XRT_FEATURE_WEBSOCKET_STREAM_WRITE_PROGRESS:XRT_FEATURE_WEBSOCKET_STREAM"
#endif
#include <xrt/tcp.h>

#if defined(XRT_FEATURE_WEBSOCKET_STREAM_TLS)
	#include <xrt/tls_stream.h>
#endif



#if defined(XRT_FEATURE_WEBSOCKET_STREAM) && \
	(!defined(XRT_FEATURE_WEBSOCKET_MESSAGE) || \
	 !defined(XRT_FEATURE_RANDOM_SECURE) || \
	 !defined(XRT_FEATURE_NET_TCP))
	#error "XRT WebSocket Stream requires messages, secure random and TCP"
#endif

#if defined(XRT_FEATURE_WEBSOCKET_STREAM_REF) && \
	!defined(XRT_FEATURE_WEBSOCKET_STREAM)
	#error "XRT WebSocket reference send requires WebSocket Stream"
#endif

#if defined(XRT_FEATURE_WEBSOCKET_STREAM_TLS) && \
	(!defined(XRT_FEATURE_WEBSOCKET_STREAM) || \
	 !defined(XRT_FEATURE_TLS_STREAM))
	#error "XRT WebSocket TLS Stream requires WebSocket Stream and TLS Stream"
#endif

#if defined(XRT_FEATURE_WEBSOCKET_STREAM_TLS_TICKET) && \
    (!defined(XRT_FEATURE_WEBSOCKET_STREAM_TLS) || \
     !defined(XRT_FEATURE_TLS_CLIENT_RESUME))
    #error "WebSocket TLS ticket notification requires TLS Stream and client resumption"
#endif

#if defined(XRT_FEATURE_WEBSOCKET_STREAM_TLS_EXCHANGE) && \
	(!defined(XRT_FEATURE_WEBSOCKET_STREAM_TLS) || \
	 !defined(XRT_FEATURE_TLS_STREAM_EVENT_EXCHANGE))
	#error "WebSocket TLS exchange requires TLS Stream and owned event exchange"
#endif

#if defined(XRT_FEATURE_WEBSOCKET_STREAM_DEFLATE) && \
	(!defined(XRT_FEATURE_WEBSOCKET_STREAM) || \
	 !defined(XRT_FEATURE_WEBSOCKET_INFLATER) || \
	 !defined(XRT_FEATURE_WEBSOCKET_DEFLATER))
	#error "XRT WebSocket compressed Stream requires Stream, Inflater and Deflater"
#endif



#if defined(XRT_FEATURE_WEBSOCKET_STREAM)

#define XWS_STREAM_MESSAGE_LIMIT_DEFAULT ((size_t)1048576u)
#define XWS_STREAM_FRAME_LIMIT_DEFAULT UINT64_C(1048576)
#define XWS_STREAM_SEND_LIMIT_DEFAULT ((size_t)1048576u)
#define XWS_STREAM_CONTROL_RESERVE_DEFAULT ((size_t)512u)
#define XWS_STREAM_CLOSE_TIMEOUT_DEFAULT INT64_C(5000)



/* WebSocket Stream 只包含开放、关闭握手和传输终态。 */
typedef enum xwsstreamstate {
	XWS_STREAM_OPEN = 0,
	XWS_STREAM_CLOSING,
	XWS_STREAM_CLOSED
} xwsstreamstate;



/* Stream 错误区分协议、资源、发送和底层传输边界。 */
typedef enum xwsstreamerror {
	XWS_STREAM_ERROR_ARGUMENT = 1,
	XWS_STREAM_ERROR_CONFIG,
	XWS_STREAM_ERROR_MEMORY,
	XWS_STREAM_ERROR_STATE,
	XWS_STREAM_ERROR_FRAME,
	XWS_STREAM_ERROR_MESSAGE,
	XWS_STREAM_ERROR_RANDOM,
	XWS_STREAM_ERROR_SEND,
	XWS_STREAM_ERROR_LIMIT,
	XWS_STREAM_ERROR_TRANSPORT,
	XWS_STREAM_ERROR_TIMEOUT
} xwsstreamerror;



/* Close 标志描述本地、远端和 RFC 6455 完整关闭结果。 */
typedef enum xwsstreamcloseflag {
	XWS_STREAM_CLOSE_SENT = UINT32_C(0x00000001),
	XWS_STREAM_CLOSE_RECEIVED = UINT32_C(0x00000002),
	XWS_STREAM_CLOSE_CLEAN = UINT32_C(0x00000004),
	XWS_STREAM_CLOSE_REMOTE = UINT32_C(0x00000008)
} xwsstreamcloseflag;



/*
	消息和帧上限分别约束解码后语义与线路输入。
	发送上限包含 WebSocket 与底层传输待发字节；控制预算保留 Ping、Pong 和 Close。
	Stream 不分配固定接收缓冲，协议数据直接消费 TCP 或 TLS 的现有缓冲链。
*/
typedef struct xwsstreamconfig {
	xwsrole Role;
	xstrview Protocol;
	size_t MessageLimit;
	uint64 FrameLimit;
	size_t SendLimit;
	size_t ControlReserve;
	int64 CloseTimeout;
	bool AutoPong;
	xwsdeflate Deflate;
	xwsinflaterconfig Inflater;
	xwsdeflaterconfig Deflater;
	bool DeflateEnabled;
} xwsstreamconfig;



/* Reason 借用 Stream 内部不可变副本，至少保持到 Stream 销毁。 */
typedef struct xwsstreamclose {
	uint32 Flags;
	xnetresult Transport;
	uint16 LocalCode;
	uint16 RemoteCode;
	xstrview Reason;
} xwsstreamclose;



typedef struct xwsstream xwsstream;



/*
	数据消息按 Begin、零个或多个 Data、End 流式发布，不拼接完整消息。
	回调视图只在当前同步调用期间有效，全部事件在传输所属 Worker 上串行执行。
*/
typedef struct xwsstreamevents {
	void (*MessageBegin)(
		xwsstream* pStream,
		const xwsmessageinfo* pInfo,
		ptr pData
	);
	void (*MessageData)(
		xwsstream* pStream,
		xbytesview Data,
		ptr pData
	);
	void (*MessageEnd)(xwsstream* pStream, ptr pData);
	void (*Ping)(
		xwsstream* pStream,
		xbytesview Payload,
		ptr pData
	);
	void (*Pong)(
		xwsstream* pStream,
		xbytesview Payload,
		ptr pData
	);
	void (*Backpressure)(
		xwsstream* pStream,
		size_t iPending,
		ptr pData
	);
	void (*Writable)(
		xwsstream* pStream,
		size_t iPending,
		ptr pData
	);
	void (*Drain)(xwsstream* pStream, ptr pData);
	void (*Error)(
		xwsstream* pStream,
		const xerror* pError,
		ptr pData
	);
	void (*Close)(
		xwsstream* pStream,
		const xwsstreamclose* pClose,
		ptr pData
	);
} xwsstreamevents;

#if defined(XRT_FEATURE_WEBSOCKET_STREAM_WRITE_PROGRESS)
#if !defined(XRT_FEATURE_NET_TCP_WRITE_PROGRESS)
#error "WebSocket write progress requires native TCP write progress"
#endif
/* Native TCP byte cursors, ciphertext for WSS. They certify local physical
 * write retirement only, never peer receipt or application effects. */
typedef struct xwswriteprogress {size_t Size;uint64 Produced,Completed;bool Staged;} xwswriteprogress;
typedef void (*xwsstreamwriteproc)(xwsstream*,ptr);
#endif
#if defined(XRT_FEATURE_WEBSOCKET_STREAM_TLS_WRITE_PROGRESS) && (!defined(XRT_FEATURE_WEBSOCKET_STREAM_WRITE_PROGRESS) || !defined(XRT_FEATURE_TLS_STREAM_WRITE_PROGRESS) || !defined(XRT_FEATURE_WEBSOCKET_STREAM_TLS))
#error "WSS write progress requires WS progress and native TLS write progress"
#endif

/* Permanent native descriptor. Success of an owned Attach consumes exactly
 * one Data credit; failures consume none. Ops traces every actual Data edge.
 * Retire, if present, only disables application callbacks through atomic
 * native state; it must not call user code, allocate, wait or release edges. */
typedef struct xwsstreamownershipv1 {
	size_t size;
	xwsstreamevents Events;
	void (*Drop)(const void* pData);
	const xrtownershipops* Ops;
	void (*Retire)(const void* pData);
} xwsstreamownershipv1;

#endif



XRT_EXTERN_C_BEGIN



#if defined(XRT_FEATURE_WEBSOCKET_STREAM)

/* 初始化服务端角色、1 MiB 限额、控制预算和五秒关闭超时。 */
XRT_API void xrtWsStreamConfigInit(xwsstreamconfig* pConfig);



/* 无分配验证完整配置，不修改输入。 */
XRT_API bool xrtWsStreamConfigValid(const xwsstreamconfig* pConfig);



/*
	在 TCP Stream 所属 Worker 上接管已经开放的 Stream。
	iPrefix 用于原子跳过已经校验但尚未消费的 HTTP Upgrade Header，普通接管传零。
	成功后接管调用方引用，并在下一次 Worker 循环处理已有 WebSocket 余量。
*/
XRT_API xwsstream* xrtWsStreamAttach(
	xnetstream* pTransport,
	size_t iPrefix,
	const xwsstreamconfig* pConfig,
	const xwsstreamevents* pEvents,
	ptr pData
);

/* Attach after an HTTP reader has already consumed the Upgrade header.
 * Initial is an exclusive, owned buffer, delivered before transport input.
 * Success consumes its blocks; failure leaves it intact. No payload copy or
 * allocation is introduced for this handoff. Call on the transport Worker. */
XRT_API xwsstream* xrtWsStreamAttachBuffered(
	xnetstream* pTransport,
	xnetbuf* pInitial,
	const xwsstreamconfig* pConfig,
	const xwsstreamevents* pEvents,
	ptr pData
);



#if defined(XRT_FEATURE_WEBSOCKET_STREAM_TLS)
/*
	在 TLS Stream 所属 Worker 上接管已经开放的 Stream。
	iPrefix 原子消费已解密 HTTP Header，Upgrade 后缀不会丢失。
	TLS 短写按实际余量继续提交。
*/
XRT_API xwsstream* xrtWsStreamAttachTls(
	xtlsstream* pTransport,
	size_t iPrefix,
	const xwsstreamconfig* pConfig,
	const xwsstreamevents* pEvents,
	ptr pData
);

XRT_API xwsstream* xrtWsStreamAttachTlsBuffered(
	xtlsstream* pTransport,
	xnetbuf* pInitial,
	const xwsstreamconfig* pConfig,
	const xwsstreamevents* pEvents,
	ptr pData
);
#endif



/* 增加 Stream 引用并返回原指针。 */
XRT_API xwsstream* xrtWsStreamRef(xwsstream* pStream);

/* Owned, transactional protocol handoff. Initial may be NULL or an exclusive
 * owned byte buffer. Prepare all allocations/ready work before rebinding
 * callbacks; success takes transport/Data credits and Initial blocks. */
XRT_API xwsstream* xrtWsStreamAttachOwnedV1(xnetstream* pTransport,
	xnetbuf* pInitial, const xwsstreamconfig* pConfig,
	ptr pData, const xwsstreamownershipv1* pPolicy);
#if defined(XRT_FEATURE_WEBSOCKET_STREAM_TLS)
XRT_API xwsstream* xrtWsStreamAttachTlsOwnedV1(xtlsstream* pTransport,
	xnetbuf* pInitial, const xwsstreamconfig* pConfig,
	ptr pData, const xwsstreamownershipv1* pPolicy);
#if defined(XRT_FEATURE_WEBSOCKET_STREAM_TLS_EXCHANGE)
/* As AttachTlsOwnedV1, but replace an exact existing owned event binding
 * (e.g. HTTP Upgrade). Success takes transport/Initial/new Data and returns
 * the previous event owner; false preserves all inputs and Previous. Expected
 * is borrowed; Previous storage must be separate from inputs and contexts.
 * No old Drop is called inside this composite factory. Publish the returned
 * WS in its facade before calling Previous.Policy->Drop(Previous.Data), outside
 * claims/mutations. Session/configuration owner and buffered suffix stay intact.
 * Existing attach APIs retain their one-time binding rule. */
XRT_API xwsstream* xrtWsStreamAttachTlsExchangeOwnedV1(xtlsstream* pTransport,
	xnetbuf* pInitial, const xwsstreamconfig* pConfig, ptr pData,
	const xwsstreamownershipv1* pPolicy, const xtlsstreambindingv1* pExpected,
	xtlsstreambindingv1* pPrevious);
#endif
XRT_API const xtlsstreamownershipv1* xrtWsStreamTlsEventsOwnershipV1Get(void);
#endif
XRT_API xrtownershipref xrtWsStreamOwnership(const xwsstream* pStream);
XRT_API const xnetstreameventsownershipv1* xrtWsStreamTcpEventsOwnershipV1Get(void);
XRT_API const xnetruntimeownershipv1* xrtWsStreamRuntimeOwnershipV1Get(void);
XRT_API const xrtownershipquiescencev1* xrtWsStreamOwnershipQuiescenceV1Get(void);
XRT_API const xrtownershipadapterv1* xrtWsStreamOwnershipAdapterV1(
	xrtownershipref Reference, const xwsstreamownershipv1* const* pPolicies,
	size_t iPolicyCount, const xrtownershippreparationv1** ppPreparation);



/* 释放 Stream 引用；关闭或中止传输必须另行请求。 */
XRT_API void xrtWsStreamDestroy(xwsstream* pStream);



/* 返回并发可读的会话状态。 */
XRT_API xwsstreamstate xrtWsStreamState(const xwsstream* pStream);



/* 返回建立 Stream 时固定的本端角色。 */
XRT_API xwsrole xrtWsStreamRole(const xwsstream* pStream);



/* 返回拥有的已协商子协议快照。 */
XRT_API xstrview xrtWsStreamProtocol(const xwsstream* pStream);



#if defined(XRT_FEATURE_WEBSOCKET_STREAM_DEFLATE)
/* 复制协商后的 permessage-deflate 响应。 */
XRT_API bool xrtWsStreamDeflate(
	const xwsstream* pStream,
	xwsdeflate* pDeflate
);
#endif



/* 返回传输所属的借用 Worker。 */
XRT_API xnetworker* xrtWsStreamWorker(const xwsstream* pStream);



/* 在所属 Worker 上借用 TCP Stream；WSS 返回空指针。 */
XRT_API xnetstream* xrtWsStreamTcp(const xwsstream* pStream);



/* 从任意线程取得 TCP Stream 强引用；调用方最终 Destroy。 */
XRT_API xnetstream* xrtWsStreamTcpRef(const xwsstream* pStream);



#if defined(XRT_FEATURE_WEBSOCKET_STREAM_TLS)
/* 在所属 Worker 上借用 TLS Stream；WS 返回空指针。 */
XRT_API xtlsstream* xrtWsStreamTls(const xwsstream* pStream);



/* 从任意线程取得 TLS Stream 强引用；调用方最终 Destroy。 */
XRT_API xtlsstream* xrtWsStreamTlsRef(const xwsstream* pStream);
#endif



/* 返回 WebSocket 与底层传输当前待发字节的并发快照。 */
XRT_API size_t xrtWsStreamPending(const xwsstream* pStream);



/* 返回普通数据当前仍可受理的硬预算快照。 */
XRT_API size_t xrtWsStreamWritable(const xwsstream* pStream);

/* Permanent ordinary-data budget after control reserve, including the TCP
 * hard limit. SendSize uses the same framing/masking/TLS budget calculation
 * as Send, so callers can await sufficient capacity without guessing it. */
XRT_API size_t xrtWsStreamWriteLimit(const xwsstream* pStream);
XRT_API bool xrtWsStreamSendSize(const xwsstream* pStream, size_t iPayload,
	size_t* pRequired);



/* 在当前消息分块结束后暂停应用数据事件。正常输入 EOF 等待已缓冲分块及
 * MessageEnd 交付；暂停时由 Resume 继续，放弃读取时调用 Close/Abort。 */
XRT_API void xrtWsStreamPause(xwsstream* pStream);



/* 恢复应用数据事件并投递一次 Worker 驱动。 */
XRT_API bool xrtWsStreamResume(xwsstream* pStream);



#if defined(XRT_FEATURE_WEBSOCKET_STREAM_TLS_TICKET)
/* Owning Worker, OPEN WSS client only. Direct bounded notification from the
 * native TLS ticket callback, using the existing WS event Data/owner lifetime.
 * Take credentials on this Worker via WsStreamTls -> TlsStreamSession ->
 * TlsClientTakeResume; the bounded native queue remains authoritative. No
 * credential/payload copy, allocation, timer or per-ticket work item is added.
 * NULL removes observation. Registration never replays an existing queue.
 * Callback may remove itself or Abort/Destroy its caller reference; retain the
 * borrowed owner/code through actual native retirement. Never replace native
 * events. An opaque observer prevents owned-graph admission until removed;
 * an existing ownership claim rejects changes. Close clears it before Close.
 * Failure leaves the current callback unchanged. */
typedef void (*xwsstreamtlsticketproc)(xwsstream*, ptr);
XRT_API bool xrtWsStreamSetTlsTicket(xwsstream*, xwsstreamtlsticketproc);
#endif

#if defined(XRT_FEATURE_WEBSOCKET_STREAM_WRITE_PROGRESS)
/* Owning Worker, live OPEN only. First success establishes a permanent cursor
 * epoch including output already pending in its native transport. NULL enables
 * polling/removes notification without resetting the epoch. Notifications
 * coalesce outside Send/native completion and use the existing event Data;
 * callback/code/context obey its owner lifetime. No allocation or per-write
 * watch. Opaque observers prevent owned-graph admission until removed.
 * Never write directly to the borrowed TCP/TLS transport. WSS requires the
 * separate websocket_stream_tls_write_progress selection. */
XRT_API bool xrtWsStreamSetWriteProgress(xwsstream*,xwsstreamwriteproc);
/* Checked Size, owning Worker, enabled epoch. OK always snapshots current
 * native Produced/Completed. Staged means WSS still owns an unsent local frame
 * suffix, not included in Produced: previous saved cuts remain comparable,
 * but do not take Produced as the complete cut for a new message until Staged
 * clears. Pause further ordinary writes while obtaining such a cut. Async
 * submission alone is outside a cut: first observe its successful native write
 * result. Handshake/control bytes may conservatively extend the cut taken then.
 * Later output does not extend an already saved cut. CLOSED invalidates success
 * comparisons after close/abort; ERROR includes invalid output/owner, unsupported
 * selection, replaced binding or overflow. All non-OK results preserve every
 * output byte; normal OK/CLOSED preserve ambient error. Native completion may
 * certify a batch at once, not every message separately. Not payload counters. */
XRT_API xnetresult xrtWsStreamWriteProgress(xwsstream*,xwswriteprogress* Output);
#endif

/* 返回接收侧当前是否被应用暂停。 */
XRT_API bool xrtWsStreamPaused(const xwsstream* pStream);



/* 在所属 Worker 上复制发送一条完整 Text 或 Binary 消息。 */
XRT_API xnetresult xrtWsStreamSend(
	xwsstream* pStream,
	xwsopcode Opcode,
	xbytesview Payload
);



/* 发送一条完整 UTF-8 Text 消息。 */
XRT_API xnetresult xrtWsStreamText(xwsstream* pStream, xstrview Text);



/* 发送一条完整 Binary 消息。 */
XRT_API xnetresult xrtWsStreamBinary(xwsstream* pStream, xbytesview Data);



#if defined(XRT_FEATURE_WEBSOCKET_STREAM_REF)
/* 发送所有权消息；仅返回 OK 时接管 Ref。 */
XRT_API xnetresult xrtWsStreamSendRef(
	xwsstream* pStream,
	xwsopcode Opcode,
	const xnetref* pRef
);

/* Retain the exact immutable NetBytes range only on OK. Unmasked TCP servers
 * retain the payload in the native typed send graph; clients mask and TLS
 * copies into the record layer. Empty ranges still send an empty message.
 * Call on the connection Worker. The caller retains its NetBytes reference. */
XRT_API xnetresult xrtWsStreamSendBytes(xwsstream* pStream, xwsopcode Opcode,
	xnetbytes* pBytes, size_t iOffset, size_t iSize);



/* 发送所有权 UTF-8 Text 消息。 */
XRT_API xnetresult xrtWsStreamTextRef(
	xwsstream* pStream,
	const xnetref* pRef
);



/* 发送所有权 Binary 消息。 */
XRT_API xnetresult xrtWsStreamBinaryRef(
	xwsstream* pStream,
	const xnetref* pRef
);



/* 发送并接管一段 xrtMalloc 内存。 */
XRT_API xnetresult xrtWsStreamSendTake(
	xwsstream* pStream,
	xwsopcode Opcode,
	ptr pData,
	size_t iSize
);



/* 发送并接管一段 xrtMalloc UTF-8 Text。 */
XRT_API xnetresult xrtWsStreamTextTake(
	xwsstream* pStream,
	str sText,
	size_t iSize
);



/* 发送并接管一段 xrtMalloc Binary。 */
XRT_API xnetresult xrtWsStreamBinaryTake(
	xwsstream* pStream,
	bytes pData,
	size_t iSize
);
#endif



#if defined(XRT_FEATURE_WEBSOCKET_STREAM_DEFLATE)
/* 压缩并发送一条完整 Text 或 Binary 消息。 */
XRT_API xnetresult xrtWsStreamSendCompressed(
	xwsstream* pStream,
	xwsopcode Opcode,
	xbytesview Payload
);



/* 压缩并发送一条完整 UTF-8 Text 消息。 */
XRT_API xnetresult xrtWsStreamTextCompressed(
	xwsstream* pStream,
	xstrview Text
);



/* 压缩并发送一条完整 Binary 消息。 */
XRT_API xnetresult xrtWsStreamBinaryCompressed(
	xwsstream* pStream,
	xbytesview Data
);
#endif



/* 发送 Ping 控制帧；Payload 最多 125 字节。 */
XRT_API xnetresult xrtWsStreamPing(
	xwsstream* pStream,
	xbytesview Payload
);



/* 发送 Pong 控制帧；Payload 最多 125 字节。 */
XRT_API xnetresult xrtWsStreamPong(
	xwsstream* pStream,
	xbytesview Payload
);



/* 发送唯一 Close 并进入关闭握手。 */
XRT_API xnetresult xrtWsStreamClose(
	xwsstream* pStream,
	uint16 iCode,
	xstrview Reason
);



/* 从任意线程请求立即异常关闭底层传输。 */
XRT_API bool xrtWsStreamAbort(xwsstream* pStream);



/* 一次性复制当前 Close 快照。 */
XRT_API bool xrtWsStreamCloseInfo(
	const xwsstream* pStream,
	xwsstreamclose* pClose
);



/* 返回 Stream 保存的第一个结构化错误。 */
XRT_API const xerror* xrtWsStreamError(const xwsstream* pStream);

#endif



#if defined(XRT_FEATURE_WEBSOCKET_STREAM_RETIRE)
#if !defined(XRT_FEATURE_WEBSOCKET_STREAM) || !defined(XRT_FEATURE_NET_TCP_RETIRE)
#error "WebSocket physical retirement requires Stream and TCP retirement"
#endif
/* Nonblocking physical barrier. Keep the sole caller owner stable, stop new
 * entries/Ref acquisition before treating OK as final. CLOSED is not enough:
 * actual owned operations, drive/timer/callback references and retained native
 * TCP duties must retire. Owned TLS event binding references keep WS alive through
 * native TLS session/binding destruction; no extra TLS alias is retained.
 * Extra WS/TLS/TCP aliases can delay retirement. Does not close or consume WS,
 * does not release the owned application Data, allocate or wait for its mutex.
 * Native host Engine/storage, external callers and code unload join separately.
 * Normal TIMEOUT/OK preserve the ambient error. NULL is invalid. */
XRT_API xwaitresult xrtWsStreamPollRetired(xwsstream* Stream);
/* One original monotonic millisecond budget (-1 forever,0 poll). Rejects every
 * Worker of the same Engine, including zero timeout. Concurrent waiters borrow
 * the stable sole owner; join them before Destroy. No timer/runtime is created. */
XRT_API xwaitresult xrtWsStreamWaitRetired(xwsstream* Stream,int64 Timeout);
#endif

XRT_EXTERN_C_END

#endif
