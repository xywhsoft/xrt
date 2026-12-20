#ifndef XRT_INTERNAL_TCP_H
#define XRT_INTERNAL_TCP_H

#include "xrt_net_engine.h"
#include <xrt/tcp.h>



#if defined(XRT_FEATURE_NET_TCP)

typedef struct __xrt_net_stream_send __xrt_net_stream_send;
typedef struct __xrt_net_stream_refs __xrt_net_stream_refs;
typedef struct __xrt_net_stream_buffer __xrt_net_stream_buffer;
#if defined(XRT_FEATURE_NET_TCP_FILE)
typedef struct __xrt_net_stream_file __xrt_net_stream_file;
#endif
typedef struct __xrt_net_accept_slot __xrt_net_accept_slot;

#if defined(XRT_FEATURE_NET_TCP_DIAL)
typedef struct __xrt_net_stream_control __xrt_net_stream_control;
bool __xrtNetDialControlOwnership(const xnetstream*, xrtownershipvisitor, ptr);
#endif

#if defined(XRT_FEATURE_NET_TCP_FUTURE)
typedef struct __xrt_net_stream_wait __xrt_net_stream_wait;
typedef struct __xrt_net_listener_wait __xrt_net_listener_wait;
#endif



/* 批量引用条目保留调用方释放过程，并反向定位所属批次。 */
typedef struct __xrt_net_stream_ref_item {
	__xrt_net_stream_refs* Batch;
	cbytes Data;
	size_t Size;
	xnetreleaseproc Release;
	ptr Context;
} __xrt_net_stream_ref_item;



/* 发送节点同时承担跨线程命令和零复制块的释放上下文。 */
struct __xrt_net_stream_send {
	xnetstream* Stream;
	cbytes Data;
	size_t Size;
	xnetreleaseproc Release;
	ptr ReleaseContext;
	bool OwnsExternal;
	uint8 PayloadOwnership;
	uint8 Copy[1];
};
enum {
	XRT_NET_SEND_OPAQUE = 0u, XRT_NET_SEND_COPY = 1u,
	XRT_NET_SEND_TAKE = 2u, XRT_NET_SEND_BYTES = 3u
};



/* 批量引用只复制元数据，载荷仍由各引用块直接发送。 */
struct __xrt_net_stream_refs {
	xnetstream* Stream;
	size_t Total;
	size_t Count;
	size_t Remaining;
	uint32 PayloadOwnership;
	__xrt_net_stream_ref_item Items[1];
};



/* 缓冲接管条目把一个借用发送块映射回共同拥有的源缓冲。 */
typedef struct __xrt_net_stream_buffer_item {
	__xrt_net_stream_buffer* Batch;
} __xrt_net_stream_buffer_item;



/* 缓冲批次持有原块链，写队列只增加不复制载荷的只读视图。 */
struct __xrt_net_stream_buffer {
	xnetstream* Stream;
	xnetbuf Owned;
	xnetbuf Views;
	size_t Count;
	size_t Remaining;
	__xrt_net_stream_buffer_item Items[1];
};



#if defined(XRT_FEATURE_NET_TCP_FILE)

/* 文件发送节点持有独立原生句柄，不延长或借用公开 xfile 对象。 */
struct __xrt_net_stream_file {
	xnetstream* Stream;
	intptr_t Handle;
	uint64 Offset;
	size_t Size;
};

#endif



/* 每个完成式 Accept 槽独立保存身份，终态无需扫描并发槽表。 */
struct __xrt_net_accept_slot {
	xnetcompletion Completion;
	xnetlistener* Listener;
	uint64 Id;
};



/* 统一验证所有复用 Stream 配置的上层入口。 */
bool __xrtNetStreamConfigValid(const xnetstreamconfig* pConfig);



/* 统一验证 Listener 地址、并发、分发和 Socket 策略。 */
bool __xrtNetListenConfigValid(const xnetlistenconfig* pConfig);



#if defined(XRT_FEATURE_NET_TCP_DIAL)
/* 托管连接只在公开 Open 前观察候选终态，成功发布后立即脱钩。 */
struct __xrt_net_stream_control {
	bool (*Open)(xnetstream* pStream, ptr pData);
	void (*Published)(xnetstream* pStream, ptr pData);
	void (*Close)(xnetstream* pStream, xnetresult Result,
		const xerror* pError, ptr pData);
	void (*Release)(ptr pData);
	ptr Data;
};
#endif



/* Uniquely contained binding: no fabricated RC node. Data is ONE actual
 * strong slot. Retired bindings keep old callback borrows alive until the
 * current Worker task has returned; their drain borrows the Stream runtime. */
typedef struct __xrt_net_stream_events_owner {
	struct __xrt_net_stream_events_owner* Next;
	const xnetstreameventsownershipv1* Policy;
	ptr Data;
} __xrt_net_stream_events_owner;

/* Prepare before asynchronous I/O starts. The unique record consumes Data's
 * supplied credit only on successful creation/attachment. This makes protocol
 * setup failure allocation-free after a Stream creator has been delivered. */
__xrt_net_stream_events_owner* __xrtNetStreamEventsPrepare(ptr pData,
	const xnetstreameventsownershipv1* pPolicy);
bool __xrtNetStreamEventsAttach(xnetstream* pStream, __xrt_net_stream_events_owner* pOwner);
void __xrtNetStreamEventsDiscard(__xrt_net_stream_events_owner* pOwner);
xnetresult __xrtNetStreamSendSecureTake(xnetstream* pStream, ptr pData, size_t iSize);
/* Already accepted protocol work on the owning Worker; still checks write,
 * close and abort gates, and never admits a cleared native participant. */
xnetresult __xrtNetStreamSendBufferAccepted(xnetstream* pStream, xnetbuf* pBuffer);

/* Stream 的可变 IO 状态只由所属 Worker 访问。 */
struct xnetstream {
	__xrt_net_engine_runtime RuntimeOwner;
	xatomicptr OwnershipClaim;
	xatomic32 OwnershipState;
	xatomic32 OwnershipActive;
	xatomic32 OwnershipStop;
	__xrt_net_engine_internal OwnershipCommand;
	volatile int32 References;
	xatomic32 State;
	xatomic32 ReadPaused;
	xatomic32 ControlRequests;
	xatomic32 ReadEnded;
	xatomic32 WriteEnded;
	xatomic32 WriteGate;
	xatomic32 CloseGate;
	xatomic32 AbortGate;
	xatomic32 SendSubmitters;
	xatomic32 SendCommands;
	xatomic64 QueuedBytes;
	xatomic64 PeakQueuedBytes;
	xatomic64 ReceivedBytes;
	xatomic64 SentBytes;
	xatomic64 ReadEvents;
	xatomic64 WriteEvents;
	xatomic64 SendRejected;
	xatomic64 BufferedBytes;
	xatomic32 ReadBlocked;
	xatomic32 WriteBackpressured;
	xnetengine* Engine;
	xnetworker* Worker;
	xnetsocket Socket;
	/* Socket options have already been applied. Keep only live stream state. */
	struct {
		size_t ReadSize, ReadLimit;
		size_t WriteHighWater, WriteLowWater, WriteLimit;
		int64 ConnectTimeout;
		xnetstreamreadmode ReadMode;
	} Config;
	xnetstreamevents Events;
	xatomicptr Data;
	#if defined(XRT_FEATURE_NET_TCP_WRITE_PROGRESS)
		/* Internal protocol hook. Its context borrows the current event owner;
		 * replacement clears both fields before retiring that owner. */
		void (*WriteProgress)(xnetstream*, size_t, ptr);
		ptr WriteProgressData;
	#endif
	__xrt_net_stream_events_owner* EventOwner;
	__xrt_net_stream_events_owner* RetiredEventOwners;
	__xrt_net_stream_events_owner* RetiredEventOwnersTail;
	__xrt_net_engine_internal EventDropCommand;
	xatomic32 EventDropPending;
	xnetaddr Local;
	xnetaddr Remote;
	xnetcompletion Completion;
	xnetbuf ReadBuffer;
	xnetbuf WriteBuffer;
	xerror* Error;
	xnetresult CloseResult;
	uint64 ConnectId;
	uint64 ReadId;
	uint64 WriteId;
	uint64 ConnectTimer;
	size_t ReadCapacity;
	__xrt_net_engine_internal ControlCommand;
	uint32 WatchEvents;
	bool BuffersReady;
	bool StartPending;
	bool ConnectPending;
	bool ReadPending;
	bool ReadDirect;
	bool WritePending;
	bool WriteConsuming; /* Worker-only: releasers may append, not drive this prefix again. */
	bool WatchPending;
	bool WriteDrained;
	bool OpenEmitted;
	bool PublishingOpen;
	bool EndEmitted;
	bool ShutdownRequested;
	bool CloseRequested;
	bool AbortRequested;
	bool EngineHeld;
	bool RuntimeHeld;
	/* Worker-only synchronous send/close reentrancy, never cross-thread submit depth. */
	uint32 ActiveDepth;
	bool ReleasePending;
	xnetstream* AcceptNext;
	#if defined(XRT_FEATURE_NET_TCP_DIAL)
		__xrt_net_stream_control Control;
	#endif
	#if defined(XRT_FEATURE_NET_TCP_FUTURE)
		xrt_spinlock WaitLock;
		__xrt_net_stream_wait* WaitHead;
		__xrt_net_stream_wait* WaitTail;
		__xrt_net_engine_internal WaitCommand;
		uint32 ReadWaiters;
		bool WaitPosted;
		bool WaitClosed;
		bool ReadPush;
	#endif
	#if defined(XRT_FEATURE_NET_TCP_RETIRE)
		xmutex RetirementLock;
		xcond RetirementReady;
	#endif
};



/* Listener 固定在一个 Worker，接受结果可以分发到任意 Worker。 */
struct xnetlistener {
	__xrt_net_engine_runtime RuntimeOwner;
	xatomicptr OwnershipClaim;
	xatomic32 OwnershipState;
	xatomic32 OwnershipActive;
	xatomic32 OwnershipStop;
	__xrt_net_engine_internal OwnershipCommand;
	volatile int32 References;
	xatomic32 State;
	xatomic64 Accepted;
	xatomic64 Rejected;
	xatomic64 Errors;
	xatomic32 ActiveAccepts;
	xatomic32 ActiveDispatches;
	xatomic32 QueuedAccepts;
	xatomic32 PeakQueuedAccepts;
	xatomic32 AcceptWaiters;
	xnetengine* Engine;
	xnetworker* Worker;
	xnetsocket Socket;
	xnetlistenconfig Config;
	uint64 TcpSocketBuffers;
	xnetlistenerevents Events;
	xnetstreamevents StreamEvents;
	xatomicptr Data;
	const xnetlistenereventsownershipv1* EventPolicy;
	__xrt_net_engine_internal EventDropCommand;
	xatomic32 EventDropPending;
	xnetaddr Local;
	xnetcompletion Completion;
	__xrt_net_accept_slot* AcceptSlots;
	uint64 WatchId;
	uint64 AcceptRetryTimer;
	int64 AcceptRetryDelay;
	uint64 NextAffinity;
	xrt_spinlock AcceptLock;
	xnetstream* AcceptHead;
	xnetstream* AcceptTail;
	__xrt_net_engine_internal CloseCommand;
	#if defined(XRT_FEATURE_NET_TCP_FUTURE)
		__xrt_net_listener_wait* WaitHead;
		__xrt_net_listener_wait* WaitTail;
		bool WaitClosed;
	#endif
	bool WatchPending;
	bool StartPending;
	bool EngineHeld;
	bool RuntimeHeld;
};



/* Short mutation-domain entries publish native call borrows. No domain lock is
 * held across allocation, IO, cancellation notification or a user callback.
 * The caller must keep a real receiver reference through Leave. */
enum { XRT_NET_TCP_OWNERSHIP_READY = 1u, XRT_NET_TCP_OWNERSHIP_CLEARED = 2u };
extern const xrtownershipops __xrtNetStreamOwnershipOps;
extern const xrtownershipops __xrtNetListenerOwnershipOps;
bool __xrtNetStreamOwnershipEnter(xnetstream* pStream, bool bSubmit);
void __xrtNetStreamOwnershipLeave(xnetstream* pStream);
bool __xrtNetListenerOwnershipEnter(xnetlistener* pListener, bool bSubmit);
void __xrtNetListenerOwnershipLeave(xnetlistener* pListener);
bool __xrtNetStreamOwnershipStop(xnetstream* pStream);
bool __xrtNetListenerOwnershipStop(xnetlistener* pListener);
xnetlistener* __xrtNetListenOwnedEvents(xnetengine* pEngine,
	const xnetlistenconfig* pConfig, const xnetstreamevents* pStreamEvents,
	ptr pData, const xnetlistenereventsownershipv1* pPolicy);
bool __xrtNetStreamBuffersOwnership(const xnetstream* pStream,
	xrtownershipvisitor pVisit, ptr pContext);

/* 接收缓冲被消费后刷新并发快照和自动读背压。 */
void __xrtNetStreamReadRefresh(xnetstream* pStream, bool bDrive);



#if defined(XRT_FEATURE_NET_TCP_DIAL)
/* 建立一个尚未启动、将在公开 Open 前由托管连接选择的数字地址候选。 */
xnetstream* __xrtNetStreamCreateControlled(
	xnetengine* pEngine,
	const xnetaddr* pRemote,
	uint64 iAffinity,
	const xnetstreamconfig* pConfig,
	const __xrt_net_stream_control* pControl
);



/* 在候选所属 Worker 上无分配地启动连接。 */
void __xrtNetStreamStartControlled(xnetstream* pStream);



/* 在候选所属 Worker 上安装最终用户事件和数据。 */
bool __xrtNetStreamAdopt(
	xnetstream* pStream,
	const xnetstreamevents* pEvents,
	ptr pData
);

/* 在所属 Worker 上无分配地终止 Stream，并保留指定终态。 */
void __xrtNetStreamFailCurrent(
	xnetstream* pStream,
	xnetresult Result
);



/* 在候选所属 Worker 上无分配地拒绝一个尚未发布的连接。 */
void __xrtNetStreamReject(xnetstream* pStream);
#endif



/* 调用方持有 AcceptLock 时取走一个排队 Stream。 */
xnetstream* __xrtNetListenerTakeQueued(xnetlistener* pListener);



#if defined(XRT_FEATURE_NET_TCP_FUTURE)
bool __xrtNetStreamWaitOwnershipWalk(const xnetstream*, xrtownershipvisitor, ptr);
bool __xrtNetListenerWaitOwnershipWalk(const xnetlistener*, xrtownershipvisitor, ptr);
/* 在所属 Worker 上推进已经登记的 Stream Future。 */
void __xrtNetStreamFutureNotify(xnetstream* pStream, bool bDriveRead);



/* 配对 Listener 拉取队列与 Future，并关闭终止后的剩余等待。 */
void __xrtNetListenerFutureNotify(xnetlistener* pListener);



/* 让最早的 Listener Future 直接接管一个已接受 Stream。 */
bool __xrtNetListenerFutureAccept(
	xnetlistener* pListener,
	xnetstream* pStream
);
#endif

#endif

#endif
