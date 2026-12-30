# Channel

Channel 是建立在线程同步原语之上的指针消息通道。它覆盖精确容量的有缓冲
MPMC 通信和容量为零的同步 rendezvous；无锁 SPSC、MPSC、MPMC 队列仍由
`queue.h` 独立提供。

## 无阻塞原生订阅

选择 `XRT_MODULE_CHANNEL_SUBSCRIBE`，使用 `channel_subscribe.h`。它复用
同步 select 的同一个原子提交引擎；不创建线程、阻塞工作项、有栈协程或每等待一个定时器。
同步、协程和订阅 case 可以互相配对，仍只有一个 case 能提交。

```c
const xchannelsubscribepolicyv1 Policy = {
    sizeof(xchannelsubscribepolicyv1), on_complete, drop_context
}; /* Policy 和这两个函数的代码必须保持驻留直到 drop_context 返回。 */
xchannelsubscribecase Cases[] = {{ channel, XCHANNEL_OP_RECV, NULL }};
xchannelsubscription* Subscription =
    xrtChannelSubscribeCreateV1(Cases, 1, context, &Policy);
/* 创建成功才转移 context 的一个真实引用；失败不转移。 */
if (Subscription != NULL) {
    if (!xrtChannelSubscribeStart(Subscription)) {
        /* 未受理；此处仍须归还外部引用。 */
    }
    /* 保存外部引用直到需要释放，不要求同步等待完成。 */
    xrtChannelSubscribeDestroy(Subscription);
}
```

接口合同：

- `CreateV1` 完成全部分配、复制和参数校验，不操作 Channel、不执行通知。
  成功后不再为 Start、状态变化、提交、停止或注销分配存储。
- `Start` 只能受理一次；可在返回之前完成并回调，因此必须先完成上下文装配。
  创建后、Start 前可以记录停止请求；未 Start 的对象销毁时不执行 Notify。
- `Stop(subscription, XWAIT_CANCELLED | XWAIT_TIMEOUT | XWAIT_ERROR)` 中第二个参数
  是上述三个枚举值之一，不是位标志。它记录第一个停止原因；true 不表示取消战胜了就绪操作。
  就绪值和关闭 case 优先尝试，已经提交的发送或接收不能撤回。期限由调用方已有的定时器触发 Stop。
- `Result(subscription, &result, &received)` 在 pending 时返回 false 且不修改输出。
  完成后提供不可变的 select 结果和原始接收指针；NULL 同样是合法消息。
  它不保留输出地址，也不接管原始消息或 Channel 的所有权。
- `Notify` 恰好一次，在全部 case 物理注销之后、Channel 锁外执行，执行线程可能是
  Start、Stop 或任一改变 Channel 状态的线程。回调可以重入、查询结果、Ref 或归还外部引用。
  Notify 自身仍须遵守所属应用的执行时间、线程亲和性和诊断隔离合同。
- `Ref` 增加一个外部引用，`Destroy` 归还一个。最后外部引用释放会请求停止 pending 订阅，
  不会无限保留注册，也不会等待其他线程上的回调。`Drop` 在最后外部引用及所有物理回调尾部
  都退役后恰好一次；因此 Ready 不等于 context 已释放，Destroy 返回也不保证 Drop 已发生。
- case 描述和接收槽由订阅拥有；Channel、发送消息和接收消息仍遵守原始 Channel 指针合同。
  调用方必须保持 Channel 存储存活至完成，并等全部并发的 Channel 调用返回，才能释放它。
- 这是原生订阅底座，不是另一套语言 Future 或调度器。原始 context 对所有权图仍是 opaque；
  不能仅凭一个回调或 Trace 将它认证成可收集对象。语言适配还须封闭取消、期限、消息与生产者的真实拥有关系。

### 显式拥有权订阅与图检查

`xrtChannelSubscribeCreateOwnedV1` 接受独立的 `xchannelsubscribeownershipv1`，
成功接管 Data 的一个真实引用，失败不接管。`Ops` 必须描述同一个物理 context；
Notify/Drop 为驻留回调，自行协调其数据、代码与 mutation 生命周期，并正常返回。
原始 `CreateV1` 不会因此自动获得图认证。

`xrtChannelSubscribeOwnership` 提供真实原生节点；
`xrtChannelSubscribeOwnershipQuiescenceV1Get` 报告正在执行/发布的分派，
`xrtChannelSubscribeOwnershipAdapterV1` 只接受调用方显式列出的同一策略地址。
相同字段的另一个策略对象不是身份等价，也不能据此执行未知 Drop。
这些接口要求调用方提供完整图的 freeze 和代码驻留；Data 仍须独立准入。

原生节点只追踪拥有的一个 Data 引用。case、Channel、原始消息和链表边均为借用，
不捏造额外节点或重复计数。已注册操作的一个真实执行引用计入 Count，保持未完成工作
可达；图收集器不得取消它或省略语义通知。驱动/回调活动期间拒绝检查；引用、发布和
退役转换加入 ownership mutation 域，但 API 自己的作用域不会跨 Notify/Drop。

只有未启动或已经完成的订阅可被 Claim。Claim 隔离 Ref/Start/Stop 新准入，Restore
恢复；Clear 不执行回调、不提前抹除 Data。Finish 在 freeze 外归还 Data 的真实引用，
可安全重试。随后归还父节点的外部句柄与规划器持有，不能重复 Drop。公共 Channel
固定存储仍为 Windows 192 / POSIX 384 字节。

`Hold` 的引用计数原语不设置错误、不分配且不调用用户代码；引用耗尽时只返回 false，
不改变原引用和调用方的当前错误。公共 Ref/Start/Stop 仍报告大小溢出，但先退出自身的
ownership mutation 域，再通知错误处理器。这样图检查期间不会从诊断路径重入用户代码。

共用 select 引擎使用按接收/发送分段的侵入双向循环 FIFO，保留每类对端的先入顺序。
注册与任意节点摘除不再扫描全链；同向注册、无效操作摘除不触发唤醒风暴。
没有同向普通线程等候时，空缓冲环可直接将新值交给等待的 Select 接收者，
满环取值后可由等待的 Select 发送者补入队尾。已有消息仍按 FIFO 交付。
关闭后只允许排空已有消息，不再接纳尚未配对的发送。
放弃临时 CLAIMING 时唤醒不同选择的对向 case，防止多通道竞争后两个就绪对端都睡眠；
不唤醒自身以忙循环代替等待。未使用的私有 Epoch 计数被移除，边界指针复用其空间，
没有扩大公共不透明对象的 ABI。


## 类型与常量

### `xchannelresult`

Channel 非阻塞结果把正常流控状态与真正错误分开表达。

```c
typedef enum xchannelresult {
	XCHANNEL_ERROR = -1,
	XCHANNEL_OK = 0,
	XCHANNEL_EMPTY = 1,
	XCHANNEL_FULL = 2,
	XCHANNEL_CLOSED = 3
} xchannelresult;
```

| 值 | 语义 |
|---|---|
| `XCHANNEL_ERROR` | 失败 |
| `XCHANNEL_OK` | 成功 |
| `XCHANNEL_EMPTY` | 已空 |
| `XCHANNEL_FULL` | 已满 |
| `XCHANNEL_CLOSED` | 已关闭 |


### `xchannel`

Channel 保存不透明同步状态，允许嵌入调用方结构。

```c
typedef union xchannel {
	uint64 Alignment;
	uint8 Storage[XRT_CHANNEL_STORAGE_SIZE];
} xchannel;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Alignment` | `uint64` | 对齐（二次幂） |


### `xchannelop`

Select case 明确区分发送输入和接收输出。

```c
typedef enum xchannelop {
	XCHANNEL_OP_RECV = 0,
	XCHANNEL_OP_SEND = 1
} xchannelop;
```

| 值 | 语义 |
|---|---|
| `XCHANNEL_OP_RECV` | XCHANNELOPRECV |
| `XCHANNEL_OP_SEND` | 发送方向 |


### `xchannelcase`

一个 Select case 只描述操作，不持有 Channel 或消息的所有权。

```c
typedef struct xchannelcase {
	xchannel* Channel;
	xchannelop Operation;
	ptr Value;
	ptr* Output;
} xchannelcase;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Channel` | `xchannel*` | Channel |
| `Operation` | `xchannelop` | 失败操作名 |
| `Value` | `ptr` | 值 |
| `Output` | `ptr*` | 输出缓冲 |


### `xchannelselectresult`

Select 结果同时表达等待状态、被选索引和该 Channel 操作结果。

```c
typedef struct xchannelselectresult {
	xwaitresult Wait;
	size_t Index;
	xchannelresult Result;
} xchannelselectresult;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Wait` | `xwaitresult` | Wait |
| `Index` | `size_t` | 索引 |
| `Result` | `xchannelresult` | 结果输出 |


### `xchanneldrainfn`

排空回调接收已从 Channel 移除的指针值。

```c
typedef void (*xchanneldrainfn)(ptr pItem, ptr pContext);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


### 常量总表

| 常量 | 值 | 语义 |
|---|---|---|
| `XCHANNEL_SELECT_NONE` | `SIZE_MAX` | 没有 case 被选中时使用无效索引。 |

## 裁剪

| 宏 | 能力 | 依赖 |
|---|---|---|
| `XRT_FEATURE_CHANNEL` | 基础、限时等待、关闭和 rendezvous | `XRT_FEATURE_COND` |
| `XRT_FEATURE_CHANNEL_CANCEL` | 可取消发送和接收 | `XRT_FEATURE_CHANNEL`、`XRT_FEATURE_CANCEL` |
| `XRT_FEATURE_CHANNEL_SELECT` | 多 Channel 原子选择 | `XRT_FEATURE_CHANNEL`、`XRT_FEATURE_ATOMIC`、`XRT_FEATURE_EVENT` |
| `XRT_FEATURE_CHANNEL_SELECT_CANCEL` | 可取消多路选择 | `XRT_FEATURE_CHANNEL_SELECT`、`XRT_FEATURE_CANCEL` |
| `XRT_FEATURE_CHANNEL_COROUTINE` | 不阻塞调度线程的发送、接收和多路等待 | `XRT_FEATURE_CHANNEL`、`XRT_FEATURE_ATOMIC`、`XRT_FEATURE_COROUTINE_SCHEDULER` |

旧版 `MPSCQWait` 不再保留。它的等待、超时、唤醒和关闭资产已合并到 Channel，
避免无锁队列、等待队列与 Channel 三套近义 API 长期并存。


## 容量与内存

`xrtChannelInit` 和 `xrtChannelCreate` 使用调用方指定的精确容量：

- 容量大于零时只分配 `capacity * sizeof(ptr)` 的消息环。
- 容量等于零时不分配消息缓冲，发送与接收执行同步 rendezvous。
- 容量 `1` 就只能保存一个值，不会向上取整。

`xrtChannelInitBuffer` 使用调用方提供的非空指针环，不分配消息区。该数组必须
按指针对齐、在 Channel 存活期间保持地址和长度不变，并且不能覆盖 Channel
对象。

`xchannel` 使用固定大小的不透明存储。内部状态不进入公共 ABI，预留空间可供
后续 `channel_select` 适配使用；每个对象不包含固定 8K 消息缓冲。

### `xrtChannelInit`

初始化精确容量的 Channel；容量为零时创建同步 rendezvous Channel。

```c
bool xrtChannelInit(xchannel* pChannel, size_t iCapacity);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输出 | 非空、按自然对齐 | 内嵌形态的 Channel 存储 |
| `iCapacity` | 输入 | — | 精确容量；零表示无缓冲 rendezvous |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | Channel 已就绪；`Unit` 释放 | — |
| `false` | 参数非法或容量溢出 | 结构清零；错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — `pChannel` 为空或未对齐
- `XERR_RANGE` — 容量超出 `SIZE_MAX / sizeof(ptr)`
- `XERR_MEMORY` — 消息环分配失败

#### 范例

[concurrency/channel_tour · 协程族](../../examples/concurrency/channel_tour/main.c) · 容量 0 的同步 Channel

```c
if ( !xrtChannelInit(&tSilent, 0u) ) {
	goto Cleanup;
}
```


### `xrtChannelInitBuffer`

在调用方提供的精确容量指针环上初始化有缓冲 Channel。

```c
bool xrtChannelInitBuffer(
	xchannel* pChannel,
	ptr* pItems,
	size_t iCapacity
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输出 | 非空、按自然对齐 | 内嵌形态的 Channel 存储 |
| `pItems` | 输入 | 非空、按指针对齐 | 调用方指针环；存活期覆盖 Channel |
| `iCapacity` | 输入 | `> 0` | 精确容量；与 `pItems` 数组长度一致 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | Channel 已就绪，不分配消息区 | — |
| `false` | 参数非法 | 结构不变；错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — 指针为空/未对齐、容量为零、地址回绕，或指针环覆盖 Channel 对象

#### 范例

[concurrency/channel_tour · 内嵌形态](../../examples/concurrency/channel_tour/main.c) · 调用方槽数组配容量 2

```c
if ( !xrtChannelInitBuffer(&tEmbedded, arrSlots, 2u) ||
	(xrtChannelCapacity(&tEmbedded) != 2u) ) {
	goto Cleanup;
}
```


### `xrtChannelCreate`

创建精确容量的 Channel；容量为零时不分配消息缓冲。

```c
xchannel* xrtChannelCreate(size_t iCapacity);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `iCapacity` | 输入 | — | 精确容量；零表示无缓冲 rendezvous |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 堆分配的 Channel；`Destroy` 释放 | — |
| `NULL` | 参数非法或分配失败 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — 内部校验失败
- `XERR_RANGE` — 容量溢出
- `XERR_MEMORY` — Channel 或消息环分配失败

#### 范例

[concurrency/channel_tour · 阻塞族](../../examples/concurrency/channel_tour/main.c) · 容量 2 的堆通道

```c
pHeap = xrtChannelCreate(2u);
if ( (pHeap == NULL) ||
	(xrtChannelSend(pHeap, (ptr)1) != XWAIT_OK) ||
```


### `xrtChannelUnit`

释放 Channel 内部资源；仍有等待者或 rendezvous 消息时失败。

```c
bool xrtChannelUnit(xchannel* pChannel);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入 | 非空 | 内嵌形态（`Init`/`InitBuffer` 产物）；需调用方独占 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 内部资源已释放，对象可弃置或重新 `Init` | — |
| `false` | 参数非法或仍有等待者/挂起值 | 对象保留；错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — `pChannel` 为空
- `XERR_STATE` — 结构非初始化状态，或仍有发送/接收等待者、rendezvous 挂起值或 Select 等待节点

#### 范例

[concurrency/channel_tour · 内嵌形态](../../examples/concurrency/channel_tour/main.c) · 自省段结束即释放

```c
printf("channel: buffer count=1/2 recv=try-ok reset=ok\n");
xrtChannelUnit(&tEmbedded);
```


### `xrtChannelDestroy`

释放 `Create` 返回的 Channel；`Unit` 失败时保留对象。

```c
bool xrtChannelDestroy(xchannel* pChannel);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入 | 允许空 | 堆形态产物；空指针是空操作 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 全部资源与结构已释放 | — |
| `false` | 同 `Unit` 的失败条件 | 对象保留，可重试；错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_STATE` — 仍有等待者或挂起值

#### 范例

[concurrency/channel · 收尾](../../examples/concurrency/channel/main.c) · 排空接收后销毁

```c
return xrtChannelDestroy(pChannel) ? 0 : 3;
```


## 所有权

Channel 只保存指针位，不拥有指针目标，也不自动增加或减少引用。`NULL` 是合法
消息，必须通过返回结果和“没有消息”区分。发送失败时指针仍由调用方处理；发送
成功后如何转移目标所有权由上层协议决定。

所有接收输出必须按指针对齐，且不能覆盖 `xchannel` 对象或内部消息环。参数、
对齐或别名错误返回 `XCHANNEL_ERROR` / `XWAIT_ERROR`，设置 `XERR_ARGUMENT`，
不移动消息，也不写输出。

## 非阻塞操作

无缓冲 `TrySend` 只有在接收者已经等待时才成功。成功表示 rendezvous 已不可
撤销地配对；即使随后关闭或取消，等待中的接收者仍会取得该值。

### `xrtChannelTrySend`

非阻塞发送一个可为空的指针值。

```c
xchannelresult xrtChannelTrySend(xchannel* pChannel, ptr pItem);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输入 | 允许空 | 要发送的指针值；Channel 不拥有目标 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XCHANNEL_OK` | 已提交（有缓冲入环，或 rendezvous 已配对） | — |
| `XCHANNEL_FULL` | 缓冲已满，值仍归调用方 | 不设置错误 |
| `XCHANNEL_CLOSED` | 发送端已关闭 | 不设置错误 |
| `XCHANNEL_ERROR` | 参数或状态错误 | 错误经 `xrtGetError()` 报告；消息不移动 |

#### 错误

- `XERR_ARGUMENT` — `pChannel` 为空
- `XERR_STATE` — 结构不是已初始化的 Channel

#### 范例

[concurrency/channel_tour · 内嵌形态](../../examples/concurrency/channel_tour/main.c) · 发送后核对计数

```c
if ( (xrtChannelTrySend(&tEmbedded, (ptr)5) != XCHANNEL_OK) ||
	(xrtChannelCount(&tEmbedded) != 1u) ||
```


### `xrtChannelTryRecv`

非阻塞接收；输出必须对齐且不能覆盖 Channel 或内部指针环。

```c
xchannelresult xrtChannelTryRecv(
	xchannel* pChannel,
	ptr* pItem
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输出 | 非空、独立 | 接收输出；不得覆盖 Channel 或消息环 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XCHANNEL_OK` | 已取得一个值写入 `*pItem` | — |
| `XCHANNEL_EMPTY` | 暂无可接收值 | 不设置错误 |
| `XCHANNEL_CLOSED` | 已关闭且已排空 | 不设置错误 |
| `XCHANNEL_ERROR` | 参数或状态错误 | 输出未写入；错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — 指针为空、输出未对齐，或输出与 Channel/消息环别名
- `XERR_STATE` — 结构不是已初始化的 Channel

#### 范例

[concurrency/channel_tour · 内嵌形态](../../examples/concurrency/channel_tour/main.c) · 取回发送的值

```c
(xrtChannelTryRecv(&tEmbedded, &pItem) != XCHANNEL_OK) ||
(pItem != (ptr)5) ) {
	goto Cleanup;
}
```


## 等待操作

`xrtChannelSend`、`Recv`、`SendCancel` 和 `RecvCancel` 无限等待。
`SendFor`、`RecvFor`、`SendForCancel` 和 `RecvForCancel` 的 `iTimeout`
是相对毫秒数。`XRT_WAIT_FOREVER` 表示无限等待，零表示只尝试一次。
传入空取消令牌时，行为与对应的普通等待相同。

| 返回值 | 含义 |
|---|---|
| `XWAIT_OK` | 操作已经提交 |
| `XWAIT_TIMEOUT` | 超时前未能提交 |
| `XWAIT_CANCELLED` | 操作提交前被取消 |
| `XWAIT_CLOSED` | 通道已关闭，发送被拒绝或接收时已排空 |
| `XWAIT_ERROR` | 参数、状态或平台同步错误 |

除 `XRT_WAIT_FOREVER` 外，负数时限会在尝试收发前返回 `XWAIT_ERROR`，
错误种类为 `XERR_ARGUMENT`。时限合法时，先尝试收发。就绪或关闭的结果
优先于取消和超时。若操作仍需等待且取消与超时同时成立，返回 `XWAIT_CANCELLED`。

取消监听只在操作确实需要阻塞时建立。取消回调和条件谓词共用 Channel mutex，
没有固定轮询周期。无缓冲发送一旦与等待接收者配对，就忽略随后到达的取消，
避免调用方收到失败但对端已经取得指针。多个等待可以共享同一取消令牌，也可以
使用子令牌；父令牌取消会唤醒子令牌等待。API 返回前会同步注销监听，调用方随后
可以立即释放令牌并在满足独占条件时释放 Channel，不会留下迟到回调。

### `xrtChannelSend`

等待发送一个可为空的指针值。

```c
xwaitresult xrtChannelSend(xchannel* pChannel, ptr pItem);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输入 | 允许空 | 要发送的指针值 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已提交 | — |
| `XWAIT_CLOSED` | 发送端已关闭 | 不设置错误 |
| `XWAIT_ERROR` | 参数或状态错误 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — `pChannel` 为空
- `XERR_STATE` — 结构不是已初始化的 Channel

#### 范例

[concurrency/channel_tour · 阻塞族](../../examples/concurrency/channel_tour/main.c) · 容量 2 的首笔立即成功

```c
(xrtChannelSend(pHeap, (ptr)1) != XWAIT_OK) ||
(xrtChannelSendFor(pHeap, (ptr)2,
	EXAMPLE_TIMEOUT_MS) != XWAIT_OK) ||
```


### `xrtChannelSendFor`

在相对毫秒数内等待发送一个指针值。

```c
xwaitresult xrtChannelSendFor(
	xchannel* pChannel,
	ptr pItem,
	int64 iTimeout
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输入 | 允许空 | 要发送的指针值 |
| `iTimeout` | 输入 | 毫秒 | 相对时限；零等价 try 语义 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已提交 | — |
| `XWAIT_TIMEOUT` | 到期未提交，值仍归调用方 | 不设置错误 |
| `XWAIT_CLOSED` | 发送端已关闭 | 不设置错误 |
| `XWAIT_ERROR` | 参数或状态错误 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 同 `xrtChannelSend`

#### 范例

[concurrency/channel_tour · 阻塞族](../../examples/concurrency/channel_tour/main.c) · 满通道第三笔必然超时

```c
(xrtChannelSendFor(pHeap, (ptr)4,
	EXAMPLE_TIMEOUT_MS) != XWAIT_TIMEOUT) ||
(xrtChannelSendFor(pHeap, (ptr)4,
	EXAMPLE_TIMEOUT_MS) !=
	XWAIT_TIMEOUT) ) {
```


### `xrtChannelRecv`

等待接收一个指针值。

```c
xwaitresult xrtChannelRecv(xchannel* pChannel, ptr* pItem);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输出 | 非空、独立 | 接收输出；不得覆盖 Channel 或消息环 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已取得值写入 `*pItem` | — |
| `XWAIT_CLOSED` | 已关闭且已排空 | 不设置错误 |
| `XWAIT_ERROR` | 参数或状态错误 | 输出未写入；错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或输出别名非法
- `XERR_STATE` — 结构不是已初始化的 Channel

#### 范例

[concurrency/channel · 消费循环](../../examples/concurrency/channel/main.c) · 关闭后排空接收

```c
while ( xrtChannelRecv(pChannel, &pItem) == XWAIT_OK ) {
	printf("%llu\n", (unsigned long long)(uintptr_t)pItem);
}
```


### `xrtChannelRecvFor`

在相对毫秒数内等待接收一个指针值。

```c
xwaitresult xrtChannelRecvFor(
	xchannel* pChannel,
	ptr* pItem,
	int64 iTimeout
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输出 | 非空、独立 | 接收输出 |
| `iTimeout` | 输入 | 毫秒 | 相对时限 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已取得值 | — |
| `XWAIT_TIMEOUT` | 到期无值 | 不设置错误 |
| `XWAIT_CLOSED` | 已关闭且已排空 | 不设置错误 |
| `XWAIT_ERROR` | 参数或状态错误 | 输出未写入；错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 同 `xrtChannelRecv`

#### 范例

[concurrency/channel_tour · 阻塞族](../../examples/concurrency/channel_tour/main.c) · FIFO 顺序核对

```c
if ( (xrtChannelRecvFor(pHeap, &pItem,
		EXAMPLE_TIMEOUT_MS) != XWAIT_OK) ||
	(pItem != (ptr)1) ||
	(xrtChannelRecvFor(pHeap, &pItem,
		EXAMPLE_TIMEOUT_MS) !=
		XWAIT_OK) ||
```


### `xrtChannelSendCancel`

无限等待发送，并允许取消令牌中断尚未提交的操作。

```c
xwaitresult xrtChannelSendCancel(
	xchannel* pChannel,
	ptr pItem,
	xcancel* pCancel
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输入 | 允许空 | 要发送的指针值 |
| `pCancel` | 输入 | 允许空 | 取消令牌；空指针走普通无限等待 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已提交 | — |
| `XWAIT_CANCELLED` | 提交前被令牌中断，值仍归调用方 | 不设置错误 |
| `XWAIT_CLOSED` | 发送端已关闭 | 不设置错误 |
| `XWAIT_ERROR` | 参数或状态错误 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 同 `xrtChannelSend`

#### 范例

[concurrency/channel_tour · 取消族](../../examples/concurrency/channel_tour/main.c) · 已触发令牌立即返回 CANCELLED

```c
if ( (xrtChannelSendCancel(pHeap, (ptr)9,
		SendJob.pCancel) != XWAIT_CANCELLED) ||
```


### `xrtChannelSendForCancel`

在相对毫秒数内等待发送，并允许取消令牌中断尚未提交的操作。

```c
xwaitresult xrtChannelSendForCancel(
	xchannel* pChannel,
	ptr pItem,
	int64 iTimeout,
	xcancel* pCancel
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输入 | 允许空 | 要发送的指针值 |
| `iTimeout` | 输入 | 毫秒 | 相对时限 |
| `pCancel` | 输入 | 允许空 | 取消令牌 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已提交 | — |
| `XWAIT_TIMEOUT` | 到期未提交 | 不设置错误 |
| `XWAIT_CANCELLED` | 提交前被令牌中断 | 不设置错误 |
| `XWAIT_CLOSED` | 发送端已关闭 | 不设置错误 |
| `XWAIT_ERROR` | 参数或状态错误 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 同 `xrtChannelSend`

#### 范例

参见已注册的 [examples/concurrency/channel_tour/main.c](../../examples/concurrency/channel_tour/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtChannelSendForCancel(pJob->pChannel, (ptr)1,
		INT64_C(10000), pJob->pCancel);
```
### `xrtChannelRecvCancel`

无限等待接收，并允许取消令牌中断尚未完成的操作。

```c
xwaitresult xrtChannelRecvCancel(
	xchannel* pChannel,
	ptr* pItem,
	xcancel* pCancel
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输出 | 非空、独立 | 接收输出 |
| `pCancel` | 输入 | 允许空 | 取消令牌 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已取得值 | — |
| `XWAIT_CANCELLED` | 完成前被令牌中断，输出未写入 | 不设置错误 |
| `XWAIT_CLOSED` | 已关闭且已排空 | 不设置错误 |
| `XWAIT_ERROR` | 参数或状态错误 | 输出未写入；错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 同 `xrtChannelRecv`

#### 范例

[concurrency/channel_cancel · 可取消接收](../../examples/concurrency/channel_cancel/main.c) · 令牌触发即中断

```c
iResult = xrtChannelRecvCancel(&tChannel, &pItem, pCancel);
printf("cancelled: %s\n", iResult == XWAIT_CANCELLED ? "yes" : "no");
```


### `xrtChannelRecvForCancel`

在相对毫秒数内等待接收，并允许取消令牌中断尚未完成的操作。

```c
xwaitresult xrtChannelRecvForCancel(
	xchannel* pChannel,
	ptr* pItem,
	int64 iTimeout,
	xcancel* pCancel
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输出 | 非空、独立 | 接收输出 |
| `iTimeout` | 输入 | 毫秒 | 相对时限 |
| `pCancel` | 输入 | 允许空 | 取消令牌 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已取得值 | — |
| `XWAIT_TIMEOUT` | 到期无值 | 不设置错误 |
| `XWAIT_CANCELLED` | 完成前被令牌中断 | 不设置错误 |
| `XWAIT_CLOSED` | 已关闭且已排空 | 不设置错误 |
| `XWAIT_ERROR` | 参数或状态错误 | 输出未写入；错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 同 `xrtChannelRecv`

#### 范例

参见已注册的 [examples/concurrency/channel_tour/main.c](../../examples/concurrency/channel_tour/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtChannelRecvForCancel(pJob->pChannel, &pItem,INT64_C(10000), pJob->pCancel);
```
### `xrtChannelCount`

返回有缓冲 Channel 的精确元素数量；同步 Channel 始终返回零。

```c
size_t xrtChannelCount(xchannel* pChannel);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入 | 非空 | 目标 Channel |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `>= 0` | 当前缓冲元素数；容量 0 恒为 0 | — |
| `0` | 空通道或参数/状态非法 | 非法时错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 经内部锁路径报告；返回值为 0

#### 范例

[concurrency/channel_tour · 取消族](../../examples/concurrency/channel_tour/main.c) · 满发两笔后核对

```c
if ( (pEmpty == NULL) ||
	(xrtChannelCount(pHeap) != 2u) ) {
	goto Cleanup;
}
```


### `xrtChannelCapacity`

返回创建时指定的精确容量。

```c
size_t xrtChannelCapacity(xchannel* pChannel);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入 | 非空 | 目标 Channel |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `>= 0` | 精确容量（同步 Channel 为 0） | — |
| `0` | 容量 0 或参数/状态非法 | 非法时错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 经内部锁路径报告

#### 范例

[concurrency/channel_tour · 内嵌形态](../../examples/concurrency/channel_tour/main.c) · 初始化即核对容量

```c
if ( !xrtChannelInitBuffer(&tEmbedded, arrSlots, 2u) ||
	(xrtChannelCapacity(&tEmbedded) != 2u) ) {
	goto Cleanup;
}
```


### `xrtChannelIsClosed`

判断发送端是否已经关闭。

```c
bool xrtChannelIsClosed(xchannel* pChannel);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入 | 非空 | 目标 Channel |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已 `Close` | — |
| `false` | 未关闭或参数/状态非法 | 非法时错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 经内部锁路径报告

#### 范例

[concurrency/channel_tour · 内嵌形态](../../examples/concurrency/channel_tour/main.c) · 关闭后置位、重置后清除

```c
xrtChannelClose(&tEmbedded);
if ( !xrtChannelIsClosed(&tEmbedded) ||
	!xrtChannelIsDrained(&tEmbedded) ||
	!xrtChannelReset(&tEmbedded) ||
	xrtChannelIsClosed(&tEmbedded) ) {
	goto Cleanup;
}
```


### `xrtChannelIsDrained`

判断 Channel 是否已经关闭且没有可接收值。

```c
bool xrtChannelIsDrained(xchannel* pChannel);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入 | 非空 | 目标 Channel |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已关闭且缓冲已排空 | — |
| `false` | 未关闭、仍有值，或参数/状态非法 | 非法时错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 经内部锁路径报告

#### 范例

[concurrency/channel_tour · 内嵌形态](../../examples/concurrency/channel_tour/main.c) · 关闭排空后为真

```c
xrtChannelClose(&tEmbedded);
if ( !xrtChannelIsClosed(&tEmbedded) ||
	!xrtChannelIsDrained(&tEmbedded) ||
```


### `xrtChannelClose`

幂等关闭发送端；已有缓冲值仍可继续接收。

```c
void xrtChannelClose(xchannel* pChannel);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入 | 非空 | 目标 Channel；唤醒全部等待者 |

#### 返回值

| 返回 | 含义 |
|---|---|
| 无 | 新发送返回 `CLOSED`；未配对的无缓冲发送被撤回；已配对的 rendezvous 值不被撤销 |

#### 范例

[concurrency/channel · 收尾](../../examples/concurrency/channel/main.c) · 关闭后消费循环自然退出

```c
xrtChannelClose(pChannel);
while ( xrtChannelRecv(pChannel, &pItem) == XWAIT_OK ) {
	printf("%llu\n", (unsigned long long)(uintptr_t)pItem);
}
```


### `xrtChannelDrain`

只排空调用开始时已有的值。回调在 Channel 锁外执行。若其他接收者同时取走旧值，本次排空不会用后来发送的值补足数量。

```c
size_t xrtChannelDrain(
	xchannel* pChannel,
	xchanneldrainfn pDrain,
	ptr pContext
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pDrain` | 输入 | 非空 | 排空回调；可查询或发送到同一 Channel，不得做生命周期操作 |
| `pContext` | 输入 | 任意值 | 原样传给回调 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `>= 0` | 移除并交给回调的值数量；回调新发送的值不计入 | — |
| `0` | 无值或参数/状态非法 | 非法时错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 经内部锁路径报告

#### 范例

[concurrency/worker · 释放剩余任务](../../examples/concurrency/worker/main.c) · 关闭等待后回收未消费任务

```c
xrtChannelClose(pChannel);
if ( xrtThreadWait(pWorker) == XWAIT_OK ) {
	bWorkerOk = (xrtThreadExitCode(pWorker) == 0);
}
(void)xrtChannelDrain(pChannel, workerJobDrain, NULL);
```


### `xrtChannelReset`

在独占、无等待者且为空时重置并重新开放 Channel。

```c
bool xrtChannelReset(xchannel* pChannel);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel；需调用方独占 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 关闭状态清除，容量保留，可重新使用 | — |
| `false` | 非空、有挂起值或有 Select 等待者 | 状态不变；错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 指针/状态非法
- `XERR_AGAIN` — 缓冲非空、rendezvous 挂起或存在 Select 等待节点

#### 范例

[concurrency/channel_tour · 内嵌形态](../../examples/concurrency/channel_tour/main.c) · 重置后 IsClosed 恢复假

```c
!xrtChannelReset(&tEmbedded) ||
xrtChannelIsClosed(&tEmbedded) ) {
	goto Cleanup;
}
```


## Select

`xchannelselectresult` 的三个字段必须一起判断：

- `Wait == XWAIT_OK` 表示某个 case 已被选中，`Index` 是 case 索引；
- `Result` 是该 case 的 `OK` 或 `CLOSED` 等 Channel 结果；
- 超时、取消和选择器错误不会选择 case，`Index == XCHANNEL_SELECT_NONE`；
- 关闭是立即可选择的 case，不会伪装成整个 Select 的等待错误。

`xrtChannelSelectFor` 和 `xrtChannelSelectForCancel` 的时限同样使用相对毫秒数。
传入零时只轮转尝试一次，已就绪或已关闭的 case 可以立即选中。没有可选 case
时，已取消的令牌使 `Wait` 为 `XWAIT_CANCELLED`，否则为 `XWAIT_TIMEOUT`。
非法负数会在轮转前被拒绝，不会收发消息或改写接收输出。

选择器使用轮转起点避免固定偏爱第一个就绪 case。阻塞选择注册轻量等待节点，
任意时刻只有一个原子赢家；多个 Channel 同时就绪也只能提交一个操作。无缓冲的
发送 Select 与接收 Select 可以直接 rendezvous，不会先在多个 Channel 中发布
随后难以撤销的半提交值。

最多 8 个 case 的常见阻塞选择使用栈内节点，不经过 XRT 分配器；更大的选择才按
case 数量分配临时节点。立即就绪和 `SelectTry` 路径始终不分配。

接收输出只在对应 case 被选中时写入。每个输出必须与 case 数组、全部参与
Channel 对象及其消息环分离。case 数组和输出在 Select 返回前必须保持有效，
Channel 生命周期也必须覆盖整个等待过程。

### `xrtChannelCaseSend`

构造一个发送 case。

```c
xchannelcase xrtChannelCaseSend(
	xchannel* pChannel,
	ptr pItem
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入 | 非空 | 参与 Select 的 Channel |
| `pItem` | 输入 | 允许空 | case 选中时要发送的值 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| case 值 | 只描述操作，不持有 Channel 或消息所有权 | — |

#### 范例

[concurrency/channel_tour · Select 族](../../examples/concurrency/channel_tour/main.c) · case0=发送、case1=接收

```c
Cases[0] = xrtChannelCaseSend(pHeap, (ptr)20);
Cases[1] = xrtChannelCaseRecv(pEmpty, &pItem);
```


### `xrtChannelCaseRecv`

构造一个接收 case。

```c
xchannelcase xrtChannelCaseRecv(
	xchannel* pChannel,
	ptr* pItem
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入 | 非空 | 参与 Select 的 Channel |
| `pItem` | 输出 | 非空、独立 | case 选中时的接收输出 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| case 值 | 输出只在 case 被选中时写入 | — |

#### 范例

[concurrency/channel_select · 双通道](../../examples/concurrency/channel_select/main.c) · 两条通道各一个接收 case

```c
arrCase[0] = xrtChannelCaseRecv(&tFirst, &pFirst);
arrCase[1] = xrtChannelCaseRecv(&tSecond, &pSecond);
```


### `xrtChannelSelectTry`

公平地尝试全部 case，不可立即提交时返回 TIMEOUT 和无效索引。

```c
xchannelselectresult xrtChannelSelectTry(
	const xchannelcase* pCases,
	size_t iCount
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pCases` | 输入 | 非空 | case 数组；调用期间保持有效 |
| `iCount` | 输入 | `> 0` | case 数量 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `Wait == XWAIT_OK` | 有 case 立即提交；`Index` 为其下标，`Result` 为其 Channel 结果 | — |
| `Wait == XWAIT_TIMEOUT` | 无 case 可立即提交；`Index == XCHANNEL_SELECT_NONE` | 不设置错误 |
| `Wait == XWAIT_ERROR` | 参数或状态错误 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — case 数组为空或计数为零
- `XERR_STATE` — 任一 Channel 非初始化状态

#### 范例

[concurrency/channel_tour · Select 族](../../examples/concurrency/channel_tour/main.c) · 只有发送侧就绪

```c
Select = xrtChannelSelectTry(Cases, 2u);
if ( (Select.Wait != XWAIT_OK) || (Select.Index != 0u) ||
	(Select.Result != XCHANNEL_OK) ) {
```


### `xrtChannelSelect`

等待任意一个 case 原子提交。

```c
xchannelselectresult xrtChannelSelect(
	const xchannelcase* pCases,
	size_t iCount
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pCases` | 输入 | 非空 | case 数组 |
| `iCount` | 输入 | `> 0` | case 数量 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `Wait == XWAIT_OK` | 某 case 已提交；`Index` 与 `Result` 有效 | — |
| `Wait == XWAIT_ERROR` | 参数或状态错误 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 同 `xrtChannelSelectTry`

#### 范例

[concurrency/channel_select · 双通道](../../examples/concurrency/channel_select/main.c) · 命中第二条预填通道

```c
tResult = xrtChannelSelect(arrCase, 2u);
if (
	(tResult.Wait != XWAIT_OK) ||
	(tResult.Index != 1u)
) {
```


### `xrtChannelSelectFor`

在相对毫秒数内等待任意一个 case 原子提交。

```c
xchannelselectresult xrtChannelSelectFor(
	const xchannelcase* pCases,
	size_t iCount,
	int64 iTimeout
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pCases` | 输入 | 非空 | case 数组 |
| `iCount` | 输入 | `> 0` | case 数量 |
| `iTimeout` | 输入 | 毫秒 | 相对时限 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `Wait == XWAIT_OK` | 某 case 已提交 | — |
| `Wait == XWAIT_TIMEOUT` | 到期无 case 提交 | 不设置错误 |
| `Wait == XWAIT_ERROR` | 参数或状态错误 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 同 `xrtChannelSelectTry`

#### 范例

[concurrency/channel_tour · Select 族](../../examples/concurrency/channel_tour/main.c) · 两侧都不就绪必然超时

```c
Select = xrtChannelSelectFor(Cases, 2u, EXAMPLE_TIMEOUT_MS);
if ( Select.Wait != XWAIT_TIMEOUT ) {
	goto Cleanup;
}
```


### `xrtChannelSelectForCancel`

在相对毫秒数内等待任意 case 提交，允许取消未提交的选择。

```c
xchannelselectresult xrtChannelSelectForCancel(
	const xchannelcase* pCases,
	size_t iCount,
	int64 iTimeout,
	xcancel* pCancel
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pCases` | 输入 | 非空 | case 数组 |
| `iCount` | 输入 | `> 0` | case 数量 |
| `iTimeout` | 输入 | 非负毫秒数或 `XRT_WAIT_FOREVER` | 相对时限，零表示只尝试一次 |
| `pCancel` | 输入 | 允许空 | 取消令牌，传空时等同 `xrtChannelSelectFor` |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `Wait == XWAIT_OK` | 某 case 已提交 | — |
| `Wait == XWAIT_TIMEOUT` | 到期无 case 提交 | 不设置错误 |
| `Wait == XWAIT_CANCELLED` | 提交前被令牌中断 | 不设置错误 |
| `Wait == XWAIT_ERROR` | 参数或状态错误 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — 时限为 `XRT_WAIT_FOREVER` 以外的负数，或 case 参数无效
- `XERR_STATE` — Channel 状态无效

#### 范例

[可取消的 Select](../../examples/concurrency/channel_select_cancel/main.c) 在空通道上使用已取消的令牌，
返回的 `Result.Wait` 为 `XWAIT_CANCELLED`。

```c
Result = xrtChannelSelectForCancel(
	&Case,
	1u,
	XRT_WAIT_FOREVER,
	pCancel
);
```

## 协程等待

`xrtChannelSendAwait` / `RecvAwait` 在当前调度协程中挂起，不会阻塞调度器所属
原生线程。`AwaitFor` 的时限使用相对毫秒数。
它们自动响应当前协程的取消请求，不需要另传一个取消令牌。

`xrtChannelSelectAwait` 和 `xrtChannelSelectAwaitFor` 是同一原子选择
协议的协程驱动版本。它们与同步 Select 共享 case、结果、公平轮转、唯一提交、
rendezvous 和输出所有权契约，但不创建原生事件。同步 Select 与协程 Select
可以独立裁剪；只启用协程层不会引入 `XRT_FEATURE_EVENT`。

调用必须位于 `xrtCoSchedCreate` 管理的当前协程中，否则返回 `XWAIT_ERROR` 并
设置 `XERR_STATE`。一个操作提交后返回 `XWAIT_OK`；Channel 已关闭时单路
Send/Recv Await 返回 `XWAIT_CLOSED`。多路 Await 仍通过
`xchannelselectresult.Result` 表达被选 case 的关闭状态。

最多 8 个 case 的协程等待使用协程栈上的节点，不执行堆分配；更大的选择按 case
数量申请临时节点。状态变化通过内部代际令牌投递到所属调度器，跨线程发送、关闭
和取消都不会轮询。令牌只对当前这次 Await 有效：完成发生在真正 park 之前不会
丢失通知，等待结束后也不会把通知泄漏给下一次 park；独立的公共 `xrtCoWake`
不会被 Await 清理过程误消费。返回前会同步摘除全部 Channel 注册。

### `xrtChannelSendAwait`

在当前调度协程中挂起发送，不阻塞调度线程。

```c
xwaitresult xrtChannelSendAwait(
	xchannel* pChannel,
	ptr pItem
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输入 | 允许空 | 要发送的指针值 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已提交 | — |
| `XWAIT_CLOSED` | 发送端已关闭 | 不设置错误 |
| `XWAIT_ERROR` | 参数/状态错误，或不在调度协程中 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — `pChannel` 为空
- `XERR_STATE` — Channel 非初始化状态，或当前线程不在协程调度器内

#### 范例

[concurrency/channel_coroutine · rendezvous](../../examples/concurrency/channel_coroutine/main.c) · 无缓冲发送协程

```c
if (
	xrtChannelSendAwait(
		pChannel,
		(ptr)(uintptr_t)42u
	) != XWAIT_OK
) {
```


### `xrtChannelSendAwaitFor`

在当前调度协程中挂起发送，直到相对期限结束。

```c
xwaitresult xrtChannelSendAwaitFor(
	xchannel* pChannel,
	ptr pItem,
	int64 iTimeout
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输入 | 允许空 | 要发送的指针值 |
| `iTimeout` | 输入 | 毫秒 | 相对期限 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已提交 | — |
| `XWAIT_TIMEOUT` | 到期未提交 | 不设置错误 |
| `XWAIT_CLOSED` | 发送端已关闭 | 不设置错误 |
| `XWAIT_ERROR` | 参数/状态错误或非协程上下文 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 同 `xrtChannelSendAwait`

#### 范例

[concurrency/channel_tour · 协程四](../../examples/concurrency/channel_tour/main.c) · 满通道发送到期

```c
return (ptr)(uintptr_t)xrtChannelSendAwaitFor(pChannel, (ptr)1,
	EXAMPLE_TIMEOUT_MS);
```


### `xrtChannelRecvAwait`

在当前调度协程中挂起接收，不阻塞调度线程。

```c
xwaitresult xrtChannelRecvAwait(
	xchannel* pChannel,
	ptr* pItem
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输出 | 非空、独立 | 接收输出 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已取得值 | — |
| `XWAIT_CLOSED` | 已关闭且已排空 | 不设置错误 |
| `XWAIT_ERROR` | 参数/状态错误或非协程上下文 | 输出未写入；错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 同 `xrtChannelSendAwait`

#### 范例

[concurrency/channel_coroutine · rendezvous](../../examples/concurrency/channel_coroutine/main.c) · 接收协程挂起等待

```c
if ( xrtChannelRecvAwait(pChannel, &pMessage) != XWAIT_OK ) {
	return NULL;
}
```


### `xrtChannelRecvAwaitFor`

在当前调度协程中挂起接收，直到相对期限结束。

```c
xwaitresult xrtChannelRecvAwaitFor(
	xchannel* pChannel,
	ptr* pItem,
	int64 iTimeout
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pChannel` | 输入/输出 | 非空 | 目标 Channel |
| `pItem` | 输出 | 非空、独立 | 接收输出 |
| `iTimeout` | 输入 | 毫秒 | 相对期限 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已取得值 | — |
| `XWAIT_TIMEOUT` | 到期无值 | 不设置错误 |
| `XWAIT_CLOSED` | 已关闭且已排空 | 不设置错误 |
| `XWAIT_ERROR` | 参数/状态错误或非协程上下文 | 输出未写入；错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 同 `xrtChannelSendAwait`

#### 范例

[concurrency/channel_tour · 协程一](../../examples/concurrency/channel_tour/main.c) · 空通道接收到期

```c
return (ptr)(uintptr_t)xrtChannelRecvAwaitFor(pChannel, &pItem,
	EXAMPLE_TIMEOUT_MS);
```


### `xrtChannelSelectAwait`

在当前调度协程中挂起，直到任意一个 case 原子提交。

```c
xchannelselectresult xrtChannelSelectAwait(
	const xchannelcase* pCases,
	size_t iCount
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pCases` | 输入 | 非空 | case 数组 |
| `iCount` | 输入 | `> 0` | case 数量 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `Wait == XWAIT_OK` | 某 case 已提交；`Index` 与 `Result` 有效 | — |
| `Wait == XWAIT_ERROR` | 参数/状态错误或非协程上下文 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — case 数组非法
- `XERR_STATE` — Channel 状态非法或不在调度协程中

#### 范例

[concurrency/channel_tour · 协程六](../../examples/concurrency/channel_tour/main.c) · 无限期版本命中预填 case

```c
Result = xrtChannelSelectAwait(Cases, 2u);
if ( Result.Wait == XWAIT_OK ) {
	return (ptr)(uintptr_t)(0x20 + Result.Index);
}
```


### `xrtChannelSelectAwaitFor`

在当前调度协程中挂起，直到任意 case 提交或相对期限结束。

```c
xchannelselectresult xrtChannelSelectAwaitFor(
	const xchannelcase* pCases,
	size_t iCount,
	int64 iTimeout
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pCases` | 输入 | 非空 | case 数组 |
| `iCount` | 输入 | `> 0` | case 数量 |
| `iTimeout` | 输入 | 毫秒 | 相对期限 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `Wait == XWAIT_OK` | 某 case 已提交 | — |
| `Wait == XWAIT_TIMEOUT` | 到期无 case 提交 | 不设置错误 |
| `Wait == XWAIT_ERROR` | 参数/状态错误或非协程上下文 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` / `XERR_STATE` — 同 `xrtChannelSelectAwait`

#### 范例

参见已注册的 [examples/concurrency/channel_tour/main.c](../../examples/concurrency/channel_tour/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtChannelSelectAwaitFor(Cases, 2u, INT64_C(3000));
```

## 原生对象与异步协议补充参考

拥有图引用描述实际强引用边，不是额外 pin；适配器要求精确策略身份和静止条件，只在准入成功后使用准备、接管和释放协议。普通查询与非等待拒绝须按各接口契约区分。

### `xchannelsubscribecase`

```c
typedef struct xchannelsubscribecase {
	xchannel* Channel;
	xchannelop Operation;
	ptr Value;
} xchannelsubscribecase;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Channel` | `xchannel*` | 订阅的 Channel。 |
| `Operation` | `xchannelop` | 该订阅分支的操作。 |
| `Value` | `ptr` | 该分支的值槽。 |


字段、回调签名和版本布局如上；须与本模块相应操作的所有权、静止及精确策略身份契约配对。


### `xchannelsubscribeownershipv1`

```c
typedef struct xchannelsubscribeownershipv1 {
	size_t size;
	void (*Notify)(xchannelsubscription* pSubscription, ptr pData);
	void (*Drop)(const void* pData);
	const xrtownershipops* Ops;
} xchannelsubscribeownershipv1;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 策略结构的字节大小，用于版本与形状校验。 |
| `Ops` | `const xrtownershipops*` | 精确匹配的所有权计数和追踪操作表。 |


字段、回调签名和版本布局如上；须与本模块相应操作的所有权、静止及精确策略身份契约配对。


### `xchannelsubscribepolicyv1`

```c
typedef struct xchannelsubscribepolicyv1 {
	size_t size;
	void (*Notify)(xchannelsubscription* pSubscription, ptr pData);
	void (*Drop)(const void* pData);
} xchannelsubscribepolicyv1;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 策略结构的字节大小，用于版本与形状校验。 |


字段、回调签名和版本布局如上；须与本模块相应操作的所有权、静止及精确策略身份契约配对。


### `xchannelsubscription`

```c
typedef struct xchannelsubscription xchannelsubscription;
```

字段、回调签名和版本布局如上；须与本模块相应操作的所有权、静止及精确策略身份契约配对。
### `xrtChannelSubscribeCreateOwnedV1`

创建拥有回调上下文的 Channel 订阅；成功创建后按策略管理上下文追踪和释放。

公开声明与相关策略见 [channel_subscribe.h](../../include/xrt/channel_subscribe.h)。

```c
xchannelsubscription* xrtChannelSubscribeCreateOwnedV1(const xchannelsubscribecase* pCases, size_t iCount, ptr pData, const xchannelsubscribeownershipv1* pPolicy);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pCases` | Channel 订阅分支数组。 |
| `iCount` | 条目或切片数量；对应数组必须覆盖全部条目。 |
| `pData` | 传给操作或完成回调的用户上下文；拥有权转移点按当前接口契约处理。 |
| `pPolicy` | 该操作要求的精确策略描述符；其回调与存储须覆盖受理对象的生命周期。 |


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

依照上述参数、状态和回调契约处理拒绝；需要错误详情时读取 `xrtGetError()`。条件查询与非等待接口的正常拒绝不得当作部分成功。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/channel/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtChannelSubscribeCreateV1`

All storage and case validation precede publication. No Channel operation,
callback, worker, coroutine stack or timer is started here.

公开声明与相关策略见 [channel_subscribe.h](../../include/xrt/channel_subscribe.h)。

```c
xchannelsubscription* xrtChannelSubscribeCreateV1(const xchannelsubscribecase* pCases, size_t iCount, ptr pData, const xchannelsubscribepolicyv1* pPolicy);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pCases` | Channel 订阅分支数组。 |
| `iCount` | 条目或切片数量；对应数组必须覆盖全部条目。 |
| `pData` | 传给操作或完成回调的用户上下文；拥有权转移点按当前接口契约处理。 |
| `pPolicy` | 该操作要求的精确策略描述符；其回调与存储须覆盖受理对象的生命周期。 |


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

依照上述参数、状态和回调契约处理拒绝；需要错误详情时读取 `xrtGetError()`。条件查询与非等待接口的正常拒绝不得当作部分成功。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/channel/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtChannelSubscribeDestroy`

Consume one external reference. Last release requests cancellation of a
pending operation, but does not undo a committed send/receive. Never waits
for a callback; internal dispatch credits delay physical destruction.

公开声明与相关策略见 [channel_subscribe.h](../../include/xrt/channel_subscribe.h)。

```c
void xrtChannelSubscribeDestroy(xchannelsubscription* pSubscription);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pSubscription` | Channel 订阅句柄；须按对应生命周期契约保持目标有效。 |


#### 返回值

无返回值；释放与回调顺序遵循上述契约。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/channel/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtChannelSubscribeOwnership`

Read-only physical views under independently held whole-graph freeze.
A live registration owns ONE execution credit in addition to external
handles. It is an actual pending-work root, not an incoming edge invented
for each borrowed Channel/case. No collection API cancels accepted work.
Raw-policy contexts are refused. Adapter admission matches the exact policy
identity before reading it; its Data remains independently admitted.
Active dispatch/publication refuses inspection. Clear is legal only before
Start or after completion; Finish returns the Data reference outside freeze.
Ref/Start/Stop quarantine new admission while claimed, Restore reopens it.

公开声明与相关策略见 [channel_subscribe.h](../../include/xrt/channel_subscribe.h)。

```c
xrtownershipref xrtChannelSubscribeOwnership(const xchannelsubscription* pSubscription);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pSubscription` | Channel 订阅句柄；须按对应生命周期契约保持目标有效。 |


#### 返回值

返回声明中的状态、身份或计数；枚举取值见本模块类型及稳定契约。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/channel/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtChannelSubscribeOwnershipAdapterV1`

验证物理所有权描述、精确策略身份和静止条件，成功时返回接管适配器及相应准备协议。

公开声明与相关策略见 [channel_subscribe.h](../../include/xrt/channel_subscribe.h)。

```c
const xrtownershipadapterv1* xrtChannelSubscribeOwnershipAdapterV1(xrtownershipref Reference, const xchannelsubscribeownershipv1* const* pPolicies, size_t iPolicyCount);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `Reference` | 物理对象地址及精确的 Count/Trace 操作表身份；不代表新增强引用。 |
| `pPolicies` | 允许的精确策略指针数组，与 iPolicyCount 配对。 |
| `iPolicyCount` | pPolicies 数组的条目数。 |


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

空指针表示对象、精确策略或静止条件不满足；准入拒绝不等同于系统调用失败，不得对拒绝的对象继续执行接管协议。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/channel/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtChannelSubscribeOwnershipQuiescenceV1Get`

返回该原生对象或异步结果的常驻只读策略描述符，供精确身份匹配使用。

公开声明与相关策略见 [channel_subscribe.h](../../include/xrt/channel_subscribe.h)。

```c
const xrtownershipquiescencev1* xrtChannelSubscribeOwnershipQuiescenceV1Get(void);
```

#### 参数

无参数。


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

返回库内常驻只读策略，调用本身不分配动态内存。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/channel/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtChannelSubscribeRef`

增加订阅的拥有引用，之后须配对释放。

公开声明与相关策略见 [channel_subscribe.h](../../include/xrt/channel_subscribe.h)。

```c
xchannelsubscription* xrtChannelSubscribeRef(xchannelsubscription* pSubscription);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pSubscription` | Channel 订阅句柄；须按对应生命周期契约保持目标有效。 |


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

依照上述参数、状态和回调契约处理拒绝；需要错误详情时读取 `xrtGetError()`。条件查询与非等待接口的正常拒绝不得当作部分成功。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/channel/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtChannelSubscribeResult`

false while pending; outputs remain unchanged. After Ready, copies the
immutable result and received raw pointer (NULL also is a valid message).
Output addresses are used only during this call, never retained.

公开声明与相关策略见 [channel_subscribe.h](../../include/xrt/channel_subscribe.h)。

```c
bool xrtChannelSubscribeResult(const xchannelsubscription* pSubscription, xchannelselectresult* pResult, ptr* pValue);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pSubscription` | Channel 订阅句柄；须按对应生命周期契约保持目标有效。 |
| `pResult` | 接收非等待操作状态的输出存储。 |
| `pValue` | 当前操作的动态值；接管和失败保留规则见对应接口契约。 |


#### 返回值

| 返回 | 含义 | 状态约定 |
|---|---|---|
| `true` | 操作完成或满足声明中的条件 | 按上述契约使用结果 |
| `false` | 操作拒绝或条件不成立 | 区分正常拒绝与实际错误 |


#### 错误

依照上述参数、状态和回调契约处理拒绝；需要错误详情时读取 `xrtGetError()`。条件查询与非等待接口的正常拒绝不得当作部分成功。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/channel/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtChannelSubscribeStart`

Admit once. May complete and notify inline before returning. On success no
allocation is needed to wait, wake, select, stop or unlink.

公开声明与相关策略见 [channel_subscribe.h](../../include/xrt/channel_subscribe.h)。

```c
bool xrtChannelSubscribeStart(xchannelsubscription* pSubscription);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pSubscription` | Channel 订阅句柄；须按对应生命周期契约保持目标有效。 |


#### 返回值

| 返回 | 含义 | 状态约定 |
|---|---|---|
| `true` | 操作完成或满足声明中的条件 | 按上述契约使用结果 |
| `false` | 操作拒绝或条件不成立 | 区分正常拒绝与实际错误 |


#### 错误

依照上述参数、状态和回调契约处理拒绝；需要错误详情时读取 `xrtGetError()`。条件查询与非等待接口的正常拒绝不得当作部分成功。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/channel/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtChannelSubscribeStop`

Record the first CANCELLED/TIMEOUT/ERROR stop request; true means recorded,
not that it beat a ready case. Can be requested before Start. Runtime timers
call this API: this module does not allocate a per-wait timer/worker/thread.

公开声明与相关策略见 [channel_subscribe.h](../../include/xrt/channel_subscribe.h)。

```c
bool xrtChannelSubscribeStop(xchannelsubscription* pSubscription, xwaitresult iReason);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pSubscription` | Channel 订阅句柄；须按对应生命周期契约保持目标有效。 |
| `iReason` | 取消操作的原因编号。 |


#### 返回值

| 返回 | 含义 | 状态约定 |
|---|---|---|
| `true` | 操作完成或满足声明中的条件 | 按上述契约使用结果 |
| `false` | 操作拒绝或条件不成立 | 区分正常拒绝与实际错误 |


#### 错误

依照上述参数、状态和回调契约处理拒绝；需要错误详情时读取 `xrtGetError()`。条件查询与非等待接口的正常拒绝不得当作部分成功。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/channel/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。
