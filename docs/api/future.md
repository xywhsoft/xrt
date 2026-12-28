# Future 与 Promise

`future` 提供与网络无关的一次性异步结果。`xfuture` 是可共享的只读消费端，`xpromise` 是可引用的生产端；两者由一次分配共同创建，Future 的终态一旦写入便不可改变。

## 物理拥有图

`xrtFutureOwnershipQuiescenceV1Get()` 描述同一物理 Future／Promise
控制块的唯一终态预留和自身取消令牌分发。完整图冻结后匹配精确 Ops 身份
才能查询，不分配或运行用户回调。普通通知尾部持有的真实引用仍是物理根，
不把所有回调或未完成状态一概标成忙碌。未知负载与观察者保留原有拒绝边界。

### 聚合器的终结后物理退役

`xrtFutureCombineOwnershipAdapterV2` 与 Future V5、Cancel Watch V2、
Token V3 配套。它不提前完成输入或运行 mapper；Clear 保留真实强槽并
禁止新的聚合语义。Step 在一个短独占 freeze 内预检全部源注册，在途
回调或冻结忙返回无拥有边副作用的 BUSY。预检通过后才摘除稳定注册、
消费取消注册权；mapper Data 与端点引用在 freeze 外归还。

收集器须独立准入全部节点，在所有语义终结与全局 Clear 之后调用 Step，
并保留每个实际计划引用直到全部职责完成。Combine 已 READY 时，其取消
Watch 仍可能因真实派发尾部而 BUSY，不允许提前归还已完成节点的 pin。
mapper Data 的 Drop 只归还引用，不能代替该 Data 自己的语义终结。
旧 V1 准备协议保持原状；V2 不能被用于跳过已接受的语言 catch／finally。

### 显式生产者协作取消

`xrtPromiseProducerBindTakeV2` 在 V1 的同一真实 producer 节点上增加
`xfutureproducercancellationv1` 能力，不添加 Watch、隐藏引用或额外图边。
Bind 仍只接受尚未发布、无 waiter、唯一 Promise 端的私有新建 pair；
成功转移一个 producer 引用，拒绝时不消费。V1 和原有图准入合同不变。

描述表须是全 Future 寿命内不变的常驻代码。Retain 在 Future 锁和本次
mutation 内，仅获取一个真实引用；禁止 Future 重入、分配、等待工作/
回调、执行语义或最后引用释放。Request 在本次 API 锁与 mutation 外、
持该真实引用执行，只能唤醒已受理工作，不得内联语言 CFG 或虚构终态。
随后由原 ownership policy 的 Drop 归还该引用。调用者自己的外层 scope
不会被暂停；若 Request 会同步回调退役，调用者也必须在 scope 外请求。

只有 `xrtFutureCancel` 的第一次成功显式令牌请求会路由到 Request；
原始 token 请求、父 token 传播和 PromiseClose 不提供这一交付保证。
终态发布可能与 Request 竞争，由 retained producer 判断是否仍有激活。
消费端丢弃不是取消，重复请求不重复交付。该能力不证明 producer/子节点
可被图收集；collector 仍按已有物理 ownership policy 独立准入。

已有 bridge 扩展与此 producer 能力不同：`xrtFutureBridgeWatchOwnedV1`
显式安装一个真实 owned cancel Watch（成功消费 Data 引用，失败不消费）；
`xrtFutureBridgeWatchOwnershipV1` 在 whole-graph freeze 下读取该 Watch
的物理引用，不包含借用 Promise，也不认证 embedding owner 的生命周期。
bridge 仍由 owner 串行装配/卸载，未知或在途状态拒绝投影。

### 协作冻结与完整状态转换

Future/Promise 的强引用、生产端双计数、最后销毁、终态发布、转发和 Watch
装配/摘除/通知已经接入 `xrtOwnershipMutationBegin/ScopeEnd`。准入先于
Future 的内部锁，覆盖状态保留、取消通知、发布、迭代通知队列和 Release
尾部；`FutureValue` 在锁内增加失败错误引用时也有外层准入。繁忙 freeze
不会排队升级，已有回调可继续嵌套普通操作；错误或重复发布仍保留原行为。

Any/All/Race 的唯一工厂以 Publishing/Active 状态和短 mutation 保护装配、
完成及回滚；明确认证的原生通知与映射回调在 API 自身 scope 外执行，私有或
在途组拒绝检查。旧映射回调及 continuation 工厂仍保持原有保守隔离。内部
waiter Add/Detach/Remove 也独立参与，覆盖不经过公开 Watch 的调用者。

原生 FutureWait 和协程 Await 的等待/park 本体不持有长期 mutation：等待
需要的真实 Future 强引用依然存在并计作根，只有拥有边的装配/移除受保护。
一个仍 Pending 的原生等待不会因此阻止整个 XRT 域取得 freeze。并发注销时，
通知方和注销方分别保有 scope；通知方覆盖其原有 Release 尾部，因此整体
不能在半完成状态冻结。这不改变 Remove 的原返回时点：Calling 清零后的
Release 仍由通知方完成，不能据此认为 Remove 新增了等待 Release 的保证。

这不提供模块环收集、候选接管或代码驻留。调用方自定义 Trace/Data、任务/
传输控制块及生成的存储仍需完整参与合同；旧不透明 waiter 不变成可检查叶。
持有 freeze 时禁止启动任意用户回调、阻塞等待或 park，不能因同线程允许
嵌套而忽略这些限制。专项 `--suite future_scope_tests` 每个程序验证 100 个
冻结转换、130 个在途回调/工厂/析构窗口、20 个并发注销和 10 个真实 Pending
原生等待；检查图和 allocator 平衡，不把这些专项当完整全图收集验收。

### 一次受理的聚合映射

`xrtFutureAllMapOwnedTraced`、`xrtFutureAnyMapOwnedTraced` 和
`xrtFutureRaceMapOwnedTraced` 把结果转换纳入原生聚合器的一次启动事务。
源引用、Promise、取消监听和上下文均在激活源监听之前准备完毕；返回 NULL
不接管用户上下文、不调用映射/析构/Trace，也不取消输入。受理之后即使映射
分配结果失败，也返回具有失败终态的 Future，而不是伪装成未启动。

映射回调借用 `xfutureall`/`xfuturepick` 和输出 Promise，只执行同步的短转换。
回调必须在返回前完成或转发输出；未完成的输出会关闭，不能保留描述对象或
延后使用该 Promise。上下文在映射或取消后、最后一个源回调释放其引用时析构。
Trace 描述 `Destroy(data, destroyData)` 真正释放的槽；独占上下文折入组节点，
共享 RC 上下文单独入图。组内重复源槽不能去重；未结束组由输出 producer 和
实际注册拥有，不再遗留创建者的独立 operation base reference。

旧 Any/All/Race 保留原有协调结果与取消语义。映射接口不提供并发全图安全点，
也不替用户保持映射回调/Trace/Drop 所在代码驻留。
可复现检查：`tools/check_future_map_ownership.ps1 -Directory out/new-evidence`。

### Future/Promise 视图

`xrtFutureOwnership` 和 `xrtPromiseOwnership` 返回同一物理控制块的借用视图。
每次 FutureRef/PromiseRef 都计入该节点的真实强引用；不能另造 Promise 节点，
也不能仅凭消费端没有引用就回收仍有生产者的 Future。

`xrtPromiseResolveOwnedTraced(promise, value, destroy, data, trace)` 在终态发布
时一并发布析构和 `xfutureownershiptrace`。trace 必须描述 destroy 实际释放的
value/data 的所有拥有槽；独占盒子折入边，共享 RC 盒子单独入图。成功转移
所有权；无效参数或重复完成不接管任何资源，也不执行 destroy/trace。旧
ResolveOwned 的拥有语义不变，但没有完整适配器时图检查明确失败。

视图同时包含转发源 Future、取消令牌父链和错误 cause 链。为此新增
`xrtCancelOwnership`（强父边，不含借用 watch 链）及 `xrtErrorOwnership`
（cause 强边；静态永生错误返回空视图）。直接 Resolve 的结果是借用，不
伪造强边。带未知注册 waiter 的 Future 拒绝检查；pending 且没有 waiter
可检查，生产者引用仍按实际计数作为根。

这些接口不建立并发安全点、不收集环、不保活生成代码。调用者须保证全图
静止、没有正在执行的通知/释放，并让全部 Trace/Destroy 代码从检查到最终
提交保持驻留。完成通知后的 frame/Watch 拥有关系仍需专门适配。

回归入口：`tools/check_future_ownership.ps1`，模块化/单头、GCC/TinyCC 独立
验证 Promise 别名、转发、结果与上下文重复边、错误/取消父链、内部环、
分配失败原子性及逐轮内存收支。它不是语言模块自动退役的验收证明。

## 类型与常量

### `xfuturestate`

Future 终态明确区分成功、失败、协作取消和生产端关闭。

```c
typedef enum xfuturestate {
	XFUTURE_PENDING = 0,
	XFUTURE_RESOLVED = 1,
	XFUTURE_FAILED = 2,
	XFUTURE_CANCELLED = 3,
	XFUTURE_CLOSED = 4
} xfuturestate;
```

| 值 | 语义 |
|---|---|
| `XFUTURE_PENDING` | 等待中 |
| `XFUTURE_RESOLVED` | RESOLVED |
| `XFUTURE_FAILED` | 已失败 |
| `XFUTURE_CANCELLED` | 已取消 |
| `XFUTURE_CLOSED` | 已关闭 |


### `xfutureresult`

Future 结果只借用值和错误，其生命周期由 Future 引用保护。

```c
typedef struct xfutureresult {
	xfuturestate State;
	ptr Value;
	const xerror* Error;
} xfutureresult;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `State` | `xfuturestate` | 状态 |
| `Value` | `ptr` | 值 |
| `Error` | `const xerror*` | 错误输出 |


### `xfuturewatch`

Watch 的内部链表和并发状态保持不透明。

```c
typedef union xfuturewatch {
	uint64 Alignment;
	uint8 Storage[XRT_FUTURE_WATCH_STORAGE_SIZE];
} xfuturewatch;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Alignment` | `uint64` | 对齐（二次幂） |


### `xfuturewatchresult`

注册结果区分错误、Future 已完成和成功进入等待链。

```c
typedef enum xfuturewatchresult {
	XFUTURE_WATCH_ERROR = -1,
	XFUTURE_WATCH_READY = 0,
	XFUTURE_WATCH_PENDING = 1
} xfuturewatchresult;
```

| 值 | 语义 |
|---|---|
| `XFUTURE_WATCH_ERROR` | 失败 |
| `XFUTURE_WATCH_READY` | 就绪 |
| `XFUTURE_WATCH_PENDING` | 等待事件期间 |


### `xfuturepick`

Any 与 Race 的结果借用胜出源 Future；组合 Future 负责保留该引用。

```c
typedef struct xfuturepick {
	size_t Index;
	xfuture* Future;
} xfuturepick;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Index` | `size_t` | 索引 |
| `Future` | `xfuture*` | Future |


### `xfutureall`

All 的结果按输入顺序借用全部源 Future；组合 Future 负责保留这些引用。

```c
typedef struct xfutureall {
	size_t Count;
	xfuture* const* Futures;
} xfutureall;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Count` | `size_t` | 数量 |
| `Futures` | `xfuture* const*` | Futures |


### `xfuture`

Future 是只读共享结果，Promise 是唯一终态写入端。

```c
typedef struct xfuture xfuture;
```

不透明句柄或别名；生命周期与所有权见各使用方 API 节。


### `xpromise`

Promise 对象（不透明）：解析端单写、Future 端多读的一次性同步原语，随 future_bridge 启用。


```c
typedef struct xpromise xpromise;
```

不透明句柄或别名；生命周期与所有权见各使用方 API 节。


### `xfuturewatchproc`

Watch 回调在线程安全的 Future 完成路径中执行，不得重入同一个 Watch。

```c
typedef void (*xfuturewatchproc)(ptr pData);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


### `xfuturewatchreleaseproc`

Watch 释放过程在线性化完成通知或成功摘除后执行一次。

```c
typedef void (*xfuturewatchreleaseproc)(ptr pData);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


### `xfuturefreeproc`

成功值析构过程接收创建者提供的值和上下文。

```c
typedef void (*xfuturefreeproc)(ptr pValue, ptr pData);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


### `xfuturecontinueproc`

延续过程借用源结果和输出 Promise；保留 Promise 时必须先增加引用。

```c
typedef void (*xfuturecontinueproc)(
	const xfutureresult* pInput,
	xpromise* pOutput,
	ptr pData
);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


### `xfuturefinallyproc`

Finally 过程只观察源结果，输出 Future 自动安全透传源终态。

```c
typedef void (*xfuturefinallyproc)(const xfutureresult* pInput, ptr pData);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


### `xfuturebridge`

Future 桥的内部状态保持不透明，可直接嵌入异步操作上下文。

```c
typedef union xfuturebridge {
	uint64 Alignment;
	uint8 Storage[XRT_FUTURE_BRIDGE_STORAGE_SIZE];
} xfuturebridge;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Alignment` | `uint64` | 对齐（二次幂） |


### `xtlsstreamconfig`

两个超时都使用毫秒；零值显式关闭对应计时器。 AsyncBytesLimit 和 AsyncCountLimit 是未完成操作的独立硬边界， AsyncBatch 限制一次 Worker 轮转完成的操作数。

```c
typedef struct xtlsstreamconfig {
	int64 HandshakeTimeout;
	int64 CloseTimeout;
	size_t AsyncBytesLimit;
	uint32 AsyncCountLimit;
	uint32 AsyncBatch;
} xtlsstreamconfig;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `HandshakeTimeout` | `uint64` | HandshakeTimeout |
| `CloseTimeout` | `uint64` | CloseTimeout |
| `AsyncBytesLimit` | `size_t` | AsyncBytesLimit |
| `AsyncCountLimit` | `uint32` | AsyncCountLimit |
| `AsyncBatch` | `uint32` | AsyncBatch |


### `xtlsstreamstate`

FAILED 保存 TLS 或传输根因；CLOSED 只表示完成认证关闭。

```c
typedef enum xtlsstreamstate {
	XTLS_STREAM_CONNECTING = 0,
	XTLS_STREAM_HANDSHAKE,
	XTLS_STREAM_OPEN,
	XTLS_STREAM_CLOSING,
	XTLS_STREAM_CLOSED,
	XTLS_STREAM_FAILED
} xtlsstreamstate;
```

| 值 | 语义 |
|---|---|
| `XTLS_STREAM_CONNECTING` | 连接中 |
| `XTLS_STREAM_HANDSHAKE` | 握手阶段 |
| `XTLS_STREAM_OPEN` | 开放（握手完成） |
| `XTLS_STREAM_CLOSING` | 关闭中 |
| `XTLS_STREAM_CLOSED` | 已关闭 |
| `XTLS_STREAM_FAILED` | 已失败 |


### `xtlsstreamwait`

条件 Future 是水平条件；END 表示收到认证 close_notify， CLOSE 表示底层传输和 TLS 组合对象进入最终终态。

```c
typedef enum xtlsstreamwait {
	XTLS_STREAM_WAIT_OPEN = 0,
	XTLS_STREAM_WAIT_READ,
	XTLS_STREAM_WAIT_WRITE,
	XTLS_STREAM_WAIT_DRAIN,
	XTLS_STREAM_WAIT_END,
	XTLS_STREAM_WAIT_CLOSE
} xtlsstreamwait;
```

| 值 | 语义 |
|---|---|
| `XTLS_STREAM_WAIT_OPEN` | 等待开放 |
| `XTLS_STREAM_WAIT_READ` | 读方向 |
| `XTLS_STREAM_WAIT_WRITE` | 写方向 |
| `XTLS_STREAM_WAIT_DRAIN` | 排空策略 |
| `XTLS_STREAM_WAIT_END` | 等待关闭完成 |
| `XTLS_STREAM_WAIT_CLOSE` | 等待关闭 |


### `xtlsdialstate`

Dial 状态区分名称解析、TCP 连接和 TLS 握手三个可取消阶段。

```c
typedef enum xtlsdialstate {
	XTLS_DIAL_RESOLVING = 0,
	XTLS_DIAL_CONNECTING,
	XTLS_DIAL_HANDSHAKE,
	XTLS_DIAL_CONNECTED,
	XTLS_DIAL_FAILED,
	XTLS_DIAL_CANCELLED
} xtlsdialstate;
```

| 值 | 语义 |
|---|---|
| `XTLS_DIAL_RESOLVING` | 解析中 |
| `XTLS_DIAL_CONNECTING` | 连接中 |
| `XTLS_DIAL_HANDSHAKE` | 握手阶段 |
| `XTLS_DIAL_CONNECTED` | 已连接 |
| `XTLS_DIAL_FAILED` | 已失败 |
| `XTLS_DIAL_CANCELLED` | 已取消 |


### `xtlsdialconfig`

Timeout 覆盖 DNS、TCP 和 TLS 全过程；零值只保留各阶段超时。

```c
typedef struct xtlsdialconfig {
	xnetdialconfig Transport;
	xtlsstreamconfig Stream;
	int64 Timeout;
	bool ServerNameFromHost;
} xtlsdialconfig;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Transport` | `xnetdialconfig` | Transport |
| `Stream` | `xtlsstreamconfig` | 流选择 |
| `Timeout` | `int64` | 超时（毫秒） |
| `ServerNameFromHost` | `bool` | ServerNameFromHost |


### `xtlsstreamevents`

全部回调都在底层 TCP Stream 所属 Worker 上串行执行。

```c
typedef struct xtlsstreamevents {
	void (*Open)(xtlsstream* pStream, ptr pData);
	void (*Read)(xtlsstream* pStream,
		const xnetbuf* pBuffer, ptr pData);
	void (*End)(xtlsstream* pStream, ptr pData);
	void (*Writable)(xtlsstream* pStream, ptr pData);
	void (*Drain)(xtlsstream* pStream, ptr pData);
	void (*Close)(xtlsstream* pStream, xnetresult Result,
		const xerror* pError, ptr pData);
	/*
		客户端恢复队列新增票据时发布边沿；未启用恢复实现时不会调用。
		回调使用 xrtTlsClientTakeResume 接管一张或全部票据。
	*/
	void (*Ticket)(xtlsstream* pStream, ptr pData);
} xtlsstreamevents;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Open` | `void (*Open)(xtlsstream* pStream, ptr pData)` | 流开放（握手完成） |
| `Read` | `void (*Read)(xtlsstream* pStream, const xnetbuf* pBuffer, ptr pData)` | 收到解密缓冲 |
| `End` | `void (*End)(xtlsstream* pStream, ptr pData)` | 对端写关闭 |
| `Writable` | `void (*Writable)(xtlsstream* pStream, ptr pData)` | 发送预算可用 |
| `Drain` | `void (*Drain)(xtlsstream* pStream, ptr pData)` | 发送队列排空 |
| `Close` | `void (*Close)(xtlsstream* pStream, xnetresult Result, const xerror* pError, ptr pData)` | 流关闭（含错误） |


### `xtlslistenerstate`

Listener 只发布已经完成 TLS 握手的 Stream，关闭监听不会隐式关闭已发布连接。

```c
typedef enum xtlslistenerstate {
	XTLS_LISTENER_OPEN = 0,
	XTLS_LISTENER_CLOSING,
	XTLS_LISTENER_CLOSED
} xtlslistenerstate;
```

| 值 | 语义 |
|---|---|
| `XTLS_LISTENER_OPEN` | 监听中 |
| `XTLS_LISTENER_CLOSING` | 关闭中 |
| `XTLS_LISTENER_CLOSED` | 已关闭 |


### `xtlslistenerevents`

Accept 在目标 Stream 的 Worker 上执行，返回 true 后接管一个 Stream 引用。 Error 只报告监听层错误；单连接握手失败通过 HandshakeError 独立报告。

```c
typedef struct xtlslistenerevents {
	bool (*Accept)(xtlslistener* pListener,
		xtlsstream* pStream, ptr pData);
	void (*HandshakeError)(xtlslistener* pListener,
		const xerror* pError, ptr pData);
	void (*Error)(xtlslistener* pListener,
		const xerror* pError, ptr pData);
	void (*Close)(xtlslistener* pListener, ptr pData);
} xtlslistenerevents;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Accept` | `bool (*Accept)(xtlslistener* pListener, xtlsstream* pStream, ptr pData)` | 新 TLS 流就绪 |
| `Close` | `void (*Close)(xtlslistener* pListener, ptr pData)` | 监听器关闭 |


### `xtlslistenerconfig`

Listen 负责 TCP 接入，Tls 和 Stream 负责每条连接的 TLS 会话与组合层限制。 AcceptQueueLimit 只限制完成握手但尚未被 pull/Future 消费的连接； HandshakeLimit 在分配 TLS 会话前硬性限制并发握手数。 初始化默认完成队列 1024 条、并发握手 128 条，均可显式调整。

```c
typedef struct xtlslistenerconfig {
	xnetlistenconfig Listen;
	xtlsserverconfig Tls;
	xtlsstreamconfig Stream;
	uint32 AcceptQueueLimit;
	uint32 HandshakeLimit;
} xtlslistenerconfig;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Listen` | `xnetlistenconfig` | Listen |
| `Tls` | `xtlsserverconfig` | Tls |
| `Stream` | `xtlsstreamconfig` | 流选择 |
| `AcceptQueueLimit` | `uint32` | AcceptQueueLimit |
| `HandshakeLimit` | `uint32` | HandshakeLimit |


### `xtlslistenerstats`

统计值均为并发快照，累计计数在关闭后仍可读取。

```c
typedef struct xtlslistenerstats {
	xtlslistenerstate State;
	uint64 Handshakes;
	uint64 Accepted;
	uint64 Rejected;
	uint64 HandshakeErrors;
	uint32 ActiveHandshakes;
	uint32 PeakHandshakes;
	uint32 QueuedAccepts;
	uint32 PeakQueuedAccepts;
	uint32 AcceptWaiters;
} xtlslistenerstats;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `State` | `xtlslistenerstate` | 状态 |
| `Handshakes` | `uint64` | Handshakes |
| `Accepted` | `uint64` | Accepted |
| `Rejected` | `uint64` | Rejected |
| `HandshakeErrors` | `uint64` | HandshakeErrors |
| `ActiveHandshakes` | `uint32` | ActiveHandshakes |
| `PeakHandshakes` | `uint32` | PeakHandshakes |
| `QueuedAccepts` | `uint32` | QueuedAccepts |
| `PeakQueuedAccepts` | `uint32` | PeakQueuedAccepts |
| `AcceptWaiters` | `uint32` | AcceptWaiters |


### `xtlsstream`

公开句柄声明不随 TLS Stream 实现裁剪变化。

```c
typedef struct xtlsstream xtlsstream;
```

不透明句柄或别名；生命周期与所有权见各使用方 API 节。


### `xtlslistener`

TLS 监听器（不透明）：在 TCP 监听器上完成 TLS 接受。


TLS 监听器（不透明）：在 TCP 监听器上完成 TLS 接受，产出 TLS 组合流。


```c
typedef struct xtlslistener xtlslistener;
```

不透明句柄或别名；生命周期与所有权见各使用方 API 节。


### `xtlsdial`

托管 TLS 拨号对象（不透明）：串联 TCP 拨号与 TLS 握手。


托管 TLS 拨号对象（不透明）：串联 TCP 拨号与 TLS 握手，完成时经回调移交 TLS 流。


```c
typedef struct xtlsdial xtlsdial;
```

不透明句柄或别名；生命周期与所有权见各使用方 API 节。


### `xtlsdialproc`

成功回调接管 TLS Stream 引用；失败时 Stream 为空且 Error 只在回调期间借用。

```c
typedef void (*xtlsdialproc)(
	xtlsdial* pDial,
	xnetresult Result,
	xtlsstream* pStream,
	const xerror* pError,
	ptr pData
);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


### 常量总表

| 常量 | 值 | 语义 |
|---|---|---|
| `XTLS_STREAM_HANDSHAKE_TIMEOUT_DEFAULT` | `INT64_C(10000)` | 握手阶段超时默认值 |
| `XTLS_STREAM_CLOSE_TIMEOUT_DEFAULT` | `INT64_C(5000)` | CLOSE超时默认值 |
| `XTLS_STREAM_ASYNC_BYTES_DEFAULT` | `((size_t)1048576u)` | ASYNCBYTES默认值 |
| `XTLS_STREAM_ASYNC_COUNT_DEFAULT` | `UINT32_C(1024)` | ASYNC数量默认值 |
| `XTLS_STREAM_ASYNC_BATCH_DEFAULT` | `UINT32_C(64)` | ASYNCBATCH默认值 |

## 裁剪与分层

| 层 | 裁剪宏 | 依赖 | 能力 |
| --- | --- | --- | --- |
| Future 核心 | `XRT_FEATURE_FUTURE` | `cancel` | 结果、所有权、同步等待、协作取消 |
| Future 适配桥 | `XRT_FEATURE_FUTURE_BRIDGE` | `future`、`thread`、`atomic` | 异步操作、Promise 与取消监听的一次性装配 |
| Future 延续 | `XRT_FEATURE_FUTURE_CONTINUE` | `future` | Continue、Then、Catch、Finally 与安全结果透传 |
| Future 组合器 | `XRT_FEATURE_FUTURE_COMBINE` | `future` | Any、All、Race 与源结果保活 |
| 协程等待桥 | `XRT_FEATURE_FUTURE_COROUTINE` | `future`、`coroutine_scheduler` | 不阻塞调度线程的 await |

延续链、线程池执行器和结构化任务组属于后续独立层，不会增加只需要 Future 核心的程序体积。

## 统一等待边界

当前契约不再提供 `xwaitsrc` 或网络专用 `xnetwaitsrc`。异步操作直接返回同一种
`xfuture`：Future 同时携带终态、成功值、结构化错误、取消入口和所有权，因此线程
等待、协程 Await、延续、组合器和 TaskGroup 不需要先把它包装成另一个等待对象。

TCP 可读、可写、Drain、Accept 等只表示条件就绪的场景仍通过对应的
`xrtNet*WaitAsync` 返回 Future；真正接收数据或建立连接的操作返回拥有结果的 Future。
这种分层保留“只观察条件”和“取得结果”两类能力，但不复制 bool、`xnet_result` 和
Future 终态三套互相转换的状态模型。

需要组合不同对象类型时，上层只保存 `xfuture*`，通过 Any、All、Race 或 TaskGroup
协调；完成后按创建该 Future 的操作契约解释值。底层事件端口的 readiness/completion
观察仍属于网络引擎内部原语，不作为跨模块类型擦除接口泄漏到业务层。

## 状态

`xfuturestate` 只有五个稳定状态：

- `XFUTURE_PENDING`：生产端尚未写入结果。
- `XFUTURE_RESOLVED`：成功，可读取 `Value`。
- `XFUTURE_FAILED`：失败，可读取不可变 `xerror`。
- `XFUTURE_CANCELLED`：生产过程确认以取消结束。
- `XFUTURE_CLOSED`：最后一个生产端在未完成时离开，或显式关闭。

等待一个失败、取消或关闭的 Future 仍返回 `XWAIT_OK`，因为等待动作已经完成。调用方随后通过 `xrtFutureState` 或 `xrtFutureResult` 判断操作结果。`XWAIT_TIMEOUT` 和 `XWAIT_CANCELLED` 只描述等待者自身提前停止等待。

### `xrtFutureState`

返回 Future 状态快照；参数无效时返回 `CLOSED` 并设置错误。

```c
xfuturestate xrtFutureState(const xfuture* pFuture);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 允许空 | 目标 Future |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XFUTURE_PENDING` | 等待中 | — |
| `XFUTURE_RESOLVED` | 已完成 | — |
| `XFUTURE_FAILED` | 已失败 | — |
| `XFUTURE_CANCELLED` | 已取消 | — |
| `XFUTURE_CLOSED` | 已关闭 | — |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/future_tour · Promise 补集](../../examples/concurrency/future_tour/main.c) · 观察

```c
			(xrtFutureState(pSourceFut) != XFUTURE_FAILED) ) {
```



### `xrtFutureDone`

判断 Future 是否已经进入任一不可变终态。

```c
bool xrtFutureDone(const xfuture* pFuture);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 允许空 | 目标 Future |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已终态（RESOLVED/FAILED/CANCELLED/CLOSED） | — |
| `false` | 仍待定或参数非法 | — |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/future_tour · 等待族](../../examples/concurrency/future_tour/main.c) · 观察

```c
	if ( (pPromise == NULL) || (pFut1 == NULL) ||
		xrtFutureDone(pFut1) ||
```



## 创建与生命周期

```c
xfuture* pFuture;
xpromise* pPromise = xrtPromiseCreate(&pFuture, pParentCancel);
```

创建成功后，调用方各拥有一个 Promise 和 Future 引用。`pParentCancel` 可以为空；非空时，新 Future 的取消令牌继承父链。`xrtPromiseRef`、`xrtFutureRef` 分别增加端点引用，`xrtPromiseDestroy`、`xrtFutureDestroy` 分别释放。

最后一个 Promise 引用在 Pending 状态释放时，Future 自动进入 `XFUTURE_CLOSED` 并请求取消，避免消费者永久等待。已经完成的 Future 不会因 Promise 释放而改变状态或取消令牌。

Future 的内部完成监听按注册顺序执行。嵌套完成会追加到当前 Fiber 或线程的无分配派发队列，由最外层完成调用迭代排空；因此组合器和后续延续链的级联深度不会转化为 C 调用栈深度。

### `xrtPromiseCreate`

创建一对 Future/Promise；父取消令牌为空时使用独立取消源。

```c
xpromise* xrtPromiseCreate(xfuture** ppFuture, xcancel* pParentCancel);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `ppFuture` | 输出 | 非空 | 接收消费端 Future |
| `pParentCancel` | 输入 | 允许空 | 父取消令牌；触发时级联到此 Future |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 生产端 Promise（初始引用 1） | — |
| `NULL` | 创建失败 | `XERR_MEMORY` |

#### 错误

- `XERR_MEMORY` — 分配失败

#### 范例

[concurrency/future · 基础](../../examples/concurrency/future/main.c) · 观察

```c
	pPromise = xrtPromiseCreate(&pFuture, NULL);
	if ( (pPromise == NULL) || !xrtPromiseResolve(pPromise, &iValue) ) {
```



### `xrtPromiseRef`

增加 Promise 生产端引用并返回原指针。

```c
xpromise* xrtPromiseRef(xpromise* pPromise);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPromise` | 输入 | 非空 | 目标 Promise |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 原指针，引用 +1 | — |
| `NULL` | 参数非法或引用耗尽 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/future_tour · Promise 补集](../../examples/concurrency/future_tour/main.c) · 观察

```c
		xpromise* pRef2 = xrtPromiseRef(pPromise);

		if ( (pRef2 != pPromise) ) {
			goto Cleanup;
		}
```



### `xrtPromiseDestroy`

释放生产端引用；最后一个未完成生产端会关闭 Future 并请求取消。

```c
void xrtPromiseDestroy(xpromise* pPromise);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPromise` | 输入 | 允许空 | 空 = 空操作 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 归零时 Future 进入 `CLOSED` 终态 | — |

#### 错误

- 无 — 释放不失败

#### 范例

[concurrency/future · 基础](../../examples/concurrency/future/main.c) · 观察

```c
	xrtPromiseDestroy(pPromise);
	xrtFutureDestroy(pFuture);
```



### `xrtFutureRef`

增加 Future 消费端引用并返回原指针。

```c
xfuture* xrtFutureRef(xfuture* pFuture);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 非空 | 目标 Future |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 原指针，引用 +1 | — |
| `NULL` | 参数非法或引用耗尽 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/future_tour · 等待族](../../examples/concurrency/future_tour/main.c) · 观察

```c
	pRef = xrtFutureRef(pFut1);
	if ( (pRef != pFut1) || !xrtPromiseResolve(pPromise, (ptr)1) ) {
```



### `xrtFutureDestroy`

释放 Future 消费端引用；空指针视为空操作。

```c
void xrtFutureDestroy(xfuture* pFuture);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 允许空 | 空 = 空操作 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 归零时释放值/错误与对象 | — |

#### 错误

- 无 — 释放不失败

#### 范例

[concurrency/future_combine · 收尾](../../examples/concurrency/future_combine/main.c) · 观察

```c
	xrtFutureDestroy(pRace);
```



## 无分配终态监听

`xfuturewatch` 是调用方提供存储的底层终态监听节点，使用
`XRT_FUTURE_WATCH_STORAGE_SIZE` 固定不透明空间，不为每次监听分配内存。
`xfuturewatchproc` 接收通知上下文；可选的 `xfuturewatchreleaseproc` 在节点被
Future 接管后，于完成通知或成功摘除时执行一次。

```c
bool xrtFutureWatchInit(
	xfuturewatch* pWatch,
	xfuturewatchproc pNotify,
	xfuturewatchreleaseproc pRelease,
	ptr pData
);
xfuturewatchresult xrtFutureWatchAdd(
	xfuture* pFuture,
	xfuturewatch* pWatch
);
bool xrtFutureWatchDetach(xfuture* pFuture, xfuturewatch* pWatch);
void xrtFutureWatchRemove(xfuture* pFuture, xfuturewatch* pWatch);
```

`xrtFutureWatchAdd` 返回 `XFUTURE_WATCH_PENDING` 时，Future 已接管节点；返回
`XFUTURE_WATCH_READY` 时源已经完成，节点仍归调用方且不会执行 Release；
`XFUTURE_WATCH_ERROR` 表示参数或状态无效。`xrtFutureWatchDetach` 只尝试摘除尚未
开始通知的节点，成功时同步执行 Release；`xrtFutureWatchRemove` 还会等待已经开始的
通知结束，不能从该 Watch 自己的通知中调用。`xfuturewatchresult` 只描述注册结果，
不替代 Future 的终态。

### `xrtPromiseResolve`

以借用方式完成成功结果，值的生命周期由调用方保证。

```c
bool xrtPromiseResolve(xpromise* pPromise, ptr pValue);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPromise` | 输入 | 非空、待定 | 目标 Promise |
| `pValue` | 输入 | 借用，允许 `NULL` | 成功值，调用方保证其有效期 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已发布 `RESOLVED` 终态 | — |
| `false` | 已完成或参数非法 | `XERR_STATE` / `XERR_ARGUMENT` |

#### 错误

- `XERR_STATE` — 已进入终态（Promise 只能完成一次）或对象状态非法
- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/future · 基础](../../examples/concurrency/future/main.c) · 观察

```c
	if ( (pPromise == NULL) || !xrtPromiseResolve(pPromise, &iValue) ) {
```



### `xrtPromiseResolveOwned`

转移成功值所有权；完成失败时所有权仍归调用方。

```c
bool xrtPromiseResolveOwned(
	xpromise* pPromise,
	ptr pValue,
	xfuturefreeproc pDestroy,
	ptr pDestroyData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPromise` | 输入 | 非空、待定 | 目标 Promise |
| `pValue` | 输入 | 成功后移交 | 拥有值 |
| `pDestroy` | 输入 | 非空 | 值析构过程 |
| `pDestroyData` | 输入 | 任意值 | 原样传给析构 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已完成；Future 归零时执行析构恰好一次 | — |
| `false` | 已完成 | 所有权仍归调用方 |

#### 错误

- `XERR_STATE` — 已进入终态（Promise 只能完成一次）或对象状态非法

#### 范例

[concurrency/worker · 结果移交](../../examples/concurrency/worker/main.c) · 观察

```c
		if ( !xrtPromiseResolveOwned(
			pPromise,
			pJob,
			workerJobFree,
			NULL
		) ) {
```



### `xrtPromiseReject`

以增加引用方式完成失败结果。

```c
bool xrtPromiseReject(xpromise* pPromise, const xerror* pError);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPromise` | 输入 | 非空、待定 | 目标 Promise |
| `pError` | 输入 | 非空 | 失败错误（内部增引用） |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已发布 `FAILED` 终态 | — |
| `false` | 已完成或参数非法 | `XERR_STATE` / `XERR_ARGUMENT` |

#### 错误

- `XERR_STATE` — 已进入终态（Promise 只能完成一次）或对象状态非法
- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/future_tour · Promise 补集](../../examples/concurrency/future_tour/main.c) · 观察

```c
		if ( (pFail == NULL) ||
			!xrtPromiseReject(pFail, pError) ) {
```



### `xrtPromiseForward`

把已进入终态的源 Future 结果安全透传到 Promise。

```c
bool xrtPromiseForward(xpromise* pPromise, xfuture* pSource);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPromise` | 输入 | 非空、待定 | 目标 Promise |
| `pSource` | 输入 | 非空、已终态 | 源 Future |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 源终态已透传 | — |
| `false` | 源待定或参数非法 | `XERR_STATE` / `XERR_ARGUMENT` |

#### 错误

- `XERR_STATE` — 已进入终态（Promise 只能完成一次）或对象状态非法
- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/future_tour · 透传](../../examples/concurrency/future_tour/main.c) · 观察

```c
			!xrtPromiseForward(pSource, pFailFut) ||
			!xrtPromiseDone(pSource) ||
```



## 结果与所有权

```c
bool xrtPromiseResolve(xpromise* pPromise, ptr pValue);
bool xrtPromiseResolveOwned(
	xpromise* pPromise,
	ptr pValue,
	xfuturefreeproc pDestroy,
	ptr pDestroyData
);
bool xrtPromiseReject(xpromise* pPromise, const xerror* pError);
bool xrtPromiseCancel(xpromise* pPromise);
bool xrtPromiseClose(xpromise* pPromise);
```

- `xrtPromiseResolve` 只借用值。调用方必须保证值至少活到全部 Future 引用释放之后。
- `xrtPromiseResolveOwned` 仅在成功完成时接管值；重复完成失败时，值仍归调用方。
- `xrtPromiseReject` 增加不可变错误引用，调用方仍释放自己的错误引用。
- 只有第一个终态写入成功。重复写入返回 `false` 并设置 `XERR_STATE`。
- Future 最后释放时执行 owned 值析构；析构过程在 Future 内部锁外运行。

`xrtFutureDone` 和 `xrtPromiseDone` 判断对应端点是否已经进入终态。`xrtFutureResult` 返回借用的 `xfutureresult`，`xrtFutureError` 直接返回失败终态中的借用错误。结果中的值和错误只在调用方继续持有 Future 引用时有效。Pending 返回 `false` 并设置 `XERR_AGAIN`。`xrtFutureValue` 是常见成功路径助手；对失败、取消或关闭状态调用时，会把对应结构化错误设置到当前执行上下文。

`xrtPromiseForward` 把一个已经进入终态的源 Future 安全透传到目标 Promise。失败错误会增加引用；成功值保持借用语义，同时由目标 Future 保留源引用。透传所有者链使用迭代释放，因此深延续链的销毁不会递归耗尽 C 调用栈。源仍为 Pending、目标已经完成或发生自透传时返回 `false`。

### `xrtFutureResult`

复制借用结果三元组（State/Value/Error）；尚未完成时返回 false 并设置 `AGAIN`。

```c
bool xrtFutureResult(const xfuture* pFuture, xfutureresult* pResult);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 非空 | 目标 Future |
| `pResult` | 输出 | 非空 | 接收借用快照 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 终态快照已写出（值/错误由 Future 引用保护） | — |
| `false` | 待定或参数非法 | `XERR_AGAIN`（待定） |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_AGAIN` — Future 仍待定

#### 范例

[network/tcp_server_sync · 接受结果](../../examples/network/tcp_server_sync/main.c) · 观察

```c
		!xrtFutureResult(pAccept, &Result) ||
		(Result.State != XFUTURE_RESOLVED) ) {
```



### `xrtFutureValue`

返回借用的成功值。成功时保留当前执行上下文已有的错误，因此即使当前有错误，
也不能据此把空值判为失败。允许空载荷时先调用 `xrtFutureResult`，
再检查快照的 `State`。使用借用结果期间必须持有 Future 引用。

```c
ptr xrtFutureValue(const xfuture* pFuture);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 非空 | 目标 Future |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 成功值（借用，由 Future 引用保护） | — |
| `NULL` | 成功且没有载荷（`XFUTURE_RESOLVED`） | 当前错误保持不变 |
| `NULL` | 仍待定、失败、取消、关闭或参数非法 | 对应错误已设置 |

#### 错误

- `XERR_ARGUMENT` — Future 指针为空
- `XERR_AGAIN` — Future 仍待定
- 失败终态 — 结构化错误设置到当前执行上下文
- 取消/关闭 — `XERR_CANCELLED` / `XERR_CLOSED` 设置

#### 范例

[concurrency/future · 基础](../../examples/concurrency/future/main.c) · 观察

```c
	if ( !xrtFutureResult(pFuture, &Result) || Result.State != XFUTURE_RESOLVED ) {
		goto cleanup;
	}
```



### `xrtFutureError`

返回失败终态借用的结构化错误，其他状态返回空指针。

```c
const xerror* xrtFutureError(const xfuture* pFuture);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 允许空 | 目标 Future |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 失败错误借用（存活到 Future 释放） | — |
| `NULL` | 非失败终态 | 纯查询 |

#### 错误

- 无 — 非失败状态返回空是查询结果

#### 范例

[network/resolver_future · 失败路径](../../examples/network/resolver_future/main.c) · 观察

```c
		const xerror* pError = xrtFutureError(pFuture);
```



## 取消

```c
bool xrtFutureCancel(xfuture* pFuture);
xcancel* xrtFutureCancelToken(const xfuture* pFuture);
xcancel* xrtPromiseCancelToken(const xpromise* pPromise);
```

`xrtFutureCancel` 只发出协作取消请求，Future 保持 Pending，直到生产端完成、确认取消或关闭。这样资源回收、内核 I/O 取消和任务退出不会被一个伪造终态掩盖。令牌访问函数返回新增引用，使用完毕后调用 `xrtCancelDestroy`。

生产过程可以处理取消后正常返回值；取消请求与最终状态是两个正交事实。只有 `xrtPromiseCancel` 才写入 `XFUTURE_CANCELLED`。

`xrtPromiseCancel`、`xrtPromiseClose` 和最后一个 Promise 引用的隐式关闭使用两阶段发布：先独占终态写入权并完成取消令牌通知，再发布 `CANCELLED`/`CLOSED`、唤醒等待者和执行 Future 回调。因此任何已经观察到取消或关闭终态的线程都必然也能观察到令牌已经请求；令牌监听执行期间 Future 仍显示为 Pending，但其他生产者已经不能抢占终态。取消监听不得等待同一个 Future 进入终态，否则会形成生产端自等待。

### `xrtFutureCancel`

请求生产过程协作取消；请求本身不伪造 Future 终态。

```c
bool xrtFutureCancel(xfuture* pFuture);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 非空 | 目标 Future |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 取消请求已发出（幂等） | — |
| `false` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[network/tcp_server_sync · 清理](../../examples/network/tcp_server_sync/main.c) · 观察

```c
		(void)xrtFutureCancel(pAccept);
```



### `xrtFutureCancelToken`

返回增加引用后的取消令牌，调用方使用完毕后必须 `xrtCancelDestroy` 释放。

```c
xcancel* xrtFutureCancelToken(const xfuture* pFuture);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 非空 | 目标 Future |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 引用 +1 的令牌 | — |
| `NULL` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/future_combine · 令牌](../../examples/concurrency/future_combine/main.c) · 观察

```c
	pFirstCancel = xrtFutureCancelToken(pFirst);
```



### `xrtPromiseCancelToken`

返回增加引用后的生产端取消令牌。

```c
xcancel* xrtPromiseCancelToken(const xpromise* pPromise);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPromise` | 输入 | 非空 | 目标 Promise |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 引用 +1 的令牌 | — |
| `NULL` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/worker · 令牌检查](../../examples/concurrency/worker/main.c) · 观察

```c
		xcancel* pCancel = xrtPromiseCancelToken(pPromise);
```



### `xrtPromiseCancel`

完成取消终态；令牌请求通知结束后才向等待者发布取消终态。

```c
bool xrtPromiseCancel(xpromise* pPromise);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPromise` | 输入 | 非空 | 目标 Promise |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已发布 `CANCELLED` 终态 | — |
| `false` | 已完成或参数非法 | `XERR_STATE` / `XERR_ARGUMENT` |

#### 错误

- `XERR_STATE` — 已进入终态（Promise 只能完成一次）或对象状态非法
- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/task_group_scope · 级联](../../examples/concurrency/task_group_scope/main.c) · 观察

```c
		!xrtPromiseCancel(pLeafPromise) ||
		(xrtFutureWait(pDone) != XWAIT_OK) ) {
```



## 同步等待

```c
xwaitresult xrtFutureWait(xfuture* pFuture);
xwaitresult xrtFutureWaitFor(xfuture* pFuture, int64 iTimeout);
xwaitresult xrtFutureWaitForCancel(
	xfuture* pFuture,
	int64 iTimeout,
	xcancel* pCancel
);
```

超时参数使用相对毫秒数。`0` 只检查当前状态，`XRT_WAIT_FOREVER` 表示无限等待，其他负数无效。正数超时按单调时钟计时，虚假唤醒不会重置时限。

多个线程可以等待同一个 Future。首次检查时，已进入终态的 Future 返回 `XWAIT_OK`。如果仍在等待，先检查令牌是否已取消，再判断是否超时。只有需要阻塞且传入了取消令牌时，才分配取消监听。注册后的取消回调与终态发布使用同一把 Future 锁。取消回调先取得锁且 Future 仍待定时，本次等待返回 `XWAIT_CANCELLED`，即使等待线程恢复前 Future 已完成。外部取消只停止本次等待。若要请求生产方取消，请另行调用 `xrtFutureCancel`。

### `xrtPromiseClose`

请求生产过程停止，并在令牌通知结束后发布关闭终态。

```c
bool xrtPromiseClose(xpromise* pPromise);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPromise` | 输入 | 非空 | 目标 Promise |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已发布 `CLOSED` 终态 | — |
| `false` | 已完成或参数非法 | `XERR_STATE` / `XERR_ARGUMENT` |

#### 错误

- `XERR_STATE` — 已进入终态（Promise 只能完成一次）或对象状态非法
- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/worker · 任务关闭](../../examples/concurrency/worker/main.c) · 观察

```c
	(void)xrtPromiseClose(pJob->Promise);
	xrtPromiseDestroy(pJob->Promise);
```



### `xrtPromiseDone`

判断 Promise 对应的 Future 是否已经完成。

```c
bool xrtPromiseDone(const xpromise* pPromise);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPromise` | 输入 | 允许空 | 目标 Promise |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | Future 已终态 | — |
| `false` | 待定或参数非法 | — |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/future_tour · Promise 补集](../../examples/concurrency/future_tour/main.c) · 观察

```c
			!xrtPromiseForward(pSource, pFailFut) ||
			!xrtPromiseDone(pSource) ||
```



### `xrtFutureWatchInit`

初始化一个尚未注册的无分配 Future Watch。

```c
bool xrtFutureWatchInit(
	xfuturewatch* pWatch,
	xfuturewatchproc pNotify,
	xfuturewatchreleaseproc pRelease,
	ptr pData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pWatch` | 输出 | 非空 | 调用方固定存储（64 字节） |
| `pNotify` | 输入 | 非空 | 终态通知回调 |
| `pRelease` | 输入 | 允许空 | Watch 释放过程（恰好一次） |
| `pData` | 输入 | 任意值 | 原样传给回调 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | Watch 已就绪 | — |
| `false` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/future_tour · Watch](../../examples/concurrency/future_tour/main.c) · 观察

```c
			!xrtFutureWatchInit(&Watch, exampleWatchNotify,
				exampleWatchRelease, NULL) ||
```



### `xrtFutureWatchAdd`

Future 未完成时注册 Watch；`READY` 时 Watch 未被接管且不执行 Release。

```c
xfuturewatchresult xrtFutureWatchAdd(
	xfuture* pFuture,
	xfuturewatch* pWatch
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 非空 | 目标 Future |
| `pWatch` | 输入 | 已 Init 且未注册 | Watch |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XFUTURE_WATCH_PENDING` | 已进入等待链，完成时执行 Notify | — |
| `XFUTURE_WATCH_READY` | Future 已终态；回调不执行、Release 不执行 | — |
| `XFUTURE_WATCH_ERROR` | 参数或状态错误 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — Watch 已注册到其他 Future

#### 范例

[concurrency/future_tour · Watch](../../examples/concurrency/future_tour/main.c) · 观察

```c
			(xrtFutureWatchAdd(pWF, &Watch) !=
				XFUTURE_WATCH_PENDING) ) {
```



## 协程等待

```c
xwaitresult xrtFutureAwait(xfuture* pFuture);
xwaitresult xrtFutureAwaitFor(xfuture* pFuture, int64 iTimeout);
```

这些函数只能在 `xcosched` 管理的协程中调用。等待节点由当前协程栈保存，不产生每次 await 堆分配；Future 可由任意线程完成，完成通知通过内部代际令牌投递回所属调度器。通知早于真正 park 时不会丢失，等待退出后也不会污染下一次 park；独立的公共 `xrtCoWake` 不会被 Await 清理过程误消费。提前唤醒、超时和协程取消都会安全摘除等待节点。

协程取消使 `Await` 返回 `XWAIT_CANCELLED`，但不改变被等待 Future 的状态，也不自动决定当前协程的终态。用户过程可以完成清理后正常返回；只有显式调用 `xrtCoConfirmCancel`，当前协程才以 `XCORO_TERM_CANCELLED` 终结。对于一次调用者独占的网络 Future，放弃操作时应先调用 `xrtFutureCancel`，让 TCP/UDP 等待节点及时摘除；共享 Future 则由拥有生产过程取消权的一层决定。

### `xrtFutureWatchDetach`

尝试摘除尚未开始通知的 Watch；成功时同步执行 Release。

```c
bool xrtFutureWatchDetach(
	xfuture* pFuture,
	xfuturewatch* pWatch
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 非空 | 目标 Future |
| `pWatch` | 输入 | 已注册 | 要摘除的 Watch |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已摘除并同步执行 Release | — |
| `false` | 通知已开始或参数非法 | `XERR_STATE` / `XERR_ARGUMENT` |

#### 错误

- `XERR_STATE` — 已进入终态（Promise 只能完成一次）或对象状态非法
- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/future_tour · Watch](../../examples/concurrency/future_tour/main.c) · 观察

```c
			!xrtFutureWatchDetach(pWF, &Watch) ) {
```



### `xrtFutureWatchRemove`

摘除 Watch 并等待已经开始的通知结束；禁止从自身通知中调用。

```c
void xrtFutureWatchRemove(
	xfuture* pFuture,
	xfuturewatch* pWatch
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 非空 | 目标 Future |
| `pWatch` | 输入 | 已注册 | 要移除的 Watch |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 返回后通知不再触发；Release 已执行 | — |

#### 错误

- `XERR_STATE` — 已进入终态（Promise 只能完成一次）或对象状态非法（从自身通知回调中调用会自等待死锁）

#### 范例

[concurrency/future_tour · Watch](../../examples/concurrency/future_tour/main.c) · 观察

```c
		xrtFutureWatchRemove(pWF, &Watch);
```



### `xrtFutureWait`

等待 Future 进入任一终态。

```c
xwaitresult xrtFutureWait(xfuture* pFuture);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 非空 | 目标 Future |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已终态 | — |
| `XWAIT_ERROR` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/future · 基础](../../examples/concurrency/future/main.c) · 观察

```c
	if ( xrtFutureWait(pFuture) != XWAIT_OK ) {
```




### `xrtFutureWaitFor`

在相对毫秒数内等待终态。

```c
xwaitresult xrtFutureWaitFor(xfuture* pFuture, int64 iTimeout);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 非空 | 目标 Future |
| `iTimeout` | 输入 | 毫秒 | 相对时限 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已终态 | — |
| `XWAIT_TIMEOUT` | 到期仍待定（不设错） | — |
| `XWAIT_ERROR` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/future_tour · 延续核对](../../examples/concurrency/future_tour/main.c) · 观察

```c
				(xrtFutureWaitFor(pCatch,
					EXAMPLE_TIMEOUT_MS) != XWAIT_OK) ||
```



### `xrtFutureWaitForCancel`

等待 Future 进入终态、超时或外部取消。可以立即返回时无需分配取消监听。

```c
xwaitresult xrtFutureWaitForCancel(
	xfuture* pFuture,
	int64 iTimeout,
	xcancel* pCancel
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 非空 | 目标 Future |
| `iTimeout` | 输入 | 毫秒 | 相对超时，`0` 只检查当前状态，`XRT_WAIT_FOREVER` 表示无限等待 |
| `pCancel` | 输入 | 允许空 | 取消令牌 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` / `XWAIT_TIMEOUT` | 终态/到期 | — |
| `XWAIT_CANCELLED` | 令牌触发（优先于迟到终态） | 不设错 |
| `XWAIT_ERROR` | 参数非法或取消监听分配失败 | `XERR_ARGUMENT` 或 `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — `pFuture` 为空或超时值非法
- `XERR_MEMORY` — 需要阻塞时无法分配取消监听

#### 范例

[concurrency/future_tour · 等待族](../../examples/concurrency/future_tour/main.c) · 观察

```c
		(xrtFutureWaitForCancel(pFut1,
			EXAMPLE_TIMEOUT_MS,
			pCancel) != XWAIT_CANCELLED) ) {
```


### `xrtFutureAwait`

在当前调度协程中挂起等待终态，不阻塞调度线程。

```c
xwaitresult xrtFutureAwait(xfuture* pFuture);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 非空 | 目标 Future |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已终态 | — |
| `XWAIT_ERROR` | 参数非法或非协程上下文 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在协程调度器内

#### 范例

[concurrency/future_coroutine · 挂起](../../examples/concurrency/future_coroutine/main.c) · 观察

```c
	if ( xrtFutureAwait(pFuture) != XWAIT_OK ) {
```



### `xrtFutureAwaitFor`

协程挂起到相对期限。

```c
xwaitresult xrtFutureAwaitFor(xfuture* pFuture, int64 iTimeout);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFuture` | 输入 | 非空 | 目标 Future |
| `iTimeout` | 输入 | 毫秒 | 相对期限 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` / `XWAIT_TIMEOUT` | 终态/到期 | — |
| `XWAIT_ERROR` | 参数/上下文错误 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在协程调度器内

#### 范例

参见已注册的 [examples/concurrency/report/main.c](../../examples/concurrency/report/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtFutureAwaitFor(pDone, INT64_C(2000));
```
### `xrtFutureContinue`

对源的任意终态执行延续过程；过程负责完成或保留输出 Promise。

```c
xfuture* xrtFutureContinue(
	xfuture* pSource,
	xfuturecontinueproc pProc,
	ptr pData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pSource` | 输入 | 非空 | 源 Future |
| `pProc` | 输入 | 非空 | 延续过程 |
| `pData` | 输入 | 任意值 | 原样传给过程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 输出 Future | — |
| `NULL` | 参数非法或 OOM | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/future_tour · 非 Owned 补齐](../../examples/concurrency/future_tour/main.c) · 观察

```c
			pAnyChain = xrtFutureContinue(pPlainF,
				exampleContinueAny, NULL);
```



### `xrtFutureContinueOwned`

执行任意终态延续，并在执行、跳过或取消后释放受理的数据。

```c
xfuture* xrtFutureContinueOwned(
	xfuture* pSource,
	xfuturecontinueproc pProc,
	ptr pData,
	xfuturefreeproc pDestroy,
	ptr pDestroyData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pSource` | 输入 | 非空 | 源 Future |
| `pProc` | 输入 | 非空 | 延续过程 |
| `pData` | 输入 | 任意值 | 原样传给过程 |
| `pDestroy` | 输入 | 非空 | 受理数据析构（跳过/执行/取消后恰好一次） |
| `pDestroyData` | 输入 | 任意值 | 原样传给析构 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 输出 Future | — |
| `NULL` | 参数非法或 OOM | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/future_tour · Owned 注册](../../examples/concurrency/future_tour/main.c) · 观察

```c
		pB = xrtFutureContinueOwned(pA, exampleContinueAny,
			NULL, exampleDestroy, NULL);
```



### `xrtFutureContinueOwnedCancelSource`

对独占源的任意终态执行延续；取消输出时同时请求取消源。只适用于不与其他消费者共享源的组合层。

```c
xfuture* xrtFutureContinueOwnedCancelSource(
	xfuture* pSource,
	xfuturecontinueproc pProc,
	ptr pData,
	xfuturefreeproc pDestroy,
	ptr pDestroyData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pSource` | 输入 | 非空 | 源 Future |
| `pProc` | 输入 | 非空 | 延续过程 |
| `pData` | 输入 | 任意值 | 原样传给过程 |
| `pDestroy` | 输入 | 非空 | 受理数据析构（跳过/执行/取消后恰好一次） |
| `pDestroyData` | 输入 | 任意值 | 原样传给析构 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 输出 Future | — |
| `NULL` | 参数非法或 OOM | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/future_tour · Owned 注册](../../examples/concurrency/future_tour/main.c) · 观察

```c
			xfuture* pG = xrtFutureContinueOwnedCancelSource(
				pD ? pD : pB, exampleContinueAny, NULL,
				exampleDestroy, NULL);
```



### `xrtFutureThen`

仅在源成功时执行延续；其他终态自动透传。

```c
xfuture* xrtFutureThen(
	xfuture* pSource,
	xfuturecontinueproc pProc,
	ptr pData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pSource` | 输入 | 非空 | 源 Future |
| `pProc` | 输入 | 非空 | 延续过程 |
| `pData` | 输入 | 任意值 | 原样传给过程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 输出 Future | — |
| `NULL` | 参数非法或 OOM | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/future_continue · 串联](../../examples/concurrency/future_continue/main.c) · 观察

```c
	pNext = xrtFutureThen(pSource, addFive, &iResult);
```



### `xrtFutureThenOwned`

仅在源成功时执行延续，并负责释放受理的数据。

```c
xfuture* xrtFutureThenOwned(
	xfuture* pSource,
	xfuturecontinueproc pProc,
	ptr pData,
	xfuturefreeproc pDestroy,
	ptr pDestroyData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pSource` | 输入 | 非空 | 源 Future |
| `pProc` | 输入 | 非空 | 延续过程 |
| `pData` | 输入 | 任意值 | 原样传给过程 |
| `pDestroy` | 输入 | 非空 | 受理数据析构（跳过/执行/取消后恰好一次） |
| `pDestroyData` | 输入 | 任意值 | 原样传给析构 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 输出 Future | — |
| `NULL` | 参数非法或 OOM | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/future_tour · 链](../../examples/concurrency/future_tour/main.c) · 观察

```c
		pChain = xrtFutureThenOwned(pPO ? pOk : NULL,
			exampleContinueAdd, NULL, exampleDestroy, NULL);
```



### `xrtFutureThenOwnedCancelSource`

仅在独占源成功时执行延续；取消输出时同时请求取消源。失败/取消/关闭仍按 Then 契约透传。

```c
xfuture* xrtFutureThenOwnedCancelSource(
	xfuture* pSource,
	xfuturecontinueproc pProc,
	ptr pData,
	xfuturefreeproc pDestroy,
	ptr pDestroyData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pSource` | 输入 | 非空 | 源 Future |
| `pProc` | 输入 | 非空 | 延续过程 |
| `pData` | 输入 | 任意值 | 原样传给过程 |
| `pDestroy` | 输入 | 非空 | 受理数据析构（跳过/执行/取消后恰好一次） |
| `pDestroyData` | 输入 | 任意值 | 原样传给析构 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 输出 Future | — |
| `NULL` | 参数非法或 OOM | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/future_tour · Owned 注册](../../examples/concurrency/future_tour/main.c) · 观察

```c
		pD = xrtFutureThenOwnedCancelSource(pC,
			exampleContinueAdd, NULL, exampleDestroy, NULL);
```



### `xrtFutureCatch`

仅在源失败时执行延续；成功、取消和关闭终态自动透传。

```c
xfuture* xrtFutureCatch(
	xfuture* pSource,
	xfuturecontinueproc pProc,
	ptr pData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pSource` | 输入 | 非空 | 源 Future |
| `pProc` | 输入 | 非空 | 延续过程 |
| `pData` | 输入 | 任意值 | 原样传给过程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 输出 Future | — |
| `NULL` | 参数非法或 OOM | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/future_tour · 非 Owned 补齐](../../examples/concurrency/future_tour/main.c) · 观察

```c
			pCatchChain = xrtFutureCatch(pPlainBad,
				exampleContinueRescue, NULL);
```



### `xrtFutureCatchOwned`

仅在源失败时执行延续，并负责释放受理的数据。

```c
xfuture* xrtFutureCatchOwned(
	xfuture* pSource,
	xfuturecontinueproc pProc,
	ptr pData,
	xfuturefreeproc pDestroy,
	ptr pDestroyData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pSource` | 输入 | 非空 | 源 Future |
| `pProc` | 输入 | 非空 | 延续过程 |
| `pData` | 输入 | 任意值 | 原样传给过程 |
| `pDestroy` | 输入 | 非空 | 受理数据析构（跳过/执行/取消后恰好一次） |
| `pDestroyData` | 输入 | 任意值 | 原样传给析构 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 输出 Future | — |
| `NULL` | 参数非法或 OOM | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/future_tour · 补救](../../examples/concurrency/future_tour/main.c) · 观察

```c
			xfuture* pCatch = xrtFutureCatchOwned(pBad,
				exampleContinueRescue, NULL,
				exampleDestroy, NULL);
```



### `xrtFutureFinally`

观察源的任意终态，再把原结果安全透传到输出 Future。

```c
xfuture* xrtFutureFinally(
	xfuture* pSource,
	xfuturefinallyproc pProc,
	ptr pData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pSource` | 输入 | 非空 | 源 Future |
| `pProc` | 输入 | 非空 | 延续过程 |
| `pData` | 输入 | 任意值 | 原样传给过程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 输出 Future | — |
| `NULL` | 参数非法或 OOM | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/future_tour · 观察](../../examples/concurrency/future_tour/main.c) · 观察

```c
			pFin = xrtFutureFinally(pFut2,
				exampleFinallyObserve, NULL);
```



### `xrtFutureFinallyOwned`

观察源的任意终态、透传结果，并负责释放受理的数据。

```c
xfuture* xrtFutureFinallyOwned(
	xfuture* pSource,
	xfuturefinallyproc pProc,
	ptr pData,
	xfuturefreeproc pDestroy,
	ptr pDestroyData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pSource` | 输入 | 非空 | 源 Future |
| `pProc` | 输入 | 非空 | 延续过程 |
| `pData` | 输入 | 任意值 | 原样传给过程 |
| `pDestroy` | 输入 | 非空 | 受理数据析构（跳过/执行/取消后恰好一次） |
| `pDestroyData` | 输入 | 任意值 | 原样传给析构 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 输出 Future | — |
| `NULL` | 参数非法或 OOM | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/future_tour · Owned 注册](../../examples/concurrency/future_tour/main.c) · 观察

```c
			xfuture* pF = xrtFutureFinallyOwned(pE,
				exampleFinallyObserve, NULL,
				exampleDestroy, NULL);
```



## 组合器

```c
xfuture* xrtFutureAny(xfuture* const* pFutures, size_t iCount);
xfuture* xrtFutureAll(xfuture* const* pFutures, size_t iCount);
xfuture* xrtFutureRace(xfuture* const* pFutures, size_t iCount);
```

组合器只协调多个 Future 的生命周期，不复制、不接管源值，也不把某个源的失败冒充为组合器自身失败：

- `Any` 在第一个源进入任意终态时，以 `xfuturepick` 成功完成，不改变其余源。
- `Race` 与 `Any` 的选择结果相同，随后向其余源发出协作取消请求；源生产端仍决定各自最终状态。
- `All` 等全部输入槽位进入终态后，以保序的 `xfutureall` 成功完成。重复源按重复槽位计数；空集合立即成功完成。
- 输入数量同时受连续分配大小和内部引用计数上限约束，超出任一边界都会在读取输入数组前以 `XERR_RANGE` 失败。
- `xfuturepick` 和 `xfutureall` 都是借用视图，只在持有组合 Future 引用时有效。组合器内部保留全部源引用，因此通过视图读取源结果不会悬空。
- 取消尚未完成的组合 Future 会确认组合器自身为 `XFUTURE_CANCELLED`、摘除全部源监听，并向源发出取消请求；源 Future 不会被伪造为已取消。

这种契约把“多个操作何时达到协调点”和“每个操作以什么结果结束”分开。调用方可以直接检查 `pPick->Future` 或 `pAll->Futures[i]` 的状态、值和结构化错误，也可以在上层任务组中实现失败即取消、收集全部错误等策略。

### `xrtFutureAny`

在任一源进入终态后，以 `xfuturepick` 成功完成；不改变其余源。

```c
xfuture* xrtFutureAny(xfuture* const* pFutures, size_t iCount);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFutures` | 输入 | 非空数组 | 源 Future 数组 |
| `iCount` | 输入 | `> 0` | 源数量 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 组合 Future；成功值为 `xfuturepick{Index,Future}` | — |
| `NULL` | 创建失败 | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/future_combine · Any](../../examples/concurrency/future_combine/main.c) · 观察

```c
	pAny = xrtFutureAny(arrFuture, 2);
```



### `xrtFutureAll`

在全部源进入终态后，以保序的 `xfutureall` 成功完成；空集合立即完成。

```c
xfuture* xrtFutureAll(xfuture* const* pFutures, size_t iCount);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFutures` | 输入 | 允许空（`iCount==0`） | 源数组 |
| `iCount` | 输入 | — | 源数量 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 组合 Future；成功值按输入顺序借用全部源 | — |
| `NULL` | 创建失败 | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/future_combine · All](../../examples/concurrency/future_combine/main.c) · 观察

```c
	pAll = xrtFutureAll(arrFuture, 2);
```



### `xrtFutureRace`

在任一源进入终态后完成，并向其余未完成源发出协作取消请求。

```c
xfuture* xrtFutureRace(xfuture* const* pFutures, size_t iCount);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pFutures` | 输入 | 非空数组 | 源 Future 数组 |
| `iCount` | 输入 | `> 0` | 源数量 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 组合 Future；其余源收到取消请求 | — |
| `NULL` | 创建失败 | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/future_combine · Race](../../examples/concurrency/future_combine/main.c) · 观察

```c
	pRace = xrtFutureRace(arrFuture, 2);
```



## Future 桥

桥解决"异步操作先返回 Future、结果稍后才到"的装配竞态：`Ready` 之前的终态写入被挂起，`Ready`/`Fail` 决定放行或回收。

### `xrtFutureBridgeInit`

使用一个已有 Promise 初始化桥；Promise 的所有权仍由调用方持有。桥解决"异步操作先返回 Future、结果稍后才到"的装配竞态。

```c
bool xrtFutureBridgeInit(
	xfuturebridge* pBridge,
	xpromise* pPromise
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pBridge` | 输出 | 非空、32 字节固定存储 | 可嵌入异步操作上下文 |
| `pPromise` | 输入 | 非空、借用 | 调用方持有的 Promise |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 桥已就绪 | — |
| `false` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/bridge_tour · Init](../../examples/concurrency/bridge_tour/main.c) · 观察

```c
		!xrtFutureBridgeInit(&Bridge2, pPromise2) ||
```



### `xrtFutureBridgeCreate`

创建 Future/Promise 对并初始化桥；返回的 Future 由调用方持有。

```c
xfuture* xrtFutureBridgeCreate(
	xfuturebridge* pBridge,
	xcancel* pParent
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pBridge` | 输出 | 非空 | 桥存储 |
| `pParent` | 输入 | 允许空 | 父取消令牌 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 消费端 Future | — |
| `NULL` | 创建失败 | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY`

#### 范例

[concurrency/bridge_tour · Create](../../examples/concurrency/bridge_tour/main.c) · 观察

```c
	pFuture = xrtFutureBridgeCreate(&Bridge, NULL);
```



### `xrtFutureBridgePromise`

返回桥借用的 Promise；调用方负责按原有所有权契约销毁它。

```c
xpromise* xrtFutureBridgePromise(
	const xfuturebridge* pBridge
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pBridge` | 输入 | 非空 | 桥 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 借用的 Promise（不增引用） | — |
| `NULL` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[concurrency/bridge_tour · Create](../../examples/concurrency/bridge_tour/main.c) · 观察

```c
		((pBorrowed = xrtFutureBridgePromise(&Bridge)) == NULL) ) {
```



### `xrtFutureBridgeWatch`

把 Future 的协作取消转发给底层异步操作。

```c
bool xrtFutureBridgeWatch(
	xfuturebridge* pBridge,
	xcancelproc pCancelProc,
	ptr pCancelData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pBridge` | 输入/输出 | 非空 | 桥 |
| `pCancelProc` | 输入 | 非空 | 取消回调 |
| `pCancelData` | 输入 | 任意值 | 原样传给回调 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 监听已建立 | — |
| `false` | 参数或状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 未初始化或已注销

#### 范例

[concurrency/bridge_tour · Watch](../../examples/concurrency/bridge_tour/main.c) · 观察

```c
	if ( !xrtFutureBridgeWatch(&Bridge, exampleCancel,
			(ptr)&bCancelled) ||
```



### `xrtFutureBridgeReady`

发布装配成功，允许底层完成回调向 Promise 写入终态。

```c
bool xrtFutureBridgeReady(xfuturebridge* pBridge);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pBridge` | 输入/输出 | 非空 | 桥 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | Ready 之前的挂起终态写入被放行 | — |
| `false` | 状态非法（已发布） | `XERR_STATE` |

#### 错误

- `XERR_STATE` — 已发布过 Ready/Fail

#### 范例

[concurrency/bridge_tour · Watch](../../examples/concurrency/bridge_tour/main.c) · 观察

```c
		!xrtFutureBridgeReady(&Bridge) ||
```



### `xrtFutureBridgeFail`

发布装配失败，要求底层完成回调只回收结果。

```c
bool xrtFutureBridgeFail(xfuturebridge* pBridge);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pBridge` | 输入/输出 | 非空 | 桥 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 后续终态写入将被拒收 | — |
| `false` | 状态非法（已发布） | `XERR_STATE` |

#### 错误

- `XERR_STATE` — 已发布过 Ready/Fail
- 注：Promise 归调用方所有，直接向 Promise 写终态仍合法

#### 范例

[concurrency/bridge_tour · Fail](../../examples/concurrency/bridge_tour/main.c) · 观察

```c
		!xrtFutureBridgeFail(&Bridge2) ||
		xrtFutureBridgeWait(&Bridge2) ) {
```



### `xrtFutureBridgeWait`

等待极短的装配窗口，并返回底层结果能否写入 Promise。

```c
bool xrtFutureBridgeWait(const xfuturebridge* pBridge);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pBridge` | 输入 | 非空 | 桥 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已 Ready：结果可写入 Promise | — |
| `false` | 已 Fail：只回收结果（不设错，是查询结果） | — |

#### 错误

- 无 — 返回值即答案

#### 范例

[concurrency/bridge_tour · Watch](../../examples/concurrency/bridge_tour/main.c) · 观察

```c
		!xrtFutureBridgeWait(&Bridge) ||
```



### `xrtFutureBridgeUnwatch`

注销取消监听，并与正在执行的取消回调汇合。

```c
void xrtFutureBridgeUnwatch(xfuturebridge* pBridge);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pBridge` | 输入 | 允许空 | 空 = 空操作 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 返回后取消回调不再触发 | — |

#### 错误

- 无 — 注销不失败

#### 范例

[concurrency/bridge_tour · 收尾](../../examples/concurrency/bridge_tour/main.c) · 观察

```c
	xrtFutureBridgeUnwatch(&Bridge);
```




## TLS 监听器

监听器把 TCP 绑定与异步接入组合为单入口；Accept 三形态覆盖 pull（非阻塞/Future/阻塞）消费模型。

### `xrtTlsListenerConfigInit`

初始化单 IPv4 动态端口、有界握手与有界完成队列的默认配置。

```c
void xrtTlsListenerConfigInit(xtlslistenerconfig* pConfig);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pConfig` | 输出 | 非空 | 接收默认配置 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 纯初始化 | — |

#### 错误

- 无 — 初始化不失败

#### 范例

[tls/listener_tour · 监听器](../../examples/tls/listener_tour/main.c) · 观察

```c
	xrtTlsListenerConfigInit(&ListenerConfig);
```



### `xrtTlsListenerStart`

同步完成 TCP 绑定并开始异步接入。Context/Identity 被 Listener 保留；ALPN 列表深复制；SelectContext 与 ResumeContext 由调用方持有到关闭回调结束。

```c
xtlslistener* xrtTlsListenerStart(
	xnetengine* pEngine,
	const xtlslistenerconfig* pConfig,
	const xtlslistenerevents* pEvents,
	const xtlsstreamevents* pStreamEvents,
	ptr pData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 非空、运行中 | 网络引擎 |
| `pConfig` | 输入 | 非空 | 监听配置 |
| `pEvents` | 输入 | 允许空 | 监听器事件回调 |
| `pStreamEvents` | 输入 | 允许空 | 每连接流事件 |
| `pData` | 输入 | 任意值 | 用户数据（`ListenerData` 取回） |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 监听器（`OPEN` 状态） | — |
| `NULL` | 绑定或启动失败 | `xrt.tls` 域错误经 `xrtGetError()` 报告 |

#### 错误

- `xrt.tls` 域错误 — TCP 绑定失败（cause 链保留底层）
- `XERR_ARGUMENT` — 参数非法

#### 范例

[tls/listener_tour · 监听器](../../examples/tls/listener_tour/main.c) · 观察

```c
	pListener = xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
		NULL, &EngineConfig);
```



### `xrtTlsListenerRef`

增加 Listener 引用并返回原指针。

```c
xtlslistener* xrtTlsListenerRef(xtlslistener* pListener);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pListener` | 输入 | 非空 | 监听器 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 原指针，引用 +1 | — |
| `NULL` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/listener_tour · 引用](../../examples/tls/listener_tour/main.c) · 观察

```c
	pListenerRef = xrtTlsListenerRef(pListener);
```



### `xrtTlsListenerDestroy`

释放 Listener 引用；不会隐式关闭仍在监听的对象。

```c
void xrtTlsListenerDestroy(xtlslistener* pListener);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pListener` | 输入 | 允许空 | 空 = 空操作 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 引用 -1 | — |

#### 错误

- 无 — 释放不失败；仍监听时需先 `Close`

#### 范例

[tls/listener_tour · 收尾](../../examples/tls/listener_tour/main.c) · 观察

```c
	xrtTlsListenerDestroy(pListenerRef);
	xrtTlsListenerDestroy(pListener);
```



### `xrtTlsListenerAccept`

pull 模式下非阻塞取得一个已完成握手的 Stream；空队列返回空指针。

```c
xtlsstream* xrtTlsListenerAccept(xtlslistener* pListener);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pListener` | 输入 | 非空 | 监听器 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 已完成握手的 Stream（引用转移给调用方） | — |
| `NULL` | 队列空（正常结果）或失败 | 空队列不设错 |

#### 错误

- 无 — 空队列是正常结果

#### 范例

[tls/listener_tour · Accept 三态](../../examples/tls/listener_tour/main.c) · 观察

```c
		pServerA = xrtTlsListenerAccept(pListener);
```



### `xrtTlsListenerAcceptAsync`

pull 模式下异步接受一个已完成握手的 Stream；Future 持有结果引用。

```c
xfuture* xrtTlsListenerAcceptAsync(xtlslistener* pListener);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pListener` | 输入 | 非空 | 监听器 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | Future；成功值为 Stream 引用 | — |
| `NULL` | 提交失败 | `xrt.tls` 域错误 |

#### 错误

- `xrt.tls` 域错误

#### 范例

[tls/listener_tour · Accept 三态](../../examples/tls/listener_tour/main.c) · 观察

```c
	pAcceptFuture = xrtTlsListenerAcceptAsync(pListener);
```



### `xrtTlsListenerAcceptWait`

阻塞接受一个已完成握手的 Stream；禁止从该 Engine 的 Worker 调用。

```c
xtlsstream* xrtTlsListenerAcceptWait(
	xtlslistener* pListener,
	int64 iTimeout,
	xcancel* pCancel
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pListener` | 输入 | 非空 | 监听器 |
| `iTimeout` | 输入 | 毫秒 | 相对超时 |
| `pCancel` | 输入 | 允许空 | 取消令牌 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 已完成握手的 Stream | — |
| `NULL` | 到期/取消/失败 | 到期与取消不设错 |

#### 错误

- `XERR_STATE` — 从所属 Engine Worker 调用（自等待死锁）
- 无 — 到期/取消返回空是等待结果

#### 范例

[tls/listener_tour · Accept 三态](../../examples/tls/listener_tour/main.c) · 观察

```c
	pServerC = xrtTlsListenerAcceptWait(pListener,
		EXAMPLE_DEADLINE_MS, NULL);
```



### `xrtTlsListenerClose`

原子停止接入并丢弃尚未交付的连接；已交付连接保持独立生命周期。

```c
bool xrtTlsListenerClose(xtlslistener* pListener);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pListener` | 输入 | 非空 | 监听器；幂等 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已停止接入 | — |
| `false` | 参数非法或已关闭 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 已 CLOSED（幂等失败口径）

#### 范例

[tls/listener_tour · 收尾](../../examples/tls/listener_tour/main.c) · 观察

```c
		(void)xrtTlsListenerClose(pListener);
		while ( xrtTlsListenerState(pListener) !=
			XTLS_LISTENER_CLOSED ) {
```



### `xrtTlsListenerState`

返回 Listener 当前生命周期状态。

```c
xtlslistenerstate xrtTlsListenerState(
	const xtlslistener* pListener
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pListener` | 输入 | 允许空 | 监听器 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XTLS_LISTENER_OPEN/CLOSED/...` | 状态枚举 | — |
| 零值 | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/listener_tour · 监听器](../../examples/tls/listener_tour/main.c) · 观察

```c
		(xrtTlsListenerState(pListener) != XTLS_LISTENER_OPEN) ||
```



### `xrtTlsListenerLocal`

复制监听 Socket 的实际本地地址，支持动态端口。

```c
bool xrtTlsListenerLocal(
	xtlslistener* pListener,
	xnetaddr* pAddress
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pListener` | 输入 | 非空 | 监听器 |
| `pAddress` | 输出 | 非空 | 接收本地地址 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 地址已写出 | — |
| `false` | 参数或系统错误 | `XERR_ARGUMENT` / 系统错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- 系统错误（`xrt.tls` 域）

#### 范例

[tls/listener_tour · 监听器](../../examples/tls/listener_tour/main.c) · 观察

```c
		!xrtTlsListenerLocal(pListener, &Address) ||
```



### `xrtTlsListenerData`

返回创建时保存的用户数据快照。

```c
ptr xrtTlsListenerData(const xtlslistener* pListener);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pListener` | 输入 | 允许空 | 监听器 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 任意值 | 创建时传入的 `pData` | — |
| `NULL` | 未设置或参数非法 | — |

#### 错误

- 无 — 数据查询

#### 范例

[tls/listener_tour · 监听器](../../examples/tls/listener_tour/main.c) · 观察

```c
		(xrtTlsListenerData(pListener) != &EngineConfig) ) {
```



### `xrtTlsListenerStats`

复制 Listener 的并发统计快照。

```c
bool xrtTlsListenerStats(
	const xtlslistener* pListener,
	xtlslistenerstats* pStats
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pListener` | 输入 | 非空 | 监听器 |
| `pStats` | 输出 | 非空 | 接收 Accepted/Handshakes 等统计 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 快照已写出 | — |
| `false` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/listener_tour · 统计](../../examples/tls/listener_tour/main.c) · 观察

```c
	if ( !xrtTlsListenerStats(pListener, &ListenerStats) ||
		(ListenerStats.Accepted < 3u) ||
```




## TLS 拨号

拨号把 DNS 解析、TCP 竞争连接与 TLS 握手组合为一次异步操作，提供回调式与 Future 式两个入口。

### `xrtTlsDialConfigInit`

初始化 TCP 拨号、TLS Stream 和总超时策略的默认配置。

```c
void xrtTlsDialConfigInit(xtlsdialconfig* pConfig);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pConfig` | 输出 | 非空 | 接收默认配置 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 纯初始化 | — |

#### 错误

- 无 — 初始化不失败

#### 范例

[tls/dial · 配置](../../examples/tls/dial/main.c) · 观察

```c
	xrtTlsDialConfigInit(&DialConfig);
```



### `xrtTlsDial`

解析主机、竞争 TCP 地址并完成 TLS 握手；成功 Stream 引用转移给完成回调。

```c
xtlsdial* xrtTlsDial(
	xnetengine* pEngine,
	xnetresolver* pResolver,
	cstr sHost,
	uint16 iPort,
	const xtlsclientconfig* pTls,
	const xtlsdialconfig* pConfig,
	const xtlsstreamevents* pStreamEvents,
	ptr pStreamData,
	xtlsdialproc pDone,
	ptr pDoneData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 非空 | 网络引擎 |
| `pResolver` | 输入 | 非空 | DNS 解析器 |
| `sHost` | 输入 | 非空 | 主机名 |
| `iPort` | 输入 | — | 端口 |
| `pTls` | 输入 | 非空 | 客户端 TLS 配置 |
| `pConfig` | 输入 | 允许空 | 拨号配置（超时等） |
| `pStreamEvents` | 输入 | 允许空 | 流事件 |
| `pStreamData` | 输入 | 任意值 | 流用户数据 |
| `pDone` | 输入 | 非空 | 完成回调 |
| `pDoneData` | 输入 | 任意值 | 回调数据 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | Dial 对象（终态后 Destroy 释放） | — |
| `NULL` | 提交失败 | `xrt.tls` 域错误 |

#### 错误

- `xrt.tls` 域错误 — 提交失败

#### 范例

[tls/dial · 回调式](../../examples/tls/dial/main.c) · 观察

```c
	pDial = xrtTlsDial(
		pEngine,
		pResolver,
		sHost,
		(uint16)iPort,
		&TlsConfig,
		&DialConfig,
```



### `xrtTlsDialProxy`

经代理 CONNECT 隧道连接目标并继续同一个 TLS Dial 状态机；代理对象只在调用期间借用，成功提交后由组合拨号持有独立引用。

```c
xtlsdial* xrtTlsDialProxy(
	xnetengine* pEngine,
	xnetresolver* pResolver,
	const xnetproxy* pProxy,
	cstr sHost,
	uint16 iPort,
	const xtlsclientconfig* pTls,
	const xtlsdialconfig* pConfig,
	const xtlsstreamevents* pStreamEvents,
	ptr pStreamData,
	xtlsdialproc pDone,
	ptr pDoneData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 非空 | 网络引擎 |
| `pResolver` | 输入 | 非空 | DNS 解析器 |
| `pProxy` | 输入 | 非空、调用期间借用 | 代理配置 |
| `sHost` | 输入 | 非空 | CONNECT 与 TLS 目标主机 |
| `iPort` | 输入 | 非零 | 目标端口 |
| `pTls` | 输入 | 允许空 | 客户端 TLS 配置 |
| `pConfig` | 输入 | 允许空 | TCP、TLS 与全过程期限 |
| `pStreamEvents` | 输入 | 允许空 | 成功 Stream 事件表 |
| `pStreamData` | 输入 | 任意值 | Stream 用户数据 |
| `pDone` | 输入 | 非空 | 唯一终态完成回调 |
| `pDoneData` | 输入 | 任意值 | 回调数据 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | Dial 对象（终态后 Destroy 释放） | — |
| `NULL` | 参数、配置、分配或提交失败 | `xrt.tls` 域错误 |

#### 错误

- `xrt.tls` 域错误 — 参数非法、代理协议未编译、Engine 关闭或提交失败

#### 范例

参见已注册的 [examples/tls/dial/main.c](../../examples/tls/dial/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtTlsDialProxy(pEngine, pResolver, pProxy, sHost,
				(uint16)iPort, &TlsConfig, &DialConfig, &Events, &Example,
				exampleTlsDialDone, &Example);
```
### `xrtTlsDialAsync`

以 Future 接收完成握手的 TLS Stream；`Open` 先于成功终态发布。Future 持有一个 Stream 引用，取消请求协作终止当前阶段。

```c
xfuture* xrtTlsDialAsync(
	xnetengine* pEngine,
	xnetresolver* pResolver,
	cstr sHost,
	uint16 iPort,
	const xtlsclientconfig* pTls,
	const xtlsdialconfig* pConfig,
	const xtlsstreamevents* pStreamEvents,
	ptr pStreamData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 非空 | 网络引擎 |
| `pResolver` | 输入 | 非空 | 解析器 |
| `sHost` | 输入 | 非空 | 主机名 |
| `iPort` | 输入 | — | 端口 |
| `pTls` | 输入 | 非空 | TLS 配置 |
| `pConfig` | 输入 | 允许空 | 拨号配置 |
| `pStreamEvents` | 输入 | 允许空 | 流事件 |
| `pStreamData` | 输入 | 任意值 | 流用户数据 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | Future；成功值为 Stream 引用，失败值为 `xrt.tls` 错误链 | — |
| `NULL` | 提交失败 | `xrt.tls` 域错误 |

#### 错误

- `xrt.tls` 域错误 — Future 失败值或提交失败

#### 范例

[tls/dial_future · Future 化](../../examples/tls/dial_future/main.c) · 观察

```c
	pFuture = xrtTlsDialAsync(
		pEngine,
		pResolver,
		sHost,
		(uint16)iPort,
		&TlsConfig,
		&DialConfig,
		NULL,
		NULL
	);
```



### `xrtTlsDialRef`

增加 TLS Dial 引用并返回原指针。

```c
xtlsdial* xrtTlsDialRef(xtlsdial* pDial);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pDial` | 输入 | 非空 | Dial 对象 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 原指针，引用 +1 | — |
| `NULL` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/listener_tour · 拨号自省](../../examples/tls/listener_tour/main.c) · 观察

```c
		(xrtTlsDialRef(pDial) != pDial) ) {
```



### `xrtTlsDialDestroy`

释放 TLS Dial 引用；空指针视为空操作。

```c
void xrtTlsDialDestroy(xtlsdial* pDial);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pDial` | 输入 | 允许空 | 空 = 空操作 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 引用 -1 | — |

#### 错误

- 无 — 释放不失败

#### 范例

[tls/dial · 收尾](../../examples/tls/dial/main.c) · 观察

```c
	xrtTlsDialDestroy(pDial);
```



### `xrtTlsDialCancel`

原子受理取消；返回真保证最终结果不会再变为成功。

```c
bool xrtTlsDialCancel(xtlsdial* pDial);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pDial` | 输入 | 非空 | Dial 对象 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 取消已受理；最终结果必为 CANCELLED/FAILED | — |
| `false` | 已终态（成功无法撤回）或参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/listener_tour · 在途取消](../../examples/tls/listener_tour/main.c) · 观察

```c
			bool bCancelled = xrtTlsDialCancel(pMidair);
```



### `xrtTlsDialState`

返回当前拨号阶段或不可变终态。

```c
xtlsdialstate xrtTlsDialState(const xtlsdial* pDial);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pDial` | 输入 | 允许空 | Dial 对象 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 阶段/终态枚举 | 解析/连接/握手或终态 | — |
| 零值 | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/listener_tour · 拨号自省](../../examples/tls/listener_tour/main.c) · 观察

```c
	pSlot->DialState = xrtTlsDialState(pDial);
```



### `xrtTlsDialError`

失败或取消后借用完整错误原因链。

```c
const xerror* xrtTlsDialError(const xtlsdial* pDial);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pDial` | 输入 | 允许空 | Dial 对象 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 错误借用（含 DNS/TCP/TLS 分层 cause 链） | — |
| `NULL` | 未失败或参数非法 | 纯查询 |

#### 错误

- 无 — 非失败状态返回空是查询结果

#### 范例

[tls/listener_tour · 拨号自省](../../examples/tls/listener_tour/main.c) · 观察

```c
		xrtTlsDialError(pDial) == NULL ? "(none)" : "err");
```



### `xrtTlsDialTransportStats`

取得底层 TCP Dial 统计；TLS 握手阶段仍保留获胜地址信息。

```c
bool xrtTlsDialTransportStats(
	const xtlsdial* pDial,
	xnetdialstats* pStats
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pDial` | 输入 | 非空 | Dial 对象 |
| `pStats` | 输出 | 非空 | 接收拨号统计 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 统计已写出 | — |
| `false` | 参数非法或尚未开始 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/listener_tour · 拨号自省](../../examples/tls/listener_tour/main.c) · 观察

```c
	if ( !xrtTlsDialTransportStats(pDial, &TransportStats) ||
```




## TLS Stream

TLS Stream 组合 TCP 传输与 TLS 会话为单一明文接口：Worker 专用同步收发（Send/Buffer/Pullup/Read/Consume）与任意线程 Future 收发（SendAsync/RecvAsync/WaitAsync）双模型。

### 构造

### `xrtTlsStreamConfigInit`

初始化握手与认证关闭超时的默认配置。

```c
void xrtTlsStreamConfigInit(xtlsstreamconfig* pConfig);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pConfig` | 输出 | 非空 | 接收默认配置 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 纯初始化 | — |

#### 错误

- 无 — 初始化不失败

#### 范例

[tls/stream · 配置](../../examples/tls/stream/main.c) · 观察

```c
	xrtTlsStreamConfigInit(&Example.StreamConfig);
```



### `xrtTlsStreamConnect`

创建 TLS 客户端并异步连接数字 TCP 地址（免 DNS，适用于直连/测试）。

```c
xtlsstream* xrtTlsStreamConnect(
	xnetengine* pEngine,
	const xnetaddr* pRemote,
	uint64 iAffinity,
	const xnetstreamconfig* pTransport,
	const xtlsclientconfig* pTls,
	const xtlsstreamconfig* pConfig,
	const xtlsstreamevents* pEvents,
	ptr pData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 非空 | 网络引擎 |
| `pRemote` | 输入 | 非空 | 数字地址 |
| `iAffinity` | 输入 | — | Worker 亲和键 |
| `pTransport` | 输入 | 允许空 | TCP 配置 |
| `pTls` | 输入 | 非空 | 客户端 TLS 配置 |
| `pConfig` | 输入 | 允许空 | 流配置 |
| `pEvents` | 输入 | 非空 | 流事件 |
| `pData` | 输入 | 任意值 | 用户数据 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | TLS Stream（握手异步完成，`Open` 事件通知） | — |
| `NULL` | 提交失败 | `xrt.tls` 域错误 |

#### 错误

- `xrt.tls` 域错误 — 提交失败

#### 范例

[tls/listener_tour · 直连](../../examples/tls/listener_tour/main.c) · 观察

```c
	pClientB = xrtTlsStreamConnect(pEngine, &Address, 0, NULL,
		&ClientConfigB, NULL, &ClientEvents, &ClientB);
```



### `xrtTlsStreamAttach`

在已公开的 TCP Stream 所属 Worker 上接管 Transport 和 Session；失败时所有权与事件均保持不变、输出清空。

```c
bool xrtTlsStreamAttach(
	xnetstream* pTransport,
	xtlssession* pSession,
	const xtlsstreamconfig* pConfig,
	const xtlsstreamevents* pEvents,
	ptr pData,
	xtlsstream** ppStream
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pTransport` | 输入 | 双向可用 | 成功后调用方引用被接管 |
| `pSession` | 输入 | 非空 | 已就绪会话 |
| `pConfig` | 输入 | 允许空 | 流配置 |
| `pEvents` | 输入 | 非空 | 流事件 |
| `pData` | 输入 | 任意值 | 用户数据 |
| `ppStream` | 输出 | 非空、独立 | 接收 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已接管两者引用 | — |
| `false` | 参数/状态非法 | 所有权不变 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法

#### 范例

[tls/stream_tour · 会话接管](../../examples/tls/stream_tour/main.c) · 观察

```c
		pTask->bOk = xrtTlsStreamAttach(pTask->pTcp,
			pTask->pSession, pTask->pStream, pTask->pEvents,
			pTask->pData, &pTask->pTls);
```



### `xrtTlsStreamClient`

在已连接 TCP Stream 上创建 TLS 客户端；适用于代理隧道、STARTTLS 和自定义拨号，成功时接管 Transport 引用。

```c
bool xrtTlsStreamClient(
	xnetstream* pTransport,
	const xtlsclientconfig* pTls,
	const xtlsstreamconfig* pConfig,
	const xtlsstreamevents* pEvents,
	ptr pData,
	xtlsstream** ppStream
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pTransport` | 输入 | 已连接 | 成功后接管引用 |
| `pTls` | 输入 | 非空 | 客户端 TLS 配置 |
| `pConfig` | 输入 | 允许空 | 流配置 |
| `pEvents` | 输入 | 非空 | 流事件 |
| `pData` | 输入 | 任意值 | 用户数据 |
| `ppStream` | 输出 | 非空、独立 | 接收 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已接管 | — |
| `false` | 参数/状态非法 | 所有权不变 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法

#### 范例

[tls/stream_tour · STARTTLS](../../examples/tls/stream_tour/main.c) · 观察

```c
		pTask->bOk = xrtTlsStreamClient(pTask->pTcp,
```



### `xrtTlsStreamAccept`

在 TCP Accept 回调内接管 Stream；返回值应直接作为该回调结果。

```c
bool xrtTlsStreamAccept(
	xnetstream* pTransport,
	const xtlsserverconfig* pTls,
	const xtlsstreamconfig* pConfig,
	const xtlsstreamevents* pEvents,
	ptr pData,
	xtlsstream** ppStream
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pTransport` | 输入 | 刚被接受 | 成功后接管引用 |
| `pTls` | 输入 | 非空 | 服务端 TLS 配置 |
| `pConfig` | 输入 | 允许空 | 流配置 |
| `pEvents` | 输入 | 非空 | 流事件 |
| `pData` | 输入 | 任意值 | 用户数据 |
| `ppStream` | 输出 | 非空、独立 | 接收 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已接管（作为回调结果放行） | — |
| `false` | 参数/状态非法 | 所有权不变 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法

#### 范例

[tls/stream · 服务端](../../examples/tls/stream/main.c) · 观察

```c
	bAccepted = xrtTlsStreamAccept(
		pTransport,
		&pExample->ServerConfig,
		&pExample->StreamConfig,
		&pExample->StreamEvents,
```



### 生命周期与查询

### `xrtTlsStreamRef`

增加 TLS Stream 引用并返回原指针；引用耗尽时返回空并设置状态错误。

```c
xtlsstream* xrtTlsStreamRef(xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 原指针，引用 +1 | — |
| `NULL` | 参数非法或引用耗尽 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/dial_future · Future 值引用](../../examples/tls/dial_future/main.c) · 观察

```c
	pStream = xrtTlsStreamRef(
		(xtlsstream*)xrtFutureValue(pFuture)
	);
```



### `xrtTlsStreamDestroy`

释放 TLS Stream 引用；关闭必须另行请求。

```c
void xrtTlsStreamDestroy(xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 允许空 | 空 = 空操作 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 引用 -1 | — |

#### 错误

- 无 — 释放不失败

#### 范例

[tls/stream · 收尾](../../examples/tls/stream/main.c) · 观察

```c
		xrtTlsStreamDestroy(pStream);
```



### `xrtTlsStreamSetEvents`

在所属 Worker 上替换已打开 Stream 的事件与用户数据；不自动重放当前明文缓冲。

```c
bool xrtTlsStreamSetEvents(
	xtlsstream* pStream,
	const xtlsstreamevents* pEvents,
	ptr pData
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |
| `pEvents` | 输入 | 非空 | 新事件表 |
| `pData` | 输入 | 任意值 | 新用户数据 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已替换 | — |
| `false` | 参数/状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法

#### 范例

参见已注册的 [examples/tls/stream_tour/main.c](../../examples/tls/stream_tour/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtTlsStreamSetEvents(pStream,
		&SwappedEvents, pClient);
```
### `xrtTlsStreamState`

返回组合 Stream 状态的并发快照。

```c
xtlsstreamstate xrtTlsStreamState(const xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 允许空 | 目标 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 状态枚举 | 连接/握手/开放/关闭等阶段 | — |
| 零值 | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/stream_tour · 状态](../../examples/tls/stream_tour/main.c) · 观察

```c
					xrtTlsStreamState(Streams[i]);
```



### `xrtTlsStreamTransport`

借用底层 TCP Stream，调用方不得改变其 IO 状态机。

```c
xnetstream* xrtTlsStreamTransport(const xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 底层 TCP Stream 借用 | — |
| `NULL` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/stream · 传输层](../../examples/tls/stream/main.c) · 观察

```c
		xrtTlsStreamTransport(pStream),
```



### `xrtTlsStreamSession`

在所属 Worker 上借用协议会话，供 ALPN、票据等高级查询。

```c
xtlssession* xrtTlsStreamSession(xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 会话借用（Worker 内） | — |
| `NULL` | 无会话或参数非法 | — |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/stream_tour · 自省](../../examples/tls/stream_tour/main.c) · 观察

```c
	pClient->bSessionOk = xrtTlsStreamSession(pStream) != NULL;
```



### `xrtTlsStreamData`

返回线程安全的用户数据指针快照，不延长目标生命周期。

```c
ptr xrtTlsStreamData(const xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 允许空 | 目标 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 任意值 | 创建时/Switch 后的 `pData` | — |
| `NULL` | 未设置或参数非法 | — |

#### 错误

- 无 — 数据查询

#### 范例

[tls/stream_tour · 自省](../../examples/tls/stream_tour/main.c) · 观察

```c
	pClient->bDataOk = xrtTlsStreamData(pStream) == pClient;
```



### `xrtTlsStreamError`

终态失败时借用保存的 TLS 或传输根因。

```c
const xerror* xrtTlsStreamError(const xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 允许空 | 目标 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 根因错误借用 | — |
| `NULL` | 无失败或参数非法 | 纯查询 |

#### 错误

- 无 — 非失败状态返回空是查询结果

#### 范例

[tls/stream_tour · 失败输出](../../examples/tls/stream_tour/main.c) · 观察

```c
		xrtTlsStreamError(pClientA) == NULL ? "(none)"
```



### `xrtTlsStreamPending`

返回 TLS 密文暂存与底层 TCP 队列的总待发字节并发快照。

```c
size_t xrtTlsStreamPending(const xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 允许空 | 目标 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `>= 0` | 两级队列总待发字节 | — |
| `0` | 无待发或参数非法 | `XERR_ARGUMENT`（非法时） |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/stream_tour · 排空等待](../../examples/tls/stream_tour/main.c) · 观察

```c
	while ( xrtTlsStreamPending(pClientB) != 0u ) {
```



### Worker 专用收发

### `xrtTlsStreamSend`

在所属 Worker 上把明文编码为记录；允许成功短写。

```c
xtlsresult xrtTlsStreamSend(
	xtlsstream* pStream,
	const void* pData,
	size_t iSize,
	size_t* pWritten
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |
| `pData` | 输入 | 借用 | 明文 |
| `iSize` | 输入 | — | 字节数 |
| `pWritten` | 输出 | 可空 | 实际受理量 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XTLS_OK` | 成功 | — |
| `XTLS_AGAIN` | 需要更多输入 | — |
| `XTLS_CLOSED` | 会话已关闭 | — |
| `XTLS_ERROR` | 失败 | — |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法

#### 范例

[tls/stream_tour · Worker 收发](../../examples/tls/stream_tour/main.c) · 观察

```c
		pTask->bOk = (xrtTlsStreamSend(pTask->pStream, arrRequest,
```



### `xrtTlsStreamSendVec`

在所属 Worker 上依次编码明文片段；返回跨片段的连续受理前缀。

```c
xtlsresult xrtTlsStreamSendVec(
	xtlsstream* pStream,
	const xnetspan* pSpans,
	size_t iCount,
	size_t* pWritten
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |
| `pSpans` | 输入 | 借用 | 明文片段数组 |
| `iCount` | 输入 | — | 片段数 |
| `pWritten` | 输出 | 可空 | 连续前缀量 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XTLS_OK` | 成功 | — |
| `XTLS_AGAIN` | 需要更多输入 | — |
| `XTLS_CLOSED` | 会话已关闭 | — |
| `XTLS_ERROR` | 失败 | — |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法

#### 范例

[tls/stream_tour · Worker 收发](../../examples/tls/stream_tour/main.c) · 观察

```c
	(void)xrtTlsStreamSendVec(pStream, Vec, 2, &iWritten);
```



### `xrtTlsStreamSendBound`

在所属 Worker 上返回一次明文发送的精确密文线路字节数（含记录头/nonce/标签）；失败不修改 `pBound`。

```c
bool xrtTlsStreamSendBound(
	xtlsstream* pStream,
	size_t iPlainSize,
	size_t* pBound
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |
| `iPlainSize` | 输入 | — | 明文字节数 |
| `pBound` | 输出 | 非空、不得与 Stream/Session 重叠 | 接收密文上界 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 上界已写出 | — |
| `false` | 参数/状态非法 | `*pBound` 不变 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法

#### 范例

[tls/stream_tour · 密文上界](../../examples/tls/stream_tour/main.c) · 观察

```c
	(void)xrtTlsStreamSendBound(pStream, 64u, &pClient->iBound);
```



### `xrtTlsStreamAvailable`

返回当前待应用消费明文字节数的并发快照。

```c
size_t xrtTlsStreamAvailable(const xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 允许空 | 目标 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `>= 0` | 待消费明文字节 | — |
| `0` | 无明文或参数非法 | `XERR_ARGUMENT`（非法时） |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/stream_tour · 明文循环](../../examples/tls/stream_tour/main.c) · 观察

```c
	while ( xrtTlsStreamAvailable(pStream) >= 3u ) {
```



### `xrtTlsStreamBuffer`

在所属 Worker 上借用明文块链，借用期不超过本次回调；默认暂停底层读取。

```c
const xnetbuf* xrtTlsStreamBuffer(xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 明文链借用（回调期间有效） | — |
| `NULL` | 无明文或参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法

#### 范例

[tls/stream · 明文消费](../../examples/tls/stream/main.c) · 观察

```c
		const xnetbuf* pBuffer = xrtTlsStreamBuffer(pStream);
```



### `xrtTlsStreamPullup`

在所属 Worker 上把精确明文前缀按需连续化并返回借用视图；不消费明文，零长度和越界请求失败。

```c
bool xrtTlsStreamPullup(
	xtlsstream* pStream,
	size_t iSize,
	xnetspan* pSpan
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |
| `iSize` | 输入 | `> 0` 且 `<= Available` | 请求前缀长度 |
| `pSpan` | 输出 | 非空 | 接收连续借用视图 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 视图已写出（下次缓冲修改前有效） | — |
| `false` | 零长度/越界或状态非法 | `XERR_RANGE` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法
- `XERR_RANGE` — 零长度或超过可用量

#### 范例

[tls/stream_tour · 协议解析](../../examples/tls/stream_tour/main.c) · 观察

```c
		if ( !xrtTlsStreamPullup(pStream, 3u, &Span) ||
```



### `xrtTlsStreamReadMore`

在 Read 回调保留现有明文时请求继续解密；累积受 PlainLimit 硬约束，重复请求幂等。

```c
bool xrtTlsStreamReadMore(xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已请求（明文增长后再次发布 Read） | — |
| `false` | 无 Read 回调保留或超限 | `XERR_STATE` / `XERR_RANGE` |

#### 错误

- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法
- `XERR_RANGE` — 累积将超过 PlainLimit

#### 范例

[tls/stream_tour · 增量解析](../../examples/tls/stream_tour/main.c) · 观察

```c
	pClient->bReadMore = xrtTlsStreamReadMore(pStream);
```



### `xrtTlsStreamRead`

在所属 Worker 上复制并安全消费明文。

```c
xtlsresult xrtTlsStreamRead(
	xtlsstream* pStream,
	void* pOutput,
	size_t iCapacity,
	size_t* pRead
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |
| `pOutput` | 输出 | 非空 | 接收缓冲 |
| `iCapacity` | 输入 | — | 容量 |
| `pRead` | 输出 | 可空 | 实际复制量 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XTLS_OK` | 成功 | — |
| `XTLS_AGAIN` | 需要更多输入 | — |
| `XTLS_CLOSED` | 会话已关闭 | — |
| `XTLS_ERROR` | 失败 | — |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法

#### 范例

[tls/stream_tour · Worker 收发](../../examples/tls/stream_tour/main.c) · 观察

```c
	(void)xrtTlsStreamRead(pStream, pClient->ReadOut, 4u,
```



### `xrtTlsStreamConsume`

在所属 Worker 上安全消费精确数量的明文。

```c
bool xrtTlsStreamConsume(xtlsstream* pStream, size_t iSize);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |
| `iSize` | 输入 | `<= Available` | 消费字节数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已消费并恢复底层读取 | — |
| `false` | 越界或状态非法 | `XERR_RANGE` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法
- `XERR_RANGE` — 超过可用明文

#### 范例

[tls/stream_tour · 协议解析](../../examples/tls/stream_tour/main.c) · 观察

```c
		if ( !xrtTlsStreamConsume(pStream, 1u) ) {
```



### 关闭

### `xrtTlsStreamClose`

从任意线程请求 close_notify、等待对端认证关闭并排空 TCP；已接纳的异步发送先按 FIFO 完成。

```c
bool xrtTlsStreamClose(xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream；幂等 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 关闭流程已发起 | — |
| `false` | 参数/状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法

#### 范例

[tls/stream_tour · 关闭](../../examples/tls/stream_tour/main.c) · 观察

```c
				(void)xrtTlsStreamClose(Streams[i]);
```



### `xrtTlsStreamAbort`

立即中止：不发送 close_notify，直接丢弃在途状态并触发底层 TCP 复位语义。

```c
bool xrtTlsStreamAbort(xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 中止已发起 | — |
| `false` | 参数/状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 不在所属 Worker 上（Worker 专用操作）或状态非法

#### 范例

[tls/stream_tour · 错误路径](../../examples/tls/stream_tour/main.c) · 观察

```c
			(void)xrtTlsStreamAbort(pStream);
```



### 异步观测与 Future 收发

### `xrtTlsStreamAsyncBytes`

返回尚未由所属 Worker 终结的异步发送负载字节数。

```c
size_t xrtTlsStreamAsyncBytes(const xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 允许空 | 目标 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `>= 0` | 在途异步发送负载字节 | — |
| `0` | 无在途或参数非法 | `XERR_ARGUMENT`（非法时） |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/stream_tour · 异步观测](../../examples/tls/stream_tour/main.c) · 观察

```c
	(void)xrtTlsStreamAsyncBytes(pClientA);
```



### `xrtTlsStreamAsyncCount`

返回异步发送、接收和条件等待的合计操作数。

```c
uint32 xrtTlsStreamAsyncCount(const xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 允许空 | 目标 Stream |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `>= 0` | 在途异步操作合计 | — |
| `0` | 无在途或参数非法 | `XERR_ARGUMENT`（非法时） |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tls/stream_tour · 异步观测](../../examples/tls/stream_tour/main.c) · 观察

```c
	(void)xrtTlsStreamAsyncCount(pClientA);
```



### `xrtTlsStreamWaitAsync`

建立 OPEN/READ/WRITE/DRAIN/END/CLOSE 条件 Future；取消只移除本次等待。

```c
xfuture* xrtTlsStreamWaitAsync(
	xtlsstream* pStream,
	xtlsstreamwait Wait
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |
| `Wait` | 输入 | 枚举 | 条件类型（无值 Future） |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 条件 Future | — |
| `NULL` | 提交失败 | `xrt.tls` 域错误 |

#### 错误

- `xrt.tls` 域错误 — 条件非法或提交失败

#### 范例

[tls/stream_future · 排空](../../examples/tls/stream_future/main.c) · 观察

```c
	return exampleTlsFutureResolved(xrtTlsStreamWaitAsync(
		pStream,
		XTLS_STREAM_WAIT_DRAIN
	));
```



### `xrtTlsStreamRecvAsync`

在拉取模式下复制并消费当前可用明文；成功值是由 Future 持有的 `xnetbytes`。

```c
xfuture* xrtTlsStreamRecvAsync(
	xtlsstream* pStream,
	size_t iMaxBytes
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |
| `iMaxBytes` | 输入 | 零 = 全部当前明文 | 读取上限 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | Future；成功值为 `xnetbytes` | — |
| `NULL` | 提交失败 | `xrt.tls` 域错误 |

#### 错误

- `xrt.tls` 域错误

#### 范例

[tls/stream_future · 拉取](../../examples/tls/stream_future/main.c) · 观察

```c
	xfuture* pFuture = xrtTlsStreamRecvAsync(
		pStream,
		64u * 1024u
	);
```



### `xrtTlsStreamSendAsync`

从任意线程复制并按 FIFO 提交一段完整明文；取消只在首个字节受理前有效，Close 线性化前已接纳的发送保证先完成。

```c
xfuture* xrtTlsStreamSendAsync(
	xtlsstream* pStream,
	const void* pData,
	size_t iSize
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |
| `pData` | 输入 | 借用、提交时复制 | 明文 |
| `iSize` | 输入 | — | 字节数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | Future（全部明文被会话受理时完成） | — |
| `NULL` | 提交失败 | `xrt.tls` 域错误 |

#### 错误

- `xrt.tls` 域错误 — 提交失败；Close 后新发送以 STATE 拒绝

#### 范例

[tls/stream_future · 发送](../../examples/tls/stream_future/main.c) · 观察

```c
	if ( !exampleTlsFutureResolved(xrtTlsStreamSendAsync(
		pStream,
		pData,
		iSize
	)) ) {
```



### `xrtTlsStreamSendVecAsync`

从任意线程复制片段并按 FIFO 提交为一段连续明文；全部片段在返回前完成校验和复制，失败不发布部分操作。

```c
xfuture* xrtTlsStreamSendVecAsync(
	xtlsstream* pStream,
	const xnetspan* pSpans,
	size_t iCount
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 非空 | 目标 Stream |
| `pSpans` | 输入 | 借用、提交时复制 | 片段数组 |
| `iCount` | 输入 | — | 片段数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | Future | — |
| `NULL` | 校验/提交失败（不发布部分操作） | `xrt.tls` 域错误 |

#### 错误

- `xrt.tls` 域错误

#### 范例

[tls/stream_tour · Future 式发送](../../examples/tls/stream_tour/main.c) · 观察

```c
	pSendFuture = xrtTlsStreamSendVecAsync(pClientB, AsyncVec, 2);
```




## Watch 与聚合器的物理拥有图

`xrtFutureWatchInitTraced(watch, notify, release, data, trace)` 在初始化时固定
`release(data)` 所释放的强拥有槽；release 和 trace 必须非空。唯一拥有的上下文
折叠到源 Future 的边，共享引用计数上下文必须作为独立物理节点报告。初始化不
分配、不消费、不执行回调；只有 WatchAdd 返回 PENDING 才转移注册释放权。
READY / ERROR 时仍由调用方释放数据。公开 Watch 继续为 64 字节，不改变旧 Init。

Future Inspect 遍历已描述的挂接 Watch；任一未知 waiter 仍拒绝整个检查，不能
假装其数据是叶子。注册、通知、释放、图检查与之后提交之间仍需要调用方保证
整个图静止和所有回调代码驻留；本接口不建立安全点，不自动使语言 frame 可检查。

Any / All / Race 的共享上下文现在按实际 RC 身份入图：每个 Source 槽各一条边，
重复输入保留重复边；Pick 和 All 仅借用这些槽，不产生第二组虚假拥有边。挂起时
每个注册 waiter 持有一个 group 引用；输出另以真实 producer 引用拥有 group，
group 又拥有 Promise。拥有型取消监听保有一个实际 group 引用，令牌链表仍只
借用监听。终态原生结果通过策略化原子发布保有 group；终态时取消监听实际注销，
不再留到原生结果销毁。未认证映射上下文仍不被自动准入为可收集节点。
未知源载荷/源 waiter 继续导致拒绝；图检查本身不执行通知、取消、析构或收集。

验证入口 `tools/check_future_waiter_ownership.ps1` 分别覆盖 Watch 的 PENDING /
READY / detach 所有权、重复输入、取消/空集合、原生别名及分配失败原子性。

## 示例

```c
xfuture* pFuture = NULL;
xpromise* pPromise = xrtPromiseCreate(&pFuture, NULL);
xfutureresult Result;

if ( pPromise && xrtPromiseResolve(pPromise, NULL) &&
     xrtFutureResult(pFuture, &Result) && Result.State == XFUTURE_RESOLVED ) {
	/* 空载荷是这个操作约定的成功结果。 */
	printf("completed without a value: %d\n", Result.Value == NULL);
}
xrtPromiseDestroy(pPromise);
xrtFutureDestroy(pFuture);
```

网络适配层直接返回同一种 `xfuture`。TCP、UDP、TLS Stream、HTTP 和 WebSocket
的 Future 都可以交给上述同步等待、组合器、延续和协程 Await；协议层只定义
成功值、取消点和终态映射，不复制 Future 或协程状态机。

标准库和扩展库的异步适配器共用公开的 `xfuturebridge`；对象使用
`XRT_FUTURE_BRIDGE_STORAGE_SIZE` 字节不透明存储，可直接嵌入操作上下文。底层操作可以
在监听安装期间并发完成，但只有装配进入 READY 后才能发布 Future；监听分配
失败会进入 FAILED，底层晚到结果只执行对应资源回收，不会留下回调。这个底层
契约由 `tests/concurrency/test_future_bridge_oom.c` 独立验证，DNS、TCP、TLS 与
HTTP 适配器不再分别复制这一段易错生命周期代码。

```c
xfuturebridge bridge;
xfuture* future = xrtFutureBridgeCreate(&bridge, parentCancel);
xpromise* promise = xrtFutureBridgePromise(&bridge);

if ( !xrtFutureBridgeWatch(&bridge, cancelOperation, operation) ) {
	(void)xrtFutureBridgeFail(&bridge);
	cancelUnderlyingOperation(operation);
	return NULL;
}
(void)xrtFutureBridgeReady(&bridge);
```

`xrtFutureBridgeCreate` 创建 Future/Promise 对；`xrtFutureBridgeInit` 则借用一个
已有 Promise，两种路径都不接管 Promise 所有权。适配器最终仍须调用
`xrtPromiseDestroy(xrtFutureBridgePromise(&bridge))`。`xrtFutureBridgeReady` 与
`xrtFutureBridgeFail` 只能发布一次，重复发布以状态错误失败。完成回调先调用
`xrtFutureBridgeWait` 跨过极短装配窗口，再调用 `xrtFutureBridgeUnwatch` 与正在
执行的取消回调汇合。Wait 返回 `false` 时只回收底层结果，不写入 Promise。

适配器发布终态前必须先固定成功值或错误引用、注销取消监听、销毁底层操作，
并归还等待节点、缓存预算、网络对象引用和临时 Engine 租约。因而观察到网络
Future 终态时，适配器上下文不会再被迟到回调访问，也没有只为该操作保留的
Engine 活动对象。成功 Future 明确拥有的 Stream、Packet、响应或连接是公开结果，
其生命周期继续由 Future 引用保护，不属于内部临时资源。协作取消同样遵守该屏障，
不会先伪造 `CANCELLED` 再在后台回收操作。

完整示例位于 `examples/concurrency/future/main.c`、
`examples/concurrency/future_combine/main.c`、
`examples/concurrency/future_coroutine/main.c` 与
`examples/tls/stream_future/main.c`、`examples/tls/dial_future/main.c`。
其中 `future_combine` 同时演示 Any、All、Race、胜出源索引和 Race 的协作取消语义。

### 显式协作的 Watch 通知

`xrtFutureWatchInitPhased(watch, notify, release, data, trace)` 保持 64 字节
Watch 存储及 `InitTraced` 的受理、READY/PENDING/ERROR、释放规则，但显式
声明两个常驻回调具备独立的拥有图协调协议。Future 在短 mutation 中发布
终态和摘取监听，随后退出 mutation 执行这种回调；回调必须自行保护代码
生命周期、序列化并发计数/边变更，并对私有、执行中、退休中的数据拒绝检查。
等待或调用用户代码不得占住这类回调自身的 mutation。READY 路径仍由注册方
负责调用 Notify/Release，注册方也必须遵守相同协议。

可追踪不等于可协作冻结，不能仅凭存在 Trace 函数选择该接口。默认 Watch、
内部 waiter、旧式映射回调、延续工厂及未认证结果析构继续保守地在 mutation 中执行；既有
不透明数据不会因此被当作可检查叶。Future Watch Remove 的等待本身不再
占住 mutation。此接口不承诺整个 transport 图、原生对象或模块环已经可回收。

## 显式结果生命周期与物理控制块接管

`xrtPromiseResolveOwnedPolicyV1` 在发布时绑定不可变的
`xfuturepayloadownershipv1 { size, Drop, Trace }`。该策略与代码必须比所有结果
活得更久，context 固定为空；失败不消费结果。它与旧的
`xrtPromiseResolveOwnedTraced` 不同：提供追踪函数并不自动获得生命周期认证。

回收器在同一次全图 freeze 中、调用 Count/Trace **之前**，用
`xrtFutureOwnershipAdapterV1` 及明确的策略身份白名单接纳物理控制块。
Future 与 Promise 是同一个节点，生产端引用不能凭估计扣除。未认证的拥有
载荷、正在完成的控制块、所有已注册 waiter，以及有取消观察者的令牌均拒绝。
转发 Owner、错误 Cause、取消 Parent 和载荷内的拥有边仍需逐一独立接纳。

Claim 可在提交前恢复；Clear 仅在最终重验的同一个 freeze 中隔离结果。
无观察者的 pending 控制块此时进入 CLOSED 并请求其自身取消，不通知用户代码。
真实结果、Owner、Error、Cancel 引用延迟到 freeze 外的 Finish 释放；重复 Finish
不重复消费。已 Clear 的控制块拒绝新增 Future/Promise 引用和结果读取。
普通终末释放仅对显式策略退出自身 mutation 后执行 Drop；旧回调保持保守隔离。
这不是对 pending task、Watch、原生回调或任意模块卸载的普遍授权。

### Pending 结果拥有真实生产者

`xrtPromiseProducerBindTakeV1` 给新建、私有、pending 的端点对绑定一个实际
拥有的生产者引用。要求 Future/Promise 总引用为 2、生产端引用为 1、没有
waiter 或已有绑定；成功仅消费一个预先取得的引用，失败完全不消费，也不调用
Count、Trace 或 Drop。绑定本身不分配内存；描述符和操作表必须不可变且常驻。

Future 的 Trace 报告这条真实边；不能只画边而不增加生产者的物理引用。
唯一终态发布在锁内摘取该引用，随后退出自己的锁和 mutation 执行 Drop，
并在通知输出 waiter 之前完成机械释放。Drop 产生的诊断不覆盖完成调用原有
错误；重复完成和重复 Finish 不重复释放。注册、活动调用或执行器仍须持有
独立的真实引用，保证 Drop 后的回调/释放尾部安全。丢弃消费端观察者不会
取消已受理工作，不得因此跳过语言回调或 finally。

`xrtFutureOwnershipAdapterV2` 增加单独的 producer 策略身份白名单，仍在
Count/Trace 前准入；V1 拒绝所有带 producer 的 pending 控制块。V2 只认证
这个控制块，不自动认证生产者节点，也仍拒绝注册 waiter。Clear 保留实际
producer 槽，Finish 才在 freeze 外释放；这不意味着含 Watch/frame 的完整图
已经可收集。必须另行完成关闭/通知与语义析构的顺序合同。

`future_ownership_adapter_tests` 保留原有测试，并新增 modular/single producer
合同测试：每个执行含 1300 次不消费的拒绝、100 次 OOM 下无分配绑定、500 次
终态先于通知的释放、100 个真实循环及 700 次跨线程锁/freeze 探针；检查
Claim/Restore/Clear/重复 Finish、错误身份和逐事务分配平衡。

### 已认证 Watch 的语义准备

`xrtFutureWatchInitOwnershipV1` 使用不可变的 `xfuturewatchownershipv1` 描述
Notify、Release 和实际 Data 拥有节点的 Ops；仍保持 64 字节 Watch 存储以及
READY/PENDING/ERROR 的原始接管规则。初始化不消费引用，PENDING 注册才承诺
原有引用；Release 返回这同一个实际引用，不能仅提供一条虚构 Trace 边。

`xrtFutureOwnershipAdapterV3` 在 Count/Trace 前匹配精确 Watch 策略身份，并
同时返回必须使用的 preparation 描述符。V1/V2 仍拒绝注册的 Watch。V3 不替代
每个子节点的独立认证，pending 和终态返回相同的生命周期及准备描述符身份。

有已认证 Watch、没有 producer 的无根 pending 源，通过普通 PromiseClose
完成 CLOSED 通知。带 producer 的中间结果返回 BUSY，等待源的 catch/finally
正常运行，不能提前关闭中间输出来跳过回调或改变顺序。描述符本身不提供完整
收集器；封闭的 producer 依赖环仍需要明确的关停协议，不能用 Clear 代替通知。

原 producer 测试另外覆盖每执行 100 个实际 pending Watch 循环，检查准入前
拒绝、先通知后 Release、稳定描述符、跨线程 freeze、可恢复 Claim、重复 Finish
与逐事务零存活增量。

## 多输入组合器的显式拥有与等待合同

### 回调槽位与物理拥有者

`xfuturewatchownershipv2` 在 Notify/Release 之外提供纯只读的 Reference 投影。
`xrtFutureWatchInitOwnershipV2` 仍使用 64 字节 Watch，保持 ERROR/READY 不接管、
PENDING 接管一次的规则。Data 可以是实际拥有者内嵌的槽位；Reference 必须返回
Release 真正归还的那一个物理 RC 节点，不能把不同槽位地址伪装成多个同计数节点。
投影不能分配、加锁、增减引用或调用语义回调；初始化和策略准入不执行投影。

`xfutureownershipadmissionv1` 是封闭策略集合，包含 payload、producer、直接
Watch、投影 Watch 和拥有型 CancelWatch 五组策略身份。`xrtFutureOwnershipAdapterV4`
先匹配身份再读取策略，拒绝时不改 preparation 输出。它仍返回同一个 Future
生命周期/准备描述符，且不替代对子节点的独立准入。V1/V2/V3 原拒绝边界不变。
`xfutureproducerownershipv1` 的 Drop 只归还一个真实生产者引用，不自行取消工作。

### 一次受理的拥有型映射

`xfuturecombineownershipv1` 明确一个实际 Data 引用及其 Ops、Drop、AllMap 和
PickMap。`xfutureallmapproc` 借用完整顺序的 All 输入；`xfuturepickmapproc` 借用
实际胜出槽位的 Pick。`xrtFutureAllMapOwnedPolicyV1`、`xrtFutureAnyMapOwnedPolicyV1`
和 `xrtFutureRaceMapOwnedPolicyV1` 沿用同一个原生组合器，不增加第二套引擎。

所有可失败准备均在接管 Data 和激活源回调之前完成。NULL 返回不消费 Data、
不调用映射/Drop/Trace，也不取消源。成功后回调必须同步完成或转发输出，否则
输出正常关闭。映射与 Drop 在 API 自身 mutation 外运行，但不暂停调用者已有的
外层 scope。Data、策略与映射代码的真实拥有和驻留仍由集成方保证；Trace 本身
不是认证。真实 plan pin 会延长组及 Data 生命周期，不能提前释放以满足测试次数。

原生策略入口分别为 `xrtFutureCombineProducerPolicyV1Get`、
`xrtFutureCombineWatchPolicyV2Get`、`xrtFutureCombineCancelPolicyV1Get`、
`xrtFutureCombineAllPayloadPolicyV1Get` 和 `xrtFutureCombinePickPayloadPolicyV1Get`。
它们描述实际输出、源注册、取消 Data 和原生结果拥有边。每个源槽均保留真实
Future 引用，包括重复输入；组和内嵌槽仍为一次分配，不新增逐输入 RC 对象。

`xrtFutureCombineOwnershipAdapterV1` 对原生组和已知精确映射策略返回生命周期及
准备描述符。旧 traced mapper、未知策略、发布/执行/清理中的组拒绝；拒绝输出
不变。Claim/Restore 使用同一 token。未完成组的 Prepare 只返回 BUSY，不主动
取消、移除输入监听或跳过已受理映射。正常完成/取消、全部回调尾部结束并真实
注销取消监听后才 Ready；整个图最终重验后 Clear，freeze 外 Finish 清空实际
Data/Source 槽并归还引用。支持不同 Finish 顺序和重复 Finish。

### 真实必需输入，不是回收许可

`xfuturewaitrulev1` 区分 `XFUTURE_WAIT_ALL_TERMINAL` 与
`XFUTURE_WAIT_ANY_TERMINAL`；`xfuturecombinewaitv1` 给出同一实际输出 Promise、
完整有序 Sources、Count、Rule 和 Race 专属的 CancelRemaining。
`xrtFutureCombineWaitV1` 只在完整物理图已经被冻结并以同一 token 声明不可达时
提供借用视图。ALL 的已结束槽仍保留，不能把部分完成改写为 ANY；ANY/RACE 必须
能证明尚未有胜出结果。发布、活动通知、取消派发或不同 claim 都拒绝且输出不变。

该描述不挑选一个 child 代替多输入规则，不沿任意 capture 猜等待关系，也不
提供死锁证明或取消权限。语言集成仍须实现 all/any 等待求解、映射代码拥有及
生成模块卸载验证，不能把这里的原生合同测试当成整个语言的联合验收。

原生回归模块 `future_combine_ownership_tests` 包含模块化和单头三个程序家族：
物理拥有图/准备/终态环、投影 Watch 接管/准入、并发映射/Drop/完成取消竞争。
既有 `future_combine`、`future_map_ownership_tests`、`future_waiter_ownership_tests`
和 `future_scope_tests` 继续运行，图结构断言按新增的真实 producer/CancelWatch
拥有边及真实终态注销更新，原有行为和失败回滚用例不删除。

### 可选调试观察状态

`xrtFutureDebugSnapshot` 返回首次观察、首次观察到终态的 `xtime` 毫秒时间戳及当前注册的
完成通知数量。时间不是任务实际提交/完成时间；首次观察一个已结束的 Future，
两个时间相同。通知数包括原生 continuation、TaskGroup 及公共 Watch，不包括
阻塞等待/协程等待的内部等待器；通知开始派发后不再计入挂接数量。

`xrtFutureDebugSetNameN` 复制精确字节长度（包括内嵌 NUL）；`(NULL,0)` 置空。
`xrtFutureDebugNameCopy` 返回独立、以 NUL 结尾的 `xstrview`，调用者用 `xrtFree`
释放 `Data`。在锁外分配和读取时钟，再持锁核对状态、复制或替换名称。成功观察保留当前错误且不重复通知处理器。调用方不会得到可能被并发替换的
借用指针，也不为保持旧视图累积历史名称。复制失败输出不变，改名失败保留旧名。
原生名称是任意字节；语言桥接自行验证 UTF-8。

未使用调试观察的 Future 只增加一个空指针，不额外分配或读取时钟。第一次观察
才分配叶状态；改名只有一个当前名称。叶状态没有第二套引用计数、Promise
引用、代码拥有边或回调；随实际 Future 最后引用释放，也经过图 Clear/Finish
的物理生命周期。claimed/cleared 图拒绝操作，这些接口不授予取消或回收权限。
所有调用可失败，不能登记为 no-raise；调用期间必须持有真实 Future 引用。

`future_debug_tests` 包含模块化/单头的实际分配账本、完整 OOM 前缀、并发改名、
独立副本及 Watch 计数；已有 ownership adapter 环测试增加命名叶状态与 Clear 拒绝。

### `xrtFutureAllMapOwnedPolicyV1`

```c
xfuture* xrtFutureAllMapOwnedPolicyV1(xfuture* const* pFutures, size_t iCount, ptr pData, const xfuturecombineownershipv1* pPolicy);
```

在接受任务前选择常驻拥有型策略；拒绝时不消费输入上下文。成功时遵守同族接口的映射、取消和释放顺序。

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pFutures` | `xfuture* const*` | 输入 Future 数组，重复元素保留顺序和独立输入槽。 |
| `iCount` | `size_t` | 输入数组元素数。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pPolicy` | `const xfuturecombineownershipv1*` | 不可变、常驻的认证策略；必须覆盖实际回调和强引用槽。 |

#### 返回值

成功交付调用方拥有的 Future 引用；提交或准备失败返回 NULL，尚未接受的数据仍归调用方。

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureAllMapOwnedTraced`

```c
xfuture* xrtFutureAllMapOwnedTraced(xfuture* const* pFutures, size_t iCount, xfutureallmapproc pMap, ptr pData, xfuturefreeproc pDestroy, ptr pDestroyData, xfutureownershiptrace pTrace);
```

All preparation succeeds before source notification/cancellation is possible.
NULL return does not consume data, invoke map/destroy/trace, or cancel inputs.
Non-NULL accepts data even if synchronous mapping fails: that failure is the
returned Future's outcome. Destroy(data, destroyData) runs exactly once after
mapping or cancellation and after the last source callback returns.
Trace(data, destroyData) describes the exact strong slots Destroy releases;
callbacks/code and borrowed pointers are not fictitious owning edges.
Destroy and Trace are required, including for an empty context. The caller
still supplies whole-graph quiescence and callback/code residency.
Any/All/Race retain their existing selection/order/cancellation contracts.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pFutures` | `xfuture* const*` | 输入 Future 数组，重复元素保留顺序和独立输入槽。 |
| `iCount` | `size_t` | 输入数组元素数。 |
| `pMap` | `xfutureallmapproc` | 映射回调，及其代码必须覆盖已接受工作的整个生存期。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pDestroy` | `xfuturefreeproc` | 已接受上下文的释放回调；不在提交失败时消费调用方数据。 |
| `pDestroyData` | `ptr` | 释放回调上下文；Trace 必须描述它实际释放的所有权槽。 |
| `pTrace` | `xfutureownershiptrace` | 精确枚举实际强引用槽的回调；不能把借用指针或代码指针当成所有权边。 |

#### 返回值

成功交付调用方拥有的 Future 引用；提交或准备失败返回 NULL，尚未接受的数据仍归调用方。

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureAnyMapOwnedPolicyV1`

```c
xfuture* xrtFutureAnyMapOwnedPolicyV1(xfuture* const* pFutures, size_t iCount, ptr pData, const xfuturecombineownershipv1* pPolicy);
```

在接受任务前选择常驻拥有型策略；拒绝时不消费输入上下文。成功时遵守同族接口的映射、取消和释放顺序。

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pFutures` | `xfuture* const*` | 输入 Future 数组，重复元素保留顺序和独立输入槽。 |
| `iCount` | `size_t` | 输入数组元素数。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pPolicy` | `const xfuturecombineownershipv1*` | 不可变、常驻的认证策略；必须覆盖实际回调和强引用槽。 |

#### 返回值

成功交付调用方拥有的 Future 引用；提交或准备失败返回 NULL，尚未接受的数据仍归调用方。

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureAnyMapOwnedTraced`

```c
xfuture* xrtFutureAnyMapOwnedTraced(xfuture* const* pFutures, size_t iCount, xfuturepickmapproc pMap, ptr pData, xfuturefreeproc pDestroy, ptr pDestroyData, xfutureownershiptrace pTrace);
```

在接受工作前绑定精确枚举拥有槽的 Trace，与实际 Destroy 释放的引用一致。失败不消费输入，成功后保留同族选择和取消语义。

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pFutures` | `xfuture* const*` | 输入 Future 数组，重复元素保留顺序和独立输入槽。 |
| `iCount` | `size_t` | 输入数组元素数。 |
| `pMap` | `xfuturepickmapproc` | 映射回调，及其代码必须覆盖已接受工作的整个生存期。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pDestroy` | `xfuturefreeproc` | 已接受上下文的释放回调；不在提交失败时消费调用方数据。 |
| `pDestroyData` | `ptr` | 释放回调上下文；Trace 必须描述它实际释放的所有权槽。 |
| `pTrace` | `xfutureownershiptrace` | 精确枚举实际强引用槽的回调；不能把借用指针或代码指针当成所有权边。 |

#### 返回值

成功交付调用方拥有的 Future 引用；提交或准备失败返回 NULL，尚未接受的数据仍归调用方。

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureBridgeWatchOwnedV1`

```c
bool xrtFutureBridgeWatchOwnedV1(xfuturebridge* pBridge, ptr pData, const xcancelwatchownershipv1* pPolicy);
```

Same bridge storage and setup protocol; success consumes one real Data
reference under the explicit resident cancel policy, failure consumes none.
Notify/Drop and Unwatch waits run outside bridge-owned mutation scopes.
The embedding owner coordinates its own activity, RC and code residency.
As with the legacy bridge, mutating calls are owner-serialized; only Wait
observes setup concurrently. Reentrant installation/unlink is rejected.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pBridge` | `xfuturebridge*` | 借用的 xfuturebridge* 对象或调用方结果槽，按上述操作契约使用。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pPolicy` | `const xcancelwatchownershipv1*` | 不可变、常驻的认证策略；必须覆盖实际回调和强引用槽。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureBridgeWatchOwnershipV1`

```c
bool xrtFutureBridgeWatchOwnershipV1(const xfuturebridge* pBridge, xrtownershipref* pReference);
```

Read-only under whole-graph freeze: the ONE actual owned Watch, never the
borrowed Promise or a synthetic bridge node. Installation, unlink, unpublished
setup and a live legacy borrowed-data Watch refuse without modifying output
or diagnostics. A successful empty reference means no owned registration.
The owner must separately trace its real Promise and independently admit
Watch/context policy identities; this view is not lifecycle certification.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pBridge` | `const xfuturebridge*` | 借用的 const xfuturebridge* 对象或调用方结果槽，按上述操作契约使用。 |
| `pReference` | `xrtownershipref*` | 借用的 xrtownershipref* 对象或调用方结果槽，按上述操作契约使用。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureCombineAllPayloadPolicyV1Get`

```c
const xfuturepayloadownershipv1* xrtFutureCombineAllPayloadPolicyV1Get(void);
```

返回该库实例的常驻、不可变策略描述。策略覆盖真实拥有槽，调用方仍须独立准入每个子节点并保证回调代码驻留。

#### 参数

无参数。

#### 返回值

借用的常驻策略指针，不释放、不修改。

#### 错误

NULL 表示准入拒绝或不识别；不调用未知策略回调，不授予生命周期或代码卸载权限。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureCombineCancelPolicyV1Get`

```c
const xcancelwatchownershipv1* xrtFutureCombineCancelPolicyV1Get(void);
```

返回该库实例的常驻、不可变策略描述。策略覆盖真实拥有槽，调用方仍须独立准入每个子节点并保证回调代码驻留。

#### 参数

无参数。

#### 返回值

借用的常驻策略指针，不释放、不修改。

#### 错误

NULL 表示准入拒绝或不识别；不调用未知策略回调，不授予生命周期或代码卸载权限。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureCombineOwnershipAdapterV1`

```c
const xrtownershipadapterv1* xrtFutureCombineOwnershipAdapterV1(xrtownershipref Reference, const xfuturecombineownershipv1* const* pPolicies, size_t iPolicyCount, const xrtownershippreparationv1** ppPreparation);
```

在调用方提供的全图冻结下，按精确描述符与策略身份查询生命周期适配器；未认证、活动或不稳定对象返回 NULL。返回描述符为借用，不能绕过子节点的独立准入。

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `Reference` | `xrtownershipref` | 借用的物理所有权视图；查询前保证整个可达图静止及代码驻留。 |
| `pPolicies` | `const xfuturecombineownershipv1* const*` | 调用方认可的常驻、不可变策略指针白名单；按真实指针身份匹配。 |
| `iPolicyCount` | `size_t` | 策略白名单元素数，零表示没有显式授权策略。 |
| `ppPreparation` | `const xrtownershippreparationv1**` | 成功时交付语义准备协议；失败不修改。必须与生命周期适配器配套使用。 |

#### 返回值

借用的常驻适配器；不满足完整准入协议返回 NULL。拒绝不等于空图。

#### 错误

NULL 表示准入拒绝或不识别；不调用未知策略回调，不授予生命周期或代码卸载权限。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureCombinePickPayloadPolicyV1Get`

```c
const xfuturepayloadownershipv1* xrtFutureCombinePickPayloadPolicyV1Get(void);
```

返回该库实例的常驻、不可变策略描述。策略覆盖真实拥有槽，调用方仍须独立准入每个子节点并保证回调代码驻留。

#### 参数

无参数。

#### 返回值

借用的常驻策略指针，不释放、不修改。

#### 错误

NULL 表示准入拒绝或不识别；不调用未知策略回调，不授予生命周期或代码卸载权限。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureCombineProducerPolicyV1Get`

```c
const xfutureproducerownershipv1* xrtFutureCombineProducerPolicyV1Get(void);
```

These exact resident policies describe real producer, source-registration,
cancellation and raw-result references. Their presence does not admit the
group or its Data: the collector independently resolves every node.

#### 参数

无参数。

#### 返回值

借用的常驻策略指针，不释放、不修改。

#### 错误

NULL 表示准入拒绝或不识别；不调用未知策略回调，不授予生命周期或代码卸载权限。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureCombineWaitV1`

```c
bool xrtFutureCombineWaitV1(xrtownershipref Reference, const void* pToken, xfuturecombinewaitv1* pWait);
```

Borrowed semantic input slots, not arbitrary capture edges. The complete
physical graph must be frozen and claimed unreachable by the same token.
Only a stable pending group with real pending registrations is described;
all completed slots are retained in order, including duplicates. ALL needs
every input terminal; ANY/RACE need one, with Race alone cancelling losers.
Output stays unchanged on refusal. This read-only fact is not cancellation
authority, a deadlock proof, or permission to skip normal callbacks.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `Reference` | `xrtownershipref` | 借用的物理所有权视图；查询前保证整个可达图静止及代码驻留。 |
| `pToken` | `const void*` | 冻结并声明不可达图时使用的同一个独占 claim token。 |
| `pWait` | `xfuturecombinewaitv1*` | 成功时交付组合输入等待关系；不授予取消或跳过回调的权限。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureCombineWatchPolicyV2Get`

```c
const xfuturewatchownershipv2* xrtFutureCombineWatchPolicyV2Get(void);
```

返回组合 Future 的真实 source Watch 策略，包含生命周期和语义准备；它不认证任意映射上下文。

#### 参数

无参数。

#### 返回值

借用的常驻策略指针，不释放、不修改。

#### 错误

NULL 表示准入拒绝或不识别；不调用未知策略回调，不授予生命周期或代码卸载权限。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureDebugNameCopy`

```c
bool xrtFutureDebugNameCopy(xfuture* pFuture, xstrview* pOutput);
```

Return an owned, byte-exact, NUL-terminated copy. Free Output.Data with
xrtFree. Embedded NUL is data. Failure leaves Output unchanged. Keep an
actual Future reference during this call, not for the returned copy.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pFuture` | `xfuture*` | 借用的 xfuture* 对象或调用方结果槽，按上述操作契约使用。 |
| `pOutput` | `xstrview*` | 调用方输出槽；具体拥有型结果按下述契约释放。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureDebugSetNameN`

```c
bool xrtFutureDebugSetNameN(xfuture* pFuture, cstr Name, size_t Size);
```

Copy exactly Size bytes, including embedded NUL. (NULL,0) sets empty.
Preparation failure preserves the current name and observation state.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pFuture` | `xfuture*` | 借用的 xfuture* 对象或调用方结果槽，按上述操作契约使用。 |
| `Name` | `cstr` | 要复制的名字字节；允许内嵌 NUL，空名字可用 NULL、零长度。 |
| `Size` | `size_t` | 精确字节长度，不靠终止 NUL 计算。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureDebugSnapshot`

```c
bool xrtFutureDebugSnapshot(xfuture* pFuture, xfuturedebugsnapshot* pOutput);
```

读取一致的 Future 状态与调试计数，不消费结果、不调用用户映射或释放回调。

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pFuture` | `xfuture*` | 借用的 xfuture* 对象或调用方结果槽，按上述操作契约使用。 |
| `pOutput` | `xfuturedebugsnapshot*` | 调用方输出槽；具体拥有型结果按下述契约释放。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureOwnership`

```c
xrtownershipref xrtFutureOwnership(const xfuture* pFuture);
```

Borrowed views of the SAME physical control block: every FutureRef and
PromiseRef owns one reference. Do not invent a second Promise node.
Trace includes cancellation parents, error causes, forwarded source and
explicitly described owned payload/context. Unknown owned payloads and
registered waiters fail closed unless their complete adapters are supplied.
Pending with no waiters is inspectable; producer references remain roots.
Whole-graph quiescence through any later commit and callback code residency
remain the caller's responsibility; this API does not establish either.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pFuture` | `const xfuture*` | 借用的 const xfuture* 对象或调用方结果槽，按上述操作契约使用。 |

#### 返回值

借用的物理视图；空视图不产生拥有引用，检查前仍需保证全图静止。

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureOwnershipAdapterV1`

```c
const xrtownershipadapterv1* xrtFutureOwnershipAdapterV1(xrtownershipref Reference, const xfuturepayloadownershipv1* const* pPolicies, size_t iPolicyCount);
```

Query under whole-graph freeze before Count/Trace. Pending, forwarded and
terminal control blocks share one physical adapter. Completing operations,
all registered waiters, unrecognized owned policies and observed cancel
tokens are refused without invoking any payload/waiter trace. An empty
allowlist admits only results without an owned payload. Pending retirement
preserves last-producer CLOSED/cancellation semantics at Clear, without
notification. Finish releases actual retired slots outside freeze.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `Reference` | `xrtownershipref` | 借用的物理所有权视图；查询前保证整个可达图静止及代码驻留。 |
| `pPolicies` | `const xfuturepayloadownershipv1* const*` | 调用方认可的常驻、不可变策略指针白名单；按真实指针身份匹配。 |
| `iPolicyCount` | `size_t` | 策略白名单元素数，零表示没有显式授权策略。 |

#### 返回值

借用的常驻适配器；不满足完整准入协议返回 NULL。拒绝不等于空图。

#### 错误

NULL 表示准入拒绝或不识别；不调用未知策略回调，不授予生命周期或代码卸载权限。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureOwnershipAdapterV2`

```c
const xrtownershipadapterv1* xrtFutureOwnershipAdapterV2(xrtownershipref Reference, const xfuturepayloadownershipv1* const* pPolicies, size_t iPolicyCount, const xfutureproducerownershipv1* const* pProducerPolicies, size_t iProducerPolicyCount);
```

Add an explicit producer-policy allowlist. V1 continues to refuse any live
producer edge. Neither entry admits registered waiters or an unknown child;
identity is matched before reading a policy or invoking any child callback.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `Reference` | `xrtownershipref` | 借用的物理所有权视图；查询前保证整个可达图静止及代码驻留。 |
| `pPolicies` | `const xfuturepayloadownershipv1* const*` | 调用方认可的常驻、不可变策略指针白名单；按真实指针身份匹配。 |
| `iPolicyCount` | `size_t` | 策略白名单元素数，零表示没有显式授权策略。 |
| `pProducerPolicies` | `const xfutureproducerownershipv1* const*` | 真实 producer 边的策略白名单。 |
| `iProducerPolicyCount` | `size_t` | producer 策略数量。 |

#### 返回值

借用的常驻适配器；不满足完整准入协议返回 NULL。拒绝不等于空图。

#### 错误

NULL 表示准入拒绝或不识别；不调用未知策略回调，不授予生命周期或代码卸载权限。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureOwnershipAdapterV3`

```c
const xrtownershipadapterv1* xrtFutureOwnershipAdapterV3(xrtownershipref Reference, const xfuturepayloadownershipv1* const* pPolicies, size_t iPolicyCount, const xfutureproducerownershipv1* const* pProducerPolicies, size_t iProducerPolicyCount, const xfuturewatchownershipv1* const* pWatchPolicies, size_t iWatchPolicyCount, const xrtownershippreparationv1** ppPreparation);
```

V3 additionally admits exact Watch policies and returns mandatory semantic
preparation alongside the SAME lifecycle adapter. Before object Finalize,
prepare producerless pending sources through normal CLOSED notification,
then rebuild the whole graph. Produced results defer to their real producer;
never close an intermediate result before its source's catch/finally runs.
Closed dependency cycles may require a further explicit shutdown protocol;
BUSY does not authorize clearing a live Watch or skipping accepted work.
Output is unchanged on refusal. Use both descriptors, never V1-only planning.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `Reference` | `xrtownershipref` | 借用的物理所有权视图；查询前保证整个可达图静止及代码驻留。 |
| `pPolicies` | `const xfuturepayloadownershipv1* const*` | 调用方认可的常驻、不可变策略指针白名单；按真实指针身份匹配。 |
| `iPolicyCount` | `size_t` | 策略白名单元素数，零表示没有显式授权策略。 |
| `pProducerPolicies` | `const xfutureproducerownershipv1* const*` | 真实 producer 边的策略白名单。 |
| `iProducerPolicyCount` | `size_t` | producer 策略数量。 |
| `pWatchPolicies` | `const xfuturewatchownershipv1* const*` | 已认证 Watch 策略白名单。 |
| `iWatchPolicyCount` | `size_t` | Watch 策略数量。 |
| `ppPreparation` | `const xrtownershippreparationv1**` | 成功时交付语义准备协议；失败不修改。必须与生命周期适配器配套使用。 |

#### 返回值

借用的常驻适配器；不满足完整准入协议返回 NULL。拒绝不等于空图。

#### 错误

NULL 表示准入拒绝或不识别；不调用未知策略回调，不授予生命周期或代码卸载权限。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureOwnershipAdapterV5`

```c
const xrtownershipadapterv1* xrtFutureOwnershipAdapterV5(
    xrtownershipref Reference, const xfutureownershipadmissionv1* pAdmission,
    const xrtownershipfinishv1** ppCompletion);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `Reference` | 借用的物理对象与精确 Count/Trace 操作表身份；不增加普通拥有引用。 |
| `pAdmission` | 拥有图准入配置或检查回调，须显式识别允许的精确策略身份。 |
| `ppCompletion` | 用于接收完成对象或任务组条目的输出指针。 |


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

空指针表示对象、精确策略或静止条件不满足；准入拒绝不等同于系统调用失败，不得对拒绝的对象继续执行接管协议。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/future/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。



显式的 Clear 后退役协议，不在语言终结前关闭待决 Future 或触发
观察者。查询在全图冻结中按真实策略指针白名单验证 payload、
producer、直接及投影 Watch、取消观察者；未知和 legacy 注册仍
拒绝。每个传递节点都须独立准入，拒绝不修改完成输出槽。

调用方必须共同验证 Adapter、配套 completion 的大小、精确身份
和代码驻留，完成全部语义终结后再在同一次冻结中 Clear 全部可收集
节点。Clear 只把端点标为退役关闭，不派发回调、不解绑、不释放强
槽，也不把一个单独存活的取消令牌改成已请求状态。

所有实际计划引用保留到整个完成阶段结束。在冻结和 mutation
之外使用 completion 的 Step，不得仅调用旧 bool Finish。等待
注册仍存在时返回 BUSY，不改变拥有边；真实注册拥有者负责解绑，
之后 Step 才移走并释放 payload、producer、Owner、Error 和 Cancel。
READY 幂等，FAILED 即使无诊断对象也必须作为失败处理。

此版本必须与 Cancel Watch V2、Token V3 及支持对应完成协议的
注册拥有者配套使用。旧 V1 至 V4 的准备协议和描述符身份保持不变，
不得在同一物理节点上混用两种准入身份。

完整循环、顺序和拒绝路径见
[TaskGroup 退役测试](../../tests/concurrency/test_task_group_retirement.c)。

### `xrtFutureOwnershipAdapterV4`

```c
const xrtownershipadapterv1* xrtFutureOwnershipAdapterV4(xrtownershipref Reference, const xfutureownershipadmissionv1* pAdmission, const xrtownershippreparationv1** ppPreparation);
```

在调用方提供的全图冻结下，按精确描述符与策略身份查询生命周期适配器；未认证、活动或不稳定对象返回 NULL。返回描述符为借用，不能绕过子节点的独立准入。

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `Reference` | `xrtownershipref` | 借用的物理所有权视图；查询前保证整个可达图静止及代码驻留。 |
| `pAdmission` | `const xfutureownershipadmissionv1*` | 包含 payload、producer 和 Watch 授权的不可变准入描述。 |
| `ppPreparation` | `const xrtownershippreparationv1**` | 成功时交付语义准备协议；失败不修改。必须与生命周期适配器配套使用。 |

#### 返回值

借用的常驻适配器；不满足完整准入协议返回 NULL。拒绝不等于空图。

#### 错误

NULL 表示准入拒绝或不识别；不调用未知策略回调，不授予生命周期或代码卸载权限。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureRaceMapOwnedPolicyV1`

```c
xfuture* xrtFutureRaceMapOwnedPolicyV1(xfuture* const* pFutures, size_t iCount, ptr pData, const xfuturecombineownershipv1* pPolicy);
```

在接受任务前选择常驻拥有型策略；拒绝时不消费输入上下文。成功时遵守同族接口的映射、取消和释放顺序。

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pFutures` | `xfuture* const*` | 输入 Future 数组，重复元素保留顺序和独立输入槽。 |
| `iCount` | `size_t` | 输入数组元素数。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pPolicy` | `const xfuturecombineownershipv1*` | 不可变、常驻的认证策略；必须覆盖实际回调和强引用槽。 |

#### 返回值

成功交付调用方拥有的 Future 引用；提交或准备失败返回 NULL，尚未接受的数据仍归调用方。

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureRaceMapOwnedTraced`

```c
xfuture* xrtFutureRaceMapOwnedTraced(xfuture* const* pFutures, size_t iCount, xfuturepickmapproc pMap, ptr pData, xfuturefreeproc pDestroy, ptr pDestroyData, xfutureownershiptrace pTrace);
```

在接受工作前绑定精确枚举拥有槽的 Trace，与实际 Destroy 释放的引用一致。失败不消费输入，成功后保留同族选择和取消语义。

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pFutures` | `xfuture* const*` | 输入 Future 数组，重复元素保留顺序和独立输入槽。 |
| `iCount` | `size_t` | 输入数组元素数。 |
| `pMap` | `xfuturepickmapproc` | 映射回调，及其代码必须覆盖已接受工作的整个生存期。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pDestroy` | `xfuturefreeproc` | 已接受上下文的释放回调；不在提交失败时消费调用方数据。 |
| `pDestroyData` | `ptr` | 释放回调上下文；Trace 必须描述它实际释放的所有权槽。 |
| `pTrace` | `xfutureownershiptrace` | 精确枚举实际强引用槽的回调；不能把借用指针或代码指针当成所有权边。 |

#### 返回值

成功交付调用方拥有的 Future 引用；提交或准备失败返回 NULL，尚未接受的数据仍归调用方。

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureWatchInitOwnershipV1`

```c
bool xrtFutureWatchInitOwnershipV1(xfuturewatch* pWatch, ptr pData, const xfuturewatchownershipv1* pPolicy);
```

Preserve 64-byte Watch storage and READY/PENDING/ERROR ownership rules.
Initialization alone does not consume Data; registration commits the same
caller-owned reference that Release returns. READY is still caller-driven.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pWatch` | `xfuturewatch*` | 有效注册；必须与派发、解绑和销毁串行。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pPolicy` | `const xfuturewatchownershipv1*` | 不可变、常驻的认证策略；必须覆盖实际回调和强引用槽。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureWatchInitOwnershipV2`

```c
bool xrtFutureWatchInitOwnershipV2(xfuturewatch* pWatch, ptr pData, const xfuturewatchownershipv2* pPolicy);
```

Same 64-byte storage and ERROR/READY/PENDING transfer rules as V1. No
projection is invoked by initialization or adapter admission.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pWatch` | `xfuturewatch*` | 有效注册；必须与派发、解绑和销毁串行。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pPolicy` | `const xfuturewatchownershipv2*` | 不可变、常驻的认证策略；必须覆盖实际回调和强引用槽。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureWatchInitPhased`

```c
bool xrtFutureWatchInitPhased(xfuturewatch* pWatch, xfuturewatchproc pNotify, xfuturewatchreleaseproc pRelease, ptr pData, xrtownershiptrace pTrace);
```

Explicit cooperative callback admission, not inferred from a Trace callback.
Like InitTraced, but Notify/Release run outside the Future mutation domain.
The resident callbacks must coordinate every count/edge/storage transition,
reject inspection of active/private data, and independently pin their code.
Detached notification/release callers retain their real ownership until the
callback returns. No mutation scope may span a wait or arbitrary callback.
Unphased Watch, internal waiters and payload finalizers keep conservative
mutation scopes. Storage size, READY/PENDING/ERROR and release rules match
InitTraced; READY still leaves Notify/Release to the registering caller.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pWatch` | `xfuturewatch*` | 有效注册；必须与派发、解绑和销毁串行。 |
| `pNotify` | `xfuturewatchproc` | 借用的 xfuturewatchproc 对象或调用方结果槽，按上述操作契约使用。 |
| `pRelease` | `xfuturewatchreleaseproc` | 上下文释放回调；在实际最后一份拥有关系结束后调用。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pTrace` | `xrtownershiptrace` | 精确枚举实际强引用槽的回调；不能把借用指针或代码指针当成所有权边。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtFutureWatchInitTraced`

```c
bool xrtFutureWatchInitTraced(xfuturewatch* pWatch, xfuturewatchproc pNotify, xfuturewatchreleaseproc pRelease, ptr pData, xrtownershiptrace pTrace);
```

Initialize with an immutable description of the strong slots released by
pRelease(pData). Both callbacks are required. Unique context storage is
folded into the Future's edges; shared state is a physical node. Init is
allocation-free and consumes nothing; only WatchAdd(PENDING) transfers the
registration/release right. READY and ERROR keep it with the caller.
Storage size and old Init semantics are unchanged. A linked adapter may be
inspected only at a whole-graph quiescent point with callback code resident;
this does not establish a safepoint or permit concurrent frame inspection.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pWatch` | `xfuturewatch*` | 有效注册；必须与派发、解绑和销毁串行。 |
| `pNotify` | `xfuturewatchproc` | 借用的 xfuturewatchproc 对象或调用方结果槽，按上述操作契约使用。 |
| `pRelease` | `xfuturewatchreleaseproc` | 上下文释放回调；在实际最后一份拥有关系结束后调用。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pTrace` | `xrtownershiptrace` | 精确枚举实际强引用槽的回调；不能把借用指针或代码指针当成所有权边。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtPromiseOwnership`

```c
xrtownershipref xrtPromiseOwnership(const xpromise* pPromise);
```

Promise 与 Future 引用指向同一个物理控制块，不能凭两个视图制造第二个节点。

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pPromise` | `const xpromise*` | 借用的 const xpromise* 对象或调用方结果槽，按上述操作契约使用。 |

#### 返回值

借用的物理视图；空视图不产生拥有引用，检查前仍需保证全图静止。

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtPromiseProducerBindTakeV1`

```c
bool xrtPromiseProducerBindTakeV1(xpromise* pPromise, xrtownershipref Producer, const xfutureproducerownershipv1* pPolicy);
```

Bind once to a private, pending, newly created Future/Promise pair (one
reference per endpoint, no waiters). No allocation or user callback.
Success consumes ONE existing Producer reference; failure consumes nothing.
The result traces that real edge until terminal publication detaches it;
completion releases it exactly once outside lock/mutation before notifying
the result's waiters. Merely dropping a Future observer does not cancel work.
The caller keeps an independent activation/registration reference until
its own callback and release tails finish. An enclosing caller-owned scope
is never suspended. A trace-only or unknown policy is not collection proof.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pPromise` | `xpromise*` | 借用的 xpromise* 对象或调用方结果槽，按上述操作契约使用。 |
| `Producer` | `xrtownershipref` | xrtownershipref 值；约束与效果见上述操作契约。 |
| `pPolicy` | `const xfutureproducerownershipv1*` | 不可变、常驻的认证策略；必须覆盖实际回调和强引用槽。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtPromiseProducerBindTakeV2`

```c
bool xrtPromiseProducerBindTakeV2(xpromise* pPromise, xrtownershipref Producer, const xfutureproducerownershipv1* pPolicy, const xfutureproducercancellationv1* pCancellation);
```

Same bind-once/private-pair/transfer rules as V1. The cancellation capability
belongs to that exact producer. xrtFutureCancel requests its output token,
then calls Request only for the first accepted explicit request. Terminal
publication may race Request; the independently retained producer decides
whether any activation remains. Merely dropping an observer still does not
cancel work. Raw token requests and PromiseClose are not routed through it.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pPromise` | `xpromise*` | 借用的 xpromise* 对象或调用方结果槽，按上述操作契约使用。 |
| `Producer` | `xrtownershipref` | xrtownershipref 值；约束与效果见上述操作契约。 |
| `pPolicy` | `const xfutureproducerownershipv1*` | 不可变、常驻的认证策略；必须覆盖实际回调和强引用槽。 |
| `pCancellation` | `const xfutureproducercancellationv1*` | 借用的 const xfutureproducercancellationv1* 对象或调用方结果槽，按上述操作契约使用。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtPromiseResolveOwnedPolicyV1`

```c
bool xrtPromiseResolveOwnedPolicyV1(xpromise* pPromise, ptr pValue, const xfuturepayloadownershipv1* pPolicy);
```

Publish an explicitly certified owned result atomically. Failure does not
consume the box. This does not authorize collection by itself: a resolver
must recognize the exact policy identity and independently admit children.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pPromise` | `xpromise*` | 借用的 xpromise* 对象或调用方结果槽，按上述操作契约使用。 |
| `pValue` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pPolicy` | `const xfuturepayloadownershipv1*` | 不可变、常驻的认证策略；必须覆盖实际回调和强引用槽。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。



### `xrtPromiseResolveOwnedTraced`

```c
bool xrtPromiseResolveOwnedTraced(xpromise* pPromise, ptr pValue, xfuturefreeproc pDestroy, ptr pDestroyData, xfutureownershiptrace pTrace);
```

Atomically publish value, destructor, context and non-NULL ownership trace.
Success transfers the same ownership as ResolveOwned. Failure (including
duplicate completion) transfers nothing and never calls Destroy/Trace.
The immutable trace and destructor remain resident for the result lifetime;
trace follows the read-only xrtOwnershipInspect callback contract.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pPromise` | `xpromise*` | 借用的 xpromise* 对象或调用方结果槽，按上述操作契约使用。 |
| `pValue` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pDestroy` | `xfuturefreeproc` | 已接受上下文的释放回调；不在提交失败时消费调用方数据。 |
| `pDestroyData` | `ptr` | 释放回调上下文；Trace 必须描述它实际释放的所有权槽。 |
| `pTrace` | `xfutureownershiptrace` | 精确枚举实际强引用槽的回调；不能把借用指针或代码指针当成所有权边。 |

#### 返回值

true 表示完成，false 表示拒绝或失败；失败时的输出及数据所有权按上述契约处理。

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 操作完成 | 按上述契约交付结果 |
| `false` | 拒绝、忙碌或失败 | 正常不成立及忙碌按本节错误契约区分；其余失败状态见上述契约 |

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/future/main.c](../../examples/concurrency/future/main.c)，结合本节参数和生存期规则使用。




### `xfutureallmapproc`

All 组合的映射入口；输入结果按原始顺序提供，重复输入保留，输出值按 payload 生命周期交付。

```c
typedef void (*xfutureallmapproc)(const xfutureall* pInput, xpromise* pOutput, ptr pData);
```


### `xfuturecombineownershipv1`

认证组合映射上下文的不可变策略。映射与释放必须对应真实 Data 引用，不认证任意捕获或子节点。

```c
typedef struct xfuturecombineownershipv1 {
	size_t size;
	xfutureallmapproc AllMap;
	xfuturepickmapproc PickMap;
	void (*Drop)(const void* pData);
	const xrtownershipops* Ops;
} xfuturecombineownershipv1;
```


| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 描述符字节大小，必须与当前协议版本相符。 |
| `AllMap` | `xfutureallmapproc` | All 的有序结果映射入口。 |
| `PickMap` | `xfuturepickmapproc` | Any/Race 的选中输入映射入口。 |
| `Ops` | `const xrtownershipops*` | 同一物理 Data 节点的计数和真实边枚举操作表。 |

### `xfuturecombinewaitv1`

只读语义等待事实，包括原序输入与等待规则。必须在同 token 的冻结不可达声明下读取，不能据此取消输入。

```c
typedef struct xfuturecombinewaitv1 {
	size_t size;
	xpromise* Output;
	xfuture* const* Sources;
	size_t Count;
	xfuturewaitrulev1 Rule;
	bool CancelRemaining;
} xfuturecombinewaitv1;
```


| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 描述符字节大小，必须与当前协议版本相符。 |
| `Output` | `xpromise*` | `Output` 的 xpromise* 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |
| `Sources` | `xfuture* const*` | `Sources` 的 xfuture* const* 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |
| `Count` | `size_t` | `Count` 的 size_t 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |
| `Rule` | `xfuturewaitrulev1` | `Rule` 的 xfuturewaitrulev1 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |
| `CancelRemaining` | `bool` | `CancelRemaining` 的 bool 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |

### `xfuturedebugsnapshot`

一致的 Future 调试状态及计数快照；名字另由 NameCopy 取得拥有型字节副本。

```c
typedef struct xfuturedebugsnapshot {
	xtime FirstObserved;
	xtime FirstTerminalObserved;
	size_t PendingWatches;
} xfuturedebugsnapshot;
```


| 字段 | 类型 | 语义 |
|---|---|---|
| `FirstObserved` | `xtime` | `FirstObserved` 的 xtime 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |
| `FirstTerminalObserved` | `xtime` | `FirstTerminalObserved` 的 xtime 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |
| `PendingWatches` | `size_t` | `PendingWatches` 的 size_t 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |

### `xfutureownershipadmissionv1`

V4 的 payload、producer、Watch 及取消能力准入集合。列表按指针身份匹配，策略及回调代码必须常驻。

```c
typedef struct xfutureownershipadmissionv1 {
	size_t size;
	const xfuturepayloadownershipv1* const* PayloadPolicies;
	size_t PayloadPolicyCount;
	const xfutureproducerownershipv1* const* ProducerPolicies;
	size_t ProducerPolicyCount;
	const xfuturewatchownershipv1* const* WatchPolicies;
	size_t WatchPolicyCount;
	const xfuturewatchownershipv2* const* ProjectedWatchPolicies;
	size_t ProjectedWatchPolicyCount;
	const xcancelwatchownershipv1* const* CancelWatchPolicies;
	size_t CancelWatchPolicyCount;
} xfutureownershipadmissionv1;
```


| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 描述符字节大小，必须与当前协议版本相符。 |
| `PayloadPolicies` | `const xfuturepayloadownershipv1* const*` | payload 策略白名单，按精确身份匹配。 |
| `PayloadPolicyCount` | `size_t` | payload 策略白名单元素数。 |
| `ProducerPolicies` | `const xfutureproducerownershipv1* const*` | producer 策略白名单。 |
| `ProducerPolicyCount` | `size_t` | producer 策略数量。 |
| `WatchPolicies` | `const xfuturewatchownershipv1* const*` | 真实注册 Watch 的策略白名单。 |
| `WatchPolicyCount` | `size_t` | Watch 策略数量。 |
| `ProjectedWatchPolicies` | `const xfuturewatchownershipv2* const*` | `ProjectedWatchPolicies` 的 const xfuturewatchownershipv2* const* 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |
| `ProjectedWatchPolicyCount` | `size_t` | `ProjectedWatchPolicyCount` 的 size_t 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |
| `CancelWatchPolicies` | `const xcancelwatchownershipv1* const*` | `CancelWatchPolicies` 的 const xcancelwatchownershipv1* const* 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |
| `CancelWatchPolicyCount` | `size_t` | `CancelWatchPolicyCount` 的 size_t 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |

### `xfutureownershiptrace`

枚举结果或映射上下文里实际拥有槽的回调；与实际 Destroy 释放的槽一致。

```c
typedef bool (*xfutureownershiptrace)(const void* pValue, const void* pData,
	xrtownershipvisitor pVisit, ptr pContext);
```


### `xfuturepayloadownershipv1`

拥有型成功结果的不可变 Drop/Trace 策略；不认证 producer 或用户回调数据。

```c
typedef struct xfuturepayloadownershipv1 {
	size_t size;
	xfuturefreeproc Drop;
	xfutureownershiptrace Trace;
} xfuturepayloadownershipv1;
```


| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 描述符字节大小，必须与当前协议版本相符。 |
| `Drop` | `xfuturefreeproc` | `Drop` 的 xfuturefreeproc 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |
| `Trace` | `xfutureownershiptrace` | 精确枚举 Destroy/Drop 释放的所有强引用槽。 |

### `xfuturepickmapproc`

Any/Race 组合的选中输入映射入口；Race 的取消语义不能推广到 Any。

```c
typedef void (*xfuturepickmapproc)(const xfuturepick* pInput, xpromise* pOutput, ptr pData);
```


### `xfutureproducercancellationv1`

同一真实 producer 节点的合作取消能力。Retain 只取得真实引用，Request 在 Future 锁和当前变更作用域外执行，不制造终态。

```c
typedef struct xfutureproducercancellationv1 {
	size_t size;
	bool (*Retain)(const void* pProducer);
	void (*Request)(const void* pProducer);
} xfutureproducercancellationv1;
```


| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 描述符字节大小，必须与当前协议版本相符。 |

### `xfutureproducerownershipv1`

结果实际持有的 producer 引用及驻留 Drop。不能跳过被接受工作的 finally、回调或代码生存期。

```c
typedef struct xfutureproducerownershipv1 {
	size_t size;
	void (*Drop)(const void* pProducer);
} xfutureproducerownershipv1;
```


| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 描述符字节大小，必须与当前协议版本相符。 |

### `xfuturewaitrulev1`

组合等待规则：All 要求全部终态，Any/Race 要求一个；描述等待关系本身不执行取消。

```c
typedef enum xfuturewaitrulev1 {
	XFUTURE_WAIT_ALL_TERMINAL = 1,
	XFUTURE_WAIT_ANY_TERMINAL = 2
} xfuturewaitrulev1;
```


| 值 | 语义 |
|---|---|
| `XFUTURE_WAIT_ALL_TERMINAL` | 全部输入终态才可继续。 |
| `XFUTURE_WAIT_ANY_TERMINAL` | 任一输入终态即可继续，不自动取消其他输入。 |

### `xfuturewatchownershipv1`

注册持有一个实际 Data 节点引用；Release 对应这份引用，Data 子图必须独立准入。

```c
typedef struct xfuturewatchownershipv1 {
	size_t size;
	xfuturewatchproc Notify;
	xfuturewatchreleaseproc Release;
	const xrtownershipops* Ops;
} xfuturewatchownershipv1;
```


| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 描述符字节大小，必须与当前协议版本相符。 |
| `Notify` | `xfuturewatchproc` | 通知入口，代码覆盖已接受注册的全部生存期。 |
| `Release` | `xfuturewatchreleaseproc` | 释放上下文实际拥有引用的回调。 |
| `Ops` | `const xrtownershipops*` | 同一物理 Data 节点的计数和真实边枚举操作表。 |

### `xfuturewatchownershipv2`

在 V1 基础上支持从通知地址投影到实际物理所有者，并提供匹配的语义准备；不能制造额外引用。

```c
typedef struct xfuturewatchownershipv2 {
	size_t size;
	xfuturewatchproc Notify;
	xfuturewatchreleaseproc Release;
	xrtownershipref (*Reference)(const void* pData);
} xfuturewatchownershipv2;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 描述符字节大小，必须与当前协议版本相符。 |
| `Notify` | `xfuturewatchproc` | 通知入口，代码覆盖已接受注册的全部生存期。 |
| `Release` | `xfuturewatchreleaseproc` | 释放上下文实际拥有引用的回调。 |

## 原生对象与异步协议补充参考

拥有图引用描述实际强引用边，不是额外 pin；适配器要求精确策略身份和静止条件，只在准入成功后使用准备、接管和释放协议。普通查询与非等待拒绝须按各接口契约区分。

### `xrtFutureCombineOwnershipAdapterV2`

Post-Clear physical retirement, with no eager input completion, mapper or
cancellation. Use Future V5, Watch V2 and Token V3 for the transitive graph.
Clear suppresses new completion/map work and keeps every strong slot.
Step first obtains a short exclusive freeze: an active/queued callback or
a busy freeze yields BUSY with no owning-edge changes. Stable registrations
are then detached; context and endpoint rights are dropped outside freeze.
All physical plan pins outlive every duty, including dispatch tails. Map
Data still needs independent semantic finalization/admission. This protocol
does not replace the old preparation contract or authorize skipping an
accepted language callback. Mandatory completion output is unchanged on
refusal; unknown/legacy mapped policies remain unadmitted.

公开声明与相关策略见 [future.h](../../include/xrt/future.h)。

```c
const xrtownershipadapterv1* xrtFutureCombineOwnershipAdapterV2(xrtownershipref Reference, const xfuturecombineownershipv1* const* pPolicies, size_t iPolicyCount, const xrtownershipfinishv1** ppCompletion);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `Reference` | 借用的物理对象与精确 Count/Trace 操作表身份；不增加普通拥有引用。 |
| `pPolicies` | 允许的精确策略指针数组，与相应的策略数量参数配对。 |
| `iPolicyCount` | 对应输入数组的有效元素数量。 |
| `ppCompletion` | 用于接收完成对象或任务组条目的输出指针。 |


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

空指针表示对象、精确策略或静止条件不满足；准入拒绝不等同于系统调用失败，不得对拒绝的对象继续执行接管协议。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/future/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtFutureOwnershipQuiescenceV1Get`

Same physical Future/Promise identity. Only native completion reservation
and cancellation dispatch defer admission; unknown payloads stay refused.

公开声明与相关策略见 [future.h](../../include/xrt/future.h)。

```c
const xrtownershipquiescencev1* xrtFutureOwnershipQuiescenceV1Get(void);
```

#### 参数

无参数。


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

返回库内常驻只读策略，调用本身不分配动态内存。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/future/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。

## 补充类型

### `xtlsdialownershipv1`

同一上下文覆盖拨号结果和连接事件。完成回调取得成功连接的引用。

```c
typedef struct xtlsdialownershipv1 {
	size_t size;
	xtlsstreamevents StreamEvents;
	xtlsdialproc Done;
	void (*Drop)(const void* pData);
	const xrtownershipops* Ops;
} xtlsdialownershipv1;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 描述符字节数 |
| `StreamEvents` | `xtlsstreamevents` | 新连接事件回调表 |
| `Done` | `xtlsdialproc` | 拨号完成回调 |
| `Drop` | `void (*)(const void* pData)` | 释放一个已接管的上下文引用 |
| `Ops` | `const xrtownershipops*` | 拥有图计数与遍历操作 |

### `xtlslistenerownershipv1`

监听器及其新连接共同使用的回调与上下文策略。

```c
typedef struct xtlslistenerownershipv1 {
	size_t size;
	xtlslistenerevents Events;
	xtlsstreamevents StreamEvents;
	void (*Drop)(const void* pData);
	const xrtownershipops* Ops;
} xtlslistenerownershipv1;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 描述符字节数 |
| `Events` | `xtlslistenerevents` | 事件回调表 |
| `StreamEvents` | `xtlsstreamevents` | 新连接事件回调表 |
| `Drop` | `void (*)(const void* pData)` | 释放一个已接管的上下文引用 |
| `Ops` | `const xrtownershipops*` | 拥有图计数与遍历操作 |

### `xtlsstreambindingv1`

事件上下文和策略组成的精确绑定。成功交换后调用方接管旧引用，组合工厂返回后再释放。

```c
typedef struct xtlsstreambindingv1 {
	ptr Data;
	const xtlsstreamownershipv1* Policy;
} xtlsstreambindingv1;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Data` | `ptr` | 事件上下文引用 |
| `Policy` | `const xtlsstreamownershipv1*` | 对应的常驻策略 |

### `xtlsstreamownershipv1`

描述 TLS 流事件上下文的真实拥有边。普通会话构造不会自动取得此策略。

```c
typedef struct xtlsstreamownershipv1 {
	size_t size;
	xtlsstreamevents Events;
	void (*Drop)(const void* pData);
	const xrtownershipops* Ops;
} xtlsstreamownershipv1;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 描述符字节数 |
| `Events` | `xtlsstreamevents` | 事件回调表 |
| `Drop` | `void (*)(const void* pData)` | 释放一个已接管的上下文引用 |
| `Ops` | `const xrtownershipops*` | 拥有图计数与遍历操作 |

### `xtlsstreamwriteproc`

所属 Worker 合并派发的写进度通知。收到通知后重新读取计数，不能据此判定对端已收到数据。

```c
typedef void (*xtlsstreamwriteproc)(xtlsstream* pStream, ptr pData);
```

### `xtlswriteprogress`

传输层写进度快照，包含握手和控制记录。计数单位为字节。

```c
typedef struct xtlswriteprogress {
	size_t Size;
	uint64 Produced;
	uint64 Completed;
} xtlswriteprogress;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Size` | `size_t` | 调用前填入结构体字节数 |
| `Produced` | `uint64` | 截至快照已计入的累计输出字节 |
| `Completed` | `uint64` | 原生传输已完成的累计字节 |

## TLS 异步连接与流的所有权

### `xrtTlsDialAsyncOwnedV1`

用 Future 接收异步 TLS 拨号结果。上下文必须覆盖借用的回调及配置。

```c
xfuture* xrtTlsDialAsyncOwnedV1(
    xnetengine* pEngine,
    xnetresolver* pResolver,
    cstr sHost,
    uint16 iPort,
    const xtlsclientconfig* pTls,
    const xtlsdialconfig* pConfig,
    ptr pData,
    const xtlsstreamownershipv1* pPolicy
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 有效引用 | 所属网络引擎 |
| `pResolver` | 输入 | 匹配引擎 | 主机名解析器 |
| `sHost` | 输入 | 有效主机名 | 最终连接目标 |
| `iPort` | 输入 | 16 位端口 | 地址的端口号 |
| `pTls` | 输入 | 与角色一致 | 握手配置及其回调上下文 |
| `pConfig` | 输入 | 匹配当前接口 | 连接或协议配置 |
| `pData` | 输入 | 一个拥有引用 | 回调及所借用配置的上下文 |
| `pPolicy` | 输入 | 有效且常驻 | 与上下文匹配的回调和所有权描述符 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 交付一个调用方引用并消费一个上下文引用 | — |
| `NULL` | 不消费上下文引用 | 见下文 |

#### 错误

提交错误检查 `xrtGetError()`。异步结果在 Future 终态读取，完成可先于提交返回。

#### 范例

[tls/dial_future](../../examples/tls/dial_future/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDialAsync(
	pEngine,
	pResolver,
	sHost,
	(uint16)iPort,
	&TlsConfig,
	&DialConfig,
	NULL,
	NULL
	);
```

### `xrtTlsDialFutureCancelPolicyV1Get`

取得TLS 拨号 Future使用的取消观察器策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xcancelwatchownershipv1* xrtTlsDialFutureCancelPolicyV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial_future](../../examples/tls/dial_future/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDialAsync(
	pEngine,
	pResolver,
	sHost,
	(uint16)iPort,
	&TlsConfig,
	&DialConfig,
	NULL,
	NULL
	);
```

### `xrtTlsDialFutureContextOwnershipAdapterV1`

在拥有图冻结期间检查TLS 拨号 Future 的上下文的原生身份和准入条件。对外部策略按常驻地址匹配。

```c
const xrtownershipadapterv1* xrtTlsDialFutureContextOwnershipAdapterV1(
    xrtownershipref Reference,
    const xtlsstreamownershipv1* const* pPolicies,
    size_t iPolicyCount,
    const xrtownershippreparationv1** ppPreparation
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Reference` | 输入 | 冻结期间稳定 | 待检查的原生拥有图引用 |
| `pPolicies` | 输入 | 与数量匹配 | 按地址精确匹配的已登记常驻策略数组 |
| `iPolicyCount` | 输入 | 元素数 | 传入的策略数量 |
| `ppPreparation` | 输出 | 独立可写 | 准入时接收准备协议，拒绝时保持原值 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用匹配的适配器，不增加引用 | — |
| `NULL` | 拒绝准入，不能据此清理节点 | 见下文 |

#### 错误

未识别的节点或不满足约束的状态均不能取得适配器。准入不代表已取得所有传递子节点的清理权。

#### 范例

[tls/dial_future](../../examples/tls/dial_future/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDialAsync(
	pEngine,
	pResolver,
	sHost,
	(uint16)iPort,
	&TlsConfig,
	&DialConfig,
	NULL,
	NULL
	);
```

### `xrtTlsDialFutureContextOwnershipQuiescenceV1Get`

取得TLS 拨号 Future 的上下文使用的静止状态检查协议。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xrtownershipquiescencev1* xrtTlsDialFutureContextOwnershipQuiescenceV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial_future](../../examples/tls/dial_future/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDialAsync(
	pEngine,
	pResolver,
	sHost,
	(uint16)iPort,
	&TlsConfig,
	&DialConfig,
	NULL,
	NULL
	);
```

### `xrtTlsDialFutureDialPolicyV1Get`

取得TLS 拨号 Future使用的拨号回调策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xtlsdialownershipv1* xrtTlsDialFutureDialPolicyV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial_future](../../examples/tls/dial_future/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDialAsync(
	pEngine,
	pResolver,
	sHost,
	(uint16)iPort,
	&TlsConfig,
	&DialConfig,
	NULL,
	NULL
	);
```

### `xrtTlsDialFutureDialPushPolicyV1Get`

取得TLS 拨号 Future使用的推送模式拨号策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xtlsdialownershipv1* xrtTlsDialFutureDialPushPolicyV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial_future](../../examples/tls/dial_future/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDialAsync(
	pEngine,
	pResolver,
	sHost,
	(uint16)iPort,
	&TlsConfig,
	&DialConfig,
	NULL,
	NULL
	);
```

### `xrtTlsDialFutureOwnershipAdapterV1`

在拥有图冻结期间检查TLS 拨号 Future的原生身份和准入条件。对外部策略按常驻地址匹配。

```c
const xrtownershipadapterv1* xrtTlsDialFutureOwnershipAdapterV1(
    xrtownershipref Reference,
    const xrtownershippreparationv1** ppPreparation
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Reference` | 输入 | 冻结期间稳定 | 待检查的原生拥有图引用 |
| `ppPreparation` | 输出 | 独立可写 | 准入时接收准备协议，拒绝时保持原值 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用匹配的适配器，不增加引用 | — |
| `NULL` | 拒绝准入，不能据此清理节点 | 见下文 |

#### 错误

未识别的节点或不满足约束的状态均不能取得适配器。准入不代表已取得所有传递子节点的清理权。

#### 范例

[tls/dial_future](../../examples/tls/dial_future/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDialAsync(
	pEngine,
	pResolver,
	sHost,
	(uint16)iPort,
	&TlsConfig,
	&DialConfig,
	NULL,
	NULL
	);
```

### `xrtTlsDialFutureOwnershipQuiescenceV1Get`

取得TLS 拨号 Future使用的静止状态检查协议。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xrtownershipquiescencev1* xrtTlsDialFutureOwnershipQuiescenceV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial_future](../../examples/tls/dial_future/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDialAsync(
	pEngine,
	pResolver,
	sHost,
	(uint16)iPort,
	&TlsConfig,
	&DialConfig,
	NULL,
	NULL
	);
```

### `xrtTlsDialFuturePayloadPolicyV1Get`

取得TLS 拨号 Future使用的结果载荷策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xfuturepayloadownershipv1* xrtTlsDialFuturePayloadPolicyV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial_future](../../examples/tls/dial_future/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDialAsync(
	pEngine,
	pResolver,
	sHost,
	(uint16)iPort,
	&TlsConfig,
	&DialConfig,
	NULL,
	NULL
	);
```

### `xrtTlsDialFutureProducerPolicyV1Get`

取得TLS 拨号 Future使用的生产者上下文策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xfutureproducerownershipv1* xrtTlsDialFutureProducerPolicyV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial_future](../../examples/tls/dial_future/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDialAsync(
	pEngine,
	pResolver,
	sHost,
	(uint16)iPort,
	&TlsConfig,
	&DialConfig,
	NULL,
	NULL
	);
```

### `xrtTlsDialOwnedV1`

解析目标并竞争 TCP 地址，在连接所属 Worker 上安装 TLS 上下文。上下文必须覆盖借用的回调及配置。

```c
xtlsdial* xrtTlsDialOwnedV1(
    xnetengine* pEngine,
    xnetresolver* pResolver,
    cstr sHost,
    uint16 iPort,
    const xtlsclientconfig* pTls,
    const xtlsdialconfig* pConfig,
    ptr pData,
    const xtlsdialownershipv1* pPolicy
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 有效引用 | 所属网络引擎 |
| `pResolver` | 输入 | 匹配引擎 | 主机名解析器 |
| `sHost` | 输入 | 有效主机名 | 最终连接目标 |
| `iPort` | 输入 | 16 位端口 | 地址的端口号 |
| `pTls` | 输入 | 与角色一致 | 握手配置及其回调上下文 |
| `pConfig` | 输入 | 匹配当前接口 | 连接或协议配置 |
| `pData` | 输入 | 一个拥有引用 | 回调及所借用配置的上下文 |
| `pPolicy` | 输入 | 有效且常驻 | 与上下文匹配的回调和所有权描述符 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 交付一个调用方引用并消费一个上下文引用 | — |
| `NULL` | 不消费上下文引用 | 见下文 |

#### 错误

提交错误检查 `xrtGetError()`。后续事件由登记的回调报告。

#### 范例

[tls/dial](../../examples/tls/dial/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDial(pEngine, pResolver, sHost, (uint16)iPort,
	&TlsConfig, &DialConfig, &Events, &Example,
	exampleTlsDialDone, &Example);
```

### `xrtTlsDialOwnership`

取得TLS 拨号在拥有图中的借用引用，不改变原对象引用计数。

```c
xrtownershipref xrtTlsDialOwnership(const xtlsdial* pDial);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pDial` | 输入 | 有效引用 | 拨号对象 |

#### 返回值

按值返回对象和操作表。调用方必须保持原对象存活，缺少操作表的引用不能作为可遍历节点。

#### 范例

[tls/dial](../../examples/tls/dial/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDial(pEngine, pResolver, sHost, (uint16)iPort,
	&TlsConfig, &DialConfig, &Events, &Example,
	exampleTlsDialDone, &Example);
```

### `xrtTlsDialOwnershipAdapterV1`

在拥有图冻结期间检查TLS 拨号的原生身份和准入条件。对外部策略按常驻地址匹配。

```c
const xrtownershipadapterv1* xrtTlsDialOwnershipAdapterV1(
    xrtownershipref Reference,
    const xtlsdialownershipv1* const* pPolicies,
    size_t iPolicyCount,
    const xrtownershippreparationv1** ppPreparation
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Reference` | 输入 | 冻结期间稳定 | 待检查的原生拥有图引用 |
| `pPolicies` | 输入 | 与数量匹配 | 按地址精确匹配的已登记常驻策略数组 |
| `iPolicyCount` | 输入 | 元素数 | 传入的策略数量 |
| `ppPreparation` | 输出 | 独立可写 | 准入时接收准备协议，拒绝时保持原值 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用匹配的适配器，不增加引用 | — |
| `NULL` | 拒绝准入，不能据此清理节点 | 见下文 |

#### 错误

未识别的节点或不满足约束的状态均不能取得适配器。准入不代表已取得所有传递子节点的清理权。

#### 范例

[tls/dial](../../examples/tls/dial/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDial(pEngine, pResolver, sHost, (uint16)iPort,
	&TlsConfig, &DialConfig, &Events, &Example,
	exampleTlsDialDone, &Example);
```

### `xrtTlsDialOwnershipQuiescenceV1Get`

取得TLS 拨号使用的静止状态检查协议。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xrtownershipquiescencev1* xrtTlsDialOwnershipQuiescenceV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial](../../examples/tls/dial/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDial(pEngine, pResolver, sHost, (uint16)iPort,
	&TlsConfig, &DialConfig, &Events, &Example,
	exampleTlsDialDone, &Example);
```

### `xrtTlsDialProxyAsyncOwnedV1`

用 Future 接收代理隧道上的 TLS 拨号结果。上下文必须覆盖借用的回调及配置。

```c
xfuture* xrtTlsDialProxyAsyncOwnedV1(
    xnetengine* pEngine,
    xnetresolver* pResolver,
    const xnetproxy* pProxy,
    cstr sHost,
    uint16 iPort,
    const xtlsclientconfig* pTls,
    const xtlsdialconfig* pConfig,
    ptr pData,
    const xtlsstreamownershipv1* pPolicy
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 有效引用 | 所属网络引擎 |
| `pResolver` | 输入 | 匹配引擎 | 主机名解析器 |
| `pProxy` | 输入 | 有效配置 | 目标之前的代理服务器 |
| `sHost` | 输入 | 有效主机名 | 最终连接目标 |
| `iPort` | 输入 | 16 位端口 | 地址的端口号 |
| `pTls` | 输入 | 与角色一致 | 握手配置及其回调上下文 |
| `pConfig` | 输入 | 匹配当前接口 | 连接或协议配置 |
| `pData` | 输入 | 一个拥有引用 | 回调及所借用配置的上下文 |
| `pPolicy` | 输入 | 有效且常驻 | 与上下文匹配的回调和所有权描述符 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 交付一个调用方引用并消费一个上下文引用 | — |
| `NULL` | 不消费上下文引用 | 见下文 |

#### 错误

提交错误检查 `xrtGetError()`。异步结果在 Future 终态读取，完成可先于提交返回。

#### 范例

[tls/dial_future](../../examples/tls/dial_future/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDialAsync(
	pEngine,
	pResolver,
	sHost,
	(uint16)iPort,
	&TlsConfig,
	&DialConfig,
	NULL,
	NULL
	);
```

### `xrtTlsDialProxyOwnedV1`

通过代理建立目标连接并握手。上下文必须覆盖借用的回调及配置。

```c
xtlsdial* xrtTlsDialProxyOwnedV1(
    xnetengine* pEngine,
    xnetresolver* pResolver,
    const xnetproxy* pProxy,
    cstr sHost,
    uint16 iPort,
    const xtlsclientconfig* pTls,
    const xtlsdialconfig* pConfig,
    ptr pData,
    const xtlsdialownershipv1* pPolicy
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 有效引用 | 所属网络引擎 |
| `pResolver` | 输入 | 匹配引擎 | 主机名解析器 |
| `pProxy` | 输入 | 有效配置 | 目标之前的代理服务器 |
| `sHost` | 输入 | 有效主机名 | 最终连接目标 |
| `iPort` | 输入 | 16 位端口 | 地址的端口号 |
| `pTls` | 输入 | 与角色一致 | 握手配置及其回调上下文 |
| `pConfig` | 输入 | 匹配当前接口 | 连接或协议配置 |
| `pData` | 输入 | 一个拥有引用 | 回调及所借用配置的上下文 |
| `pPolicy` | 输入 | 有效且常驻 | 与上下文匹配的回调和所有权描述符 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 交付一个调用方引用并消费一个上下文引用 | — |
| `NULL` | 不消费上下文引用 | 见下文 |

#### 错误

提交错误检查 `xrtGetError()`。后续事件由登记的回调报告。

#### 范例

[tls/dial](../../examples/tls/dial/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDial(pEngine, pResolver, sHost, (uint16)iPort,
	&TlsConfig, &DialConfig, &Events, &Example,
	exampleTlsDialDone, &Example);
```

### `xrtTlsDialProxyTransportOwnershipV1Get`

取得TLS 拨号使用的代理传输上下文策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xnetproxydialownershipv1* xrtTlsDialProxyTransportOwnershipV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial](../../examples/tls/dial/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDial(pEngine, pResolver, sHost, (uint16)iPort,
	&TlsConfig, &DialConfig, &Events, &Example,
	exampleTlsDialDone, &Example);
```

### `xrtTlsDialRuntimeOwnershipV1Get`

取得TLS 拨号使用的运行时登记策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xnetruntimeownershipv1* xrtTlsDialRuntimeOwnershipV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial](../../examples/tls/dial/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDial(pEngine, pResolver, sHost, (uint16)iPort,
	&TlsConfig, &DialConfig, &Events, &Example,
	exampleTlsDialDone, &Example);
```

### `xrtTlsDialStreamOwnershipV1Get`

取得TLS 拨号使用的新建流的事件策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xtlsstreamownershipv1* xrtTlsDialStreamOwnershipV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial](../../examples/tls/dial/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDial(pEngine, pResolver, sHost, (uint16)iPort,
	&TlsConfig, &DialConfig, &Events, &Example,
	exampleTlsDialDone, &Example);
```

### `xrtTlsDialStreamPushOwnershipV1Get`

取得TLS 拨号使用的推送模式的流事件策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xtlsstreamownershipv1* xrtTlsDialStreamPushOwnershipV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial](../../examples/tls/dial/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDial(pEngine, pResolver, sHost, (uint16)iPort,
	&TlsConfig, &DialConfig, &Events, &Example,
	exampleTlsDialDone, &Example);
```

### `xrtTlsDialTimerOwnershipV1Get`

取得TLS 拨号使用的计时器上下文策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xnettimerownershipv1* xrtTlsDialTimerOwnershipV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial](../../examples/tls/dial/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDial(pEngine, pResolver, sHost, (uint16)iPort,
	&TlsConfig, &DialConfig, &Events, &Example,
	exampleTlsDialDone, &Example);
```

### `xrtTlsDialTransportOwnershipV1Get`

取得TLS 拨号使用的底层传输回调策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xnetdialownershipv1* xrtTlsDialTransportOwnershipV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/dial](../../examples/tls/dial/main.c) · 拨号提交位置，拥有型接口还需登记上下文策略。

```c
xrtTlsDial(pEngine, pResolver, sHost, (uint16)iPort,
	&TlsConfig, &DialConfig, &Events, &Example,
	exampleTlsDialDone, &Example);
```

### `xrtTlsListenerFutureCancelPolicyV1Get`

取得TLS 监听 Future使用的取消观察器策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xcancelwatchownershipv1* xrtTlsListenerFutureCancelPolicyV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerFutureOwnershipAdapterV1`

在拥有图冻结期间检查TLS 监听 Future的原生身份和准入条件。对外部策略按常驻地址匹配。

```c
const xrtownershipadapterv1* xrtTlsListenerFutureOwnershipAdapterV1(
    xrtownershipref Reference,
    const xrtownershippreparationv1** ppPreparation
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Reference` | 输入 | 冻结期间稳定 | 待检查的原生拥有图引用 |
| `ppPreparation` | 输出 | 独立可写 | 准入时接收准备协议，拒绝时保持原值 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用匹配的适配器，不增加引用 | — |
| `NULL` | 拒绝准入，不能据此清理节点 | 见下文 |

#### 错误

未识别的节点或不满足约束的状态均不能取得适配器。准入不代表已取得所有传递子节点的清理权。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerFutureOwnershipQuiescenceV1Get`

取得TLS 监听 Future使用的静止状态检查协议。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xrtownershipquiescencev1* xrtTlsListenerFutureOwnershipQuiescenceV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerFutureProducerPolicyV1Get`

取得TLS 监听 Future使用的生产者上下文策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xfutureproducerownershipv1* xrtTlsListenerFutureProducerPolicyV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerFutureStreamPayloadPolicyV1Get`

取得TLS 监听 Future使用的结果流引用策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xfuturepayloadownershipv1* xrtTlsListenerFutureStreamPayloadPolicyV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerOwnership`

取得TLS 监听器在拥有图中的借用引用，不改变原对象引用计数。

```c
xrtownershipref xrtTlsListenerOwnership(const xtlslistener* pListener);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pListener` | 输入 | 有效引用 | 监听器对象 |

#### 返回值

按值返回对象和操作表。调用方必须保持原对象存活，缺少操作表的引用不能作为可遍历节点。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerOwnershipAdapterV1`

在拥有图冻结期间检查TLS 监听器的原生身份和准入条件。对外部策略按常驻地址匹配。

```c
const xrtownershipadapterv1* xrtTlsListenerOwnershipAdapterV1(
    xrtownershipref Reference,
    const xtlslistenerownershipv1* const* pPolicies,
    size_t iPolicyCount,
    const xrtownershippreparationv1** ppPreparation
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Reference` | 输入 | 冻结期间稳定 | 待检查的原生拥有图引用 |
| `pPolicies` | 输入 | 与数量匹配 | 按地址精确匹配的已登记常驻策略数组 |
| `iPolicyCount` | 输入 | 元素数 | 传入的策略数量 |
| `ppPreparation` | 输出 | 独立可写 | 准入时接收准备协议，拒绝时保持原值 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用匹配的适配器，不增加引用 | — |
| `NULL` | 拒绝准入，不能据此清理节点 | 见下文 |

#### 错误

未识别的节点或不满足约束的状态均不能取得适配器。准入不代表已取得所有传递子节点的清理权。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerOwnershipQuiescenceV1Get`

取得TLS 监听器使用的静止状态检查协议。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xrtownershipquiescencev1* xrtTlsListenerOwnershipQuiescenceV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerRuntimeOwnershipV1Get`

取得TLS 监听器使用的运行时登记策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xnetruntimeownershipv1* xrtTlsListenerRuntimeOwnershipV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerStartOwnedV1`

绑定监听地址并开始异步接入。上下文必须覆盖借用的回调及配置。

```c
xtlslistener* xrtTlsListenerStartOwnedV1(
    xnetengine* pEngine,
    const xtlslistenerconfig* pConfig,
    ptr pData,
    const xtlslistenerownershipv1* pPolicy
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 有效引用 | 所属网络引擎 |
| `pConfig` | 输入 | 匹配当前接口 | 连接或协议配置 |
| `pData` | 输入 | 一个拥有引用 | 回调及所借用配置的上下文 |
| `pPolicy` | 输入 | 有效且常驻 | 与上下文匹配的回调和所有权描述符 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 交付一个调用方引用并消费一个上下文引用 | — |
| `NULL` | 不消费上下文引用 | 见下文 |

#### 错误

提交错误检查 `xrtGetError()`。后续事件由登记的回调报告。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerStreamOwnershipV1Get`

取得TLS 监听器使用的新建流的事件策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xtlsstreamownershipv1* xrtTlsListenerStreamOwnershipV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerStreamPushOwnershipV1Get`

取得TLS 监听器使用的推送模式的流事件策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xtlsstreamownershipv1* xrtTlsListenerStreamPushOwnershipV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerStreamRecordOwnershipAdapterV1`

在拥有图冻结期间检查TLS 接入流记录的原生身份和准入条件。对外部策略按常驻地址匹配。

```c
const xrtownershipadapterv1* xrtTlsListenerStreamRecordOwnershipAdapterV1(
    xrtownershipref Reference,
    const xrtownershippreparationv1** ppPreparation
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Reference` | 输入 | 冻结期间稳定 | 待检查的原生拥有图引用 |
| `ppPreparation` | 输出 | 独立可写 | 准入时接收准备协议，拒绝时保持原值 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用匹配的适配器，不增加引用 | — |
| `NULL` | 拒绝准入，不能据此清理节点 | 见下文 |

#### 错误

未识别的节点或不满足约束的状态均不能取得适配器。准入不代表已取得所有传递子节点的清理权。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerStreamRecordOwnershipQuiescenceV1Get`

取得TLS 接入流记录使用的静止状态检查协议。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xrtownershipquiescencev1* xrtTlsListenerStreamRecordOwnershipQuiescenceV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsListenerTransportOwnershipV1Get`

取得TLS 监听器使用的底层传输回调策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xnetlistenereventsownershipv1* xrtTlsListenerTransportOwnershipV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/listener_tour](../../examples/tls/listener_tour/main.c) · 监听器启动与回调安装位置。

```c
xrtTlsListenerStart(pEngine, &ListenerConfig, NULL,
	NULL, &EngineConfig);
```

### `xrtTlsStreamAcceptOwnedV1`

在 TCP 接入回调内接管连接并建立服务端 TLS 会话，直接把返回值交给接入回调。

```c
bool xrtTlsStreamAcceptOwnedV1(
    xnetstream* pTransport,
    const xtlsserverconfig* pTls,
    const xtlsstreamconfig* pConfig,
    ptr pData,
    const xtlsstreamownershipv1* pPolicy,
    xtlsstream** ppStream
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pTransport` | 输入 | 所属 Worker 独占 | 要接管的底层流 |
| `pTls` | 输入 | 与角色一致 | 握手配置及其回调上下文 |
| `pConfig` | 输入 | 匹配当前接口 | 连接或协议配置 |
| `pData` | 输入 | 一个拥有引用 | 回调及所借用配置的上下文 |
| `pPolicy` | 输入 | 有效且常驻 | 与上下文匹配的回调和所有权描述符 |
| `ppStream` | 输出 | 独立可写 | 成功时接收 TLS 流引用 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 交付流并消费一个上下文引用 | — |
| `false` | 不消费上下文引用，输出槽为空 | 见下文 |

#### 错误

检查策略、底层传输状态及会话配置。失败原因由 `xrtGetError()` 提供。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 流的接入和生命周期，策略仅适用于显式拥有型上下文。

```c
xrtTlsStreamAccept(S,&ServerConfig,NULL,&Events,NULL,&TLS)
```

### `xrtTlsStreamAttachOwnedV1`

把独占访问的已有会话及 TCP 流接入 TLS。

```c
bool xrtTlsStreamAttachOwnedV1(
    xnetstream* pTransport,
    xtlssession* pSession,
    const xtlsstreamconfig* pConfig,
    ptr pData,
    const xtlsstreamownershipv1* pPolicy,
    xtlsstream** ppStream
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pTransport` | 输入 | 所属 Worker 独占 | 要接管的底层流 |
| `pSession` | 输入 | 有效引用 | TLS 会话 |
| `pConfig` | 输入 | 匹配当前接口 | 连接或协议配置 |
| `pData` | 输入 | 一个拥有引用 | 回调及所借用配置的上下文 |
| `pPolicy` | 输入 | 有效且常驻 | 与上下文匹配的回调和所有权描述符 |
| `ppStream` | 输出 | 独立可写 | 成功时接收 TLS 流引用 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 交付流并消费一个上下文引用 | — |
| `false` | 不消费上下文引用，输出槽为空 | 见下文 |

#### 错误

检查策略、底层传输状态及会话配置。失败原因由 `xrtGetError()` 提供。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 流的接入和生命周期，策略仅适用于显式拥有型上下文。

```c
xrtTlsStreamAccept(S,&ServerConfig,NULL,&Events,NULL,&TLS)
```

### `xrtTlsStreamBindEventsOwnedV1`

在所属 Worker 上为已打开且空闲的流一次性接管额外事件上下文，保留原会话配置。

```c
bool xrtTlsStreamBindEventsOwnedV1(
    xtlsstream* pStream,
    ptr pData,
    const xtlsstreamownershipv1* pPolicy
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 稳定引用 | 本次操作的流对象 |
| `pData` | 输入 | 一个拥有引用 | 回调及所借用配置的上下文 |
| `pPolicy` | 输入 | 有效且常驻 | 与上下文匹配的回调和所有权描述符 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 消费一个额外上下文引用 | — |
| `false` | 未消费新引用 | 见下文 |

#### 错误

已有绑定、回调未退出或读取未结束时拒绝。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 流的接入和生命周期，策略仅适用于显式拥有型上下文。

```c
xrtTlsStreamAccept(S,&ServerConfig,NULL,&Events,NULL,&TLS)
```

### `xrtTlsStreamClientOwnedV1`

在现有 TCP 流上建立客户端 TLS 会话。

```c
bool xrtTlsStreamClientOwnedV1(
    xnetstream* pTransport,
    const xtlsclientconfig* pTls,
    const xtlsstreamconfig* pConfig,
    ptr pData,
    const xtlsstreamownershipv1* pPolicy,
    xtlsstream** ppStream
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pTransport` | 输入 | 所属 Worker 独占 | 要接管的底层流 |
| `pTls` | 输入 | 与角色一致 | 握手配置及其回调上下文 |
| `pConfig` | 输入 | 匹配当前接口 | 连接或协议配置 |
| `pData` | 输入 | 一个拥有引用 | 回调及所借用配置的上下文 |
| `pPolicy` | 输入 | 有效且常驻 | 与上下文匹配的回调和所有权描述符 |
| `ppStream` | 输出 | 独立可写 | 成功时接收 TLS 流引用 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 交付流并消费一个上下文引用 | — |
| `false` | 不消费上下文引用，输出槽为空 | 见下文 |

#### 错误

检查策略、底层传输状态及会话配置。失败原因由 `xrtGetError()` 提供。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 流的接入和生命周期，策略仅适用于显式拥有型上下文。

```c
xrtTlsStreamAccept(S,&ServerConfig,NULL,&Events,NULL,&TLS)
```

### `xrtTlsStreamConnectOwnedV1`

按数字地址启动 TCP 连接及 TLS 握手。上下文必须覆盖借用的回调及配置。

```c
xtlsstream* xrtTlsStreamConnectOwnedV1(
    xnetengine* pEngine,
    const xnetaddr* pRemote,
    uint64 iAffinity,
    const xnetstreamconfig* pTransport,
    const xtlsclientconfig* pTls,
    const xtlsstreamconfig* pConfig,
    ptr pData,
    const xtlsstreamownershipv1* pPolicy
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 有效引用 | 所属网络引擎 |
| `pRemote` | 输入 | 非空 | 数字地址和端口 |
| `iAffinity` | 输入 | 引擎亲和键 | 用于选择工作线程 |
| `pTransport` | 输入 | 连接配置 | 底层 TCP 的连接参数 |
| `pTls` | 输入 | 与角色一致 | 握手配置及其回调上下文 |
| `pConfig` | 输入 | 匹配当前接口 | 连接或协议配置 |
| `pData` | 输入 | 一个拥有引用 | 回调及所借用配置的上下文 |
| `pPolicy` | 输入 | 有效且常驻 | 与上下文匹配的回调和所有权描述符 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 交付一个调用方引用并消费一个上下文引用 | — |
| `NULL` | 不消费上下文引用 | 见下文 |

#### 错误

提交错误检查 `xrtGetError()`。后续事件由登记的回调报告。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 流的接入和生命周期，策略仅适用于显式拥有型上下文。

```c
xrtTlsStreamAccept(S,&ServerConfig,NULL,&Events,NULL,&TLS)
```

### `xrtTlsStreamExchangeEventsOwnedV1`

在空闲的打开流上精确匹配并交换额外事件绑定，不重放输入。

```c
bool xrtTlsStreamExchangeEventsOwnedV1(
    xtlsstream* pStream,
    const xtlsstreambindingv1* pExpected,
    ptr pNewData,
    const xtlsstreamownershipv1* pPolicy,
    xtlsstreambindingv1* pPrevious
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 稳定引用 | 本次操作的流对象 |
| `pExpected` | 输入 | 精确匹配 | 当前额外事件绑定 |
| `pNewData` | 输入 | 一个拥有引用 | 新事件上下文 |
| `pPolicy` | 输入 | 有效且常驻 | 与上下文匹配的回调和所有权描述符 |
| `pPrevious` | 输出 | 独立且不重叠 | 成功时接管原事件上下文引用 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 接管新引用并交还旧引用，组合接管结束后再释放旧引用 | — |
| `false` | 绑定和输出不变，不消费新引用 | 见下文 |

#### 错误

当前绑定不匹配、存在未完成读写或输出与输入重叠时拒绝。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 流的接入和生命周期，策略仅适用于显式拥有型上下文。

```c
xrtTlsStreamAccept(S,&ServerConfig,NULL,&Events,NULL,&TLS)
```

### `xrtTlsStreamFlush`

在所属 Worker 上向 TCP 提交已排队的握手或控制密文，不写入应用数据。

```c
xtlsresult xrtTlsStreamFlush(xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 稳定引用 | 本次操作的流对象 |

#### 返回值

| 返回 | 含义 |
|---|---|
| `XTLS_OK` | 队列为空或 TCP 已接受，未保证对端收到 |
| `XTLS_AGAIN` | 密文仍排队，等待传输驱动重试，勿重复产生密文 |
| `XTLS_CLOSED` | 流已关闭 |
| `XTLS_ERROR` | 检查状态和调用线程 |

#### 错误

流的拥有权已被认领时拒绝新的提交。

#### 范例

[websocket/tls_ticket](../../examples/websocket/tls_ticket/main.c) · 刷新握手控制记录。

```c
xrtTlsStreamFlush(T)
```

### `xrtTlsStreamFutureBytesPayloadPolicyV1Get`

取得TLS 流 Future使用的字节结果的释放与遍历策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xfuturepayloadownershipv1* xrtTlsStreamFutureBytesPayloadPolicyV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/stream_future](../../examples/tls/stream_future/main.c) · 异步提交和结果观察的边界。

```c
xrtTlsStreamSendAsync(
	pStream,
	pData,
	iSize
	)
```

### `xrtTlsStreamFutureCancelPolicyV1Get`

取得TLS 流 Future使用的取消观察器策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xcancelwatchownershipv1* xrtTlsStreamFutureCancelPolicyV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/stream_future](../../examples/tls/stream_future/main.c) · 异步提交和结果观察的边界。

```c
xrtTlsStreamSendAsync(
	pStream,
	pData,
	iSize
	)
```

### `xrtTlsStreamFutureOwnershipAdapterV1`

在拥有图冻结期间检查TLS 流 Future的原生身份和准入条件。对外部策略按常驻地址匹配。

```c
const xrtownershipadapterv1* xrtTlsStreamFutureOwnershipAdapterV1(
    xrtownershipref Reference,
    const xrtownershippreparationv1** ppPreparation
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Reference` | 输入 | 冻结期间稳定 | 待检查的原生拥有图引用 |
| `ppPreparation` | 输出 | 独立可写 | 准入时接收准备协议，拒绝时保持原值 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用匹配的适配器，不增加引用 | — |
| `NULL` | 拒绝准入，不能据此清理节点 | 见下文 |

#### 错误

未识别的节点或不满足约束的状态均不能取得适配器。准入不代表已取得所有传递子节点的清理权。

#### 范例

[tls/stream_future](../../examples/tls/stream_future/main.c) · 异步提交和结果观察的边界。

```c
xrtTlsStreamSendAsync(
	pStream,
	pData,
	iSize
	)
```

### `xrtTlsStreamFutureOwnershipQuiescenceV1Get`

取得TLS 流 Future使用的静止状态检查协议。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xrtownershipquiescencev1* xrtTlsStreamFutureOwnershipQuiescenceV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/stream_future](../../examples/tls/stream_future/main.c) · 异步提交和结果观察的边界。

```c
xrtTlsStreamSendAsync(
	pStream,
	pData,
	iSize
	)
```

### `xrtTlsStreamFutureProducerPolicyV1Get`

取得TLS 流 Future使用的生产者上下文策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xfutureproducerownershipv1* xrtTlsStreamFutureProducerPolicyV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/stream_future](../../examples/tls/stream_future/main.c) · 异步提交和结果观察的边界。

```c
xrtTlsStreamSendAsync(
	pStream,
	pData,
	iSize
	)
```

### `xrtTlsStreamOwnership`

取得TLS 流在拥有图中的借用引用，不改变原对象引用计数。

```c
xrtownershipref xrtTlsStreamOwnership(const xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 稳定引用 | 本次操作的流对象 |

#### 返回值

按值返回对象和操作表。调用方必须保持原对象存活，缺少操作表的引用不能作为可遍历节点。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 流的接入和生命周期，策略仅适用于显式拥有型上下文。

```c
xrtTlsStreamAccept(S,&ServerConfig,NULL,&Events,NULL,&TLS)
```

### `xrtTlsStreamOwnershipAdapterV1`

在拥有图冻结期间检查TLS 流的原生身份和准入条件。对外部策略按常驻地址匹配。

```c
const xrtownershipadapterv1* xrtTlsStreamOwnershipAdapterV1(
    xrtownershipref Reference,
    const xtlsstreamownershipv1* const* pPolicies,
    size_t iPolicyCount,
    const xrtownershippreparationv1** ppPreparation
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Reference` | 输入 | 冻结期间稳定 | 待检查的原生拥有图引用 |
| `pPolicies` | 输入 | 与数量匹配 | 按地址精确匹配的已登记常驻策略数组 |
| `iPolicyCount` | 输入 | 元素数 | 传入的策略数量 |
| `ppPreparation` | 输出 | 独立可写 | 准入时接收准备协议，拒绝时保持原值 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用匹配的适配器，不增加引用 | — |
| `NULL` | 拒绝准入，不能据此清理节点 | 见下文 |

#### 错误

未识别的节点或不满足约束的状态均不能取得适配器。准入不代表已取得所有传递子节点的清理权。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 流的接入和生命周期，策略仅适用于显式拥有型上下文。

```c
xrtTlsStreamAccept(S,&ServerConfig,NULL,&Events,NULL,&TLS)
```

### `xrtTlsStreamOwnershipQuiescenceV1Get`

取得TLS 流使用的静止状态检查协议。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xrtownershipquiescencev1* xrtTlsStreamOwnershipQuiescenceV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 流的接入和生命周期，策略仅适用于显式拥有型上下文。

```c
xrtTlsStreamAccept(S,&ServerConfig,NULL,&Events,NULL,&TLS)
```

### `xrtTlsStreamPollRetired`

非阻塞检查回调与底层引用是否已退役，可在工作线程调用。保持调用方唯一引用稳定，检查本身不关闭或释放流。

```c
xwaitresult xrtTlsStreamPollRetired(xtlsstream* pStream);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 稳定引用 | 本次操作的流对象 |

#### 返回值

| 返回 | 含义 |
|---|---|
| `XWAIT_OK` | 已退役 |
| `XWAIT_TIMEOUT` | 尚未退役，保留引用 |
| `XWAIT_ERROR` | 参数或调用环境无效，读取线程错误 |

#### 错误

正常超时无需清空错误槽。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 等待型退役检查，在所属 Worker 上改用轮询。

```c
xrtTlsStreamWaitRetired(Client,5000)
```

### `xrtTlsStreamRuntimeOwnershipV1Get`

取得TLS 流使用的运行时登记策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xnetruntimeownershipv1* xrtTlsStreamRuntimeOwnershipV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 流的接入和生命周期，策略仅适用于显式拥有型上下文。

```c
xrtTlsStreamAccept(S,&ServerConfig,NULL,&Events,NULL,&TLS)
```

### `xrtTlsStreamSetWriteProgress`

在 TCP 打开后由所属 Worker 启用累计计数。替换或移除通知不会重置计数，也不补发历史进度。

```c
bool xrtTlsStreamSetWriteProgress(xtlsstream* pStream, xtlsstreamwriteproc pProgress);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 稳定引用 | 本次操作的流对象 |
| `pProgress` | 输入 | 可空 | 进度通知，空指针启用轮询 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 启用写进度观测 | — |
| `false` | 未成功登记 | 见下文 |

#### 错误

连接状态或调用线程不符时拒绝。观察器移除后才可进行拥有图准入。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 流的接入和生命周期，策略仅适用于显式拥有型上下文。

```c
xrtTlsStreamAccept(S,&ServerConfig,NULL,&Events,NULL,&TLS)
```

### `xrtTlsStreamTransportOwnershipV1Get`

取得TLS 流使用的底层传输回调策略。以描述符地址识别原生策略，勿复制后替代原指针。

```c
const xnetstreameventsownershipv1* xrtTlsStreamTransportOwnershipV1Get(void);
```

#### 参数

无。

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `非空` | 借用只读常驻描述符，调用方无需释放 | — |
| `NULL` | 此接口无空返回路径 | 无失败路径 |

#### 错误

纯查询，不创建实例、执行回调或取得对象引用。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 流的接入和生命周期，策略仅适用于显式拥有型上下文。

```c
xrtTlsStreamAccept(S,&ServerConfig,NULL,&Events,NULL,&TLS)
```

### `xrtTlsStreamWaitRetired`

使用同一个单调时限等待实际退役，禁止从同一引擎的工作线程调用。保持调用方唯一引用稳定，检查本身不关闭或释放流。

```c
xwaitresult xrtTlsStreamWaitRetired(xtlsstream* pStream, int64 Timeout);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 稳定引用 | 本次操作的流对象 |
| `Timeout` | 输入 | 毫秒，最小为 -1 | 负一无限等待，零仅检查当前状态 |

#### 返回值

| 返回 | 含义 |
|---|---|
| `XWAIT_OK` | 已退役 |
| `XWAIT_TIMEOUT` | 尚未退役，保留引用 |
| `XWAIT_ERROR` | 参数或调用环境无效，读取线程错误 |

#### 错误

正常超时无需清空错误槽。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 等待底层传输退役。

```c
xrtTlsStreamWaitRetired(Client,5000)
```

### `xrtTlsStreamWriteProgress`

读取密文队列和 TCP 输出的累计进度。异步明文要先等写入成功才能计入。

```c
bool xrtTlsStreamWriteProgress(xtlsstream* pStream, xtlswriteprogress* pProgress);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStream` | 输入 | 稳定引用 | 本次操作的流对象 |
| `pProgress` | 输入输出 | Size 必须匹配 | 接收密文写进度 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 写入当前快照 | — |
| `false` | 输出字节全部不变 | 见下文 |

#### 错误

未启用、结构大小不符、线程不符或计数溢出时失败。关闭后原快照不可用于确认成功。

#### 范例

[tls/stream_retire](../../examples/tls/stream_retire/main.c) · 流的接入和生命周期，策略仅适用于显式拥有型上下文。

```c
xrtTlsStreamAccept(S,&ServerConfig,NULL,&Events,NULL,&TLS)
```
