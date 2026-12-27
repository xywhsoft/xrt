# 任务与任务池

任务层把阻塞工作、Future 结果、结构化错误、取消和资源所有权组合成独立于网络的并发契约。`xfuture` 就是任务句柄，不再额外维护一套任务状态对象。

## 类型与常量

### `xtaskoutcome`

任务过程必须显式说明成功、失败或协作取消，避免依赖残留错误状态。

```c
typedef enum xtaskoutcome {
	XTASK_SUCCESS = 0,
	XTASK_FAILED = 1,
	XTASK_CANCELLED = 2
} xtaskoutcome;
```

| 值 | 语义 |
|---|---|
| `XTASK_SUCCESS` | SUCCESS |
| `XTASK_FAILED` | 已失败 |
| `XTASK_CANCELLED` | 已取消 |


### `xtaskvalue`

成功结果可以借用值，也可以把值及其析构过程转移给 Future。

```c
typedef struct xtaskvalue {
	ptr Value;
	xfuturefreeproc Destroy;
	ptr DestroyData;
} xtaskvalue;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Value` | `ptr` | 值 |
| `Destroy` | `xfuturefreeproc` | Destroy |
| `DestroyData` | `ptr` | DestroyData |


### `xtaskargs`

提交参数控制父取消关系及任务数据在受理后的释放方式。

```c
typedef struct xtaskargs {
	xcancel* Cancel;
	xfuturefreeproc Destroy;
	ptr DestroyData;
} xtaskargs;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Cancel` | `xcancel*` | 取消令牌 |
| `Destroy` | `xfuturefreeproc` | Destroy |
| `DestroyData` | `ptr` | DestroyData |


### `xtaskgroupconfig`

全零配置表示不限活动项数量、不自动取消兄弟项且使用独立取消源。

```c
typedef struct xtaskgroupconfig {
	xcancel* Cancel;
	size_t Limit;
	uint32 CancelOn;
} xtaskgroupconfig;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Cancel` | `xcancel*` | 取消令牌 |
| `Limit` | `size_t` | 上限 |
| `CancelOn` | `uint32` | CancelOn |


### `xtaskgroupstats`

任务组统计保留全部历史终态计数，但只为当前活动项占用节点内存。

```c
typedef struct xtaskgroupstats {
	size_t Active;
	uint64 Added;
	uint64 Completed;
	uint64 Succeeded;
	uint64 Failed;
	uint64 Cancelled;
	uint64 Closed;
	uint64 Rejected;
	size_t FirstIndex;
	xfuturestate FirstState;
	bool Accepting;
	bool Cancelling;
} xtaskgroupstats;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Active` | `size_t` | Active |
| `Added` | `uint64` | Added |
| `Completed` | `uint64` | Completed |
| `Succeeded` | `uint64` | Succeeded |
| `Failed` | `uint64` | Failed |
| `Cancelled` | `uint64` | Cancelled |
| `Closed` | `uint64` | Closed |
| `Rejected` | `uint64` | Rejected |
| `FirstIndex` | `size_t` | FirstIndex |
| `FirstState` | `xfuturestate` | FirstState |
| `Accepting` | `bool` | Accepting |
| `Cancelling` | `bool` | Cancelling |


### `xtaskpoolconfig`

全零配置使用逻辑处理器数量、默认队列上限和平台默认线程栈。

```c
typedef struct xtaskpoolconfig {
	uint32 Threads;
	size_t QueueLimit;
	size_t StackSize;
} xtaskpoolconfig;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Threads` | `uint32` | 线程数 |
| `QueueLimit` | `size_t` | QueueLimit |
| `StackSize` | `size_t` | 栈大小 |


### `xtaskpoolstats`

统计快照区分瞬时负载、终态分布、拒绝量和生命周期状态。

```c
typedef struct xtaskpoolstats {
	uint32 Threads;
	size_t QueueLimit;
	size_t Queued;
	size_t Running;
	uint64 Submitted;
	uint64 Completed;
	uint64 Succeeded;
	uint64 Failed;
	uint64 Cancelled;
	uint64 Rejected;
	bool Closed;
	bool Cancelling;
} xtaskpoolstats;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Threads` | `uint32` | 线程数 |
| `QueueLimit` | `size_t` | QueueLimit |
| `Queued` | `size_t` | Queued |
| `Running` | `size_t` | Running |
| `Submitted` | `uint64` | Submitted |
| `Completed` | `uint64` | Completed |
| `Succeeded` | `uint64` | Succeeded |
| `Failed` | `uint64` | Failed |
| `Cancelled` | `uint64` | Cancelled |
| `Rejected` | `uint64` | Rejected |
| `Closed` | `bool` | Closed |
| `Cancelling` | `bool` | Cancelling |


### `xtaskgroup`

任务组跟踪一组 Future，并在关闭且全部完成后发布唯一 Done Future。

```c
typedef struct xtaskgroup xtaskgroup;
```

不透明句柄或别名；生命周期与所有权见各使用方 API 节。


### `xtaskpool`

任务池对外保持不透明；销毁期间调用方必须停止其他并发访问。

```c
typedef struct xtaskpool xtaskpool;
```

不透明句柄或别名；生命周期与所有权见各使用方 API 节。


### `xtaskproc`

任务过程借用取消令牌，并把成功值写入预先清零的结果结构。

```c
typedef xtaskoutcome (*xtaskproc)(
	xcancel* pCancel,
	ptr pData,
	xtaskvalue* pResult
);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


### `xtaskgroupstartproc`

Future 启动器同步返回一个新引用，返回空时保留自己的结构化错误。

```c
typedef xfuture* (*xtaskgroupstartproc)(ptr pData);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


### `xtasknetproc`

网络任务过程额外借用亲和 Worker，并复用任务核心的取消和结果合同。

```c
typedef xtaskoutcome (*xtasknetproc)(
	xnetworker* pWorker,
	xcancel* pCancel,
	ptr pData,
	xtaskvalue* pResult
);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


## 裁剪

- `XRT_FEATURE_TASK`：任务过程、显式结果和内部执行生命周期，依赖 Future 与临时内存。
- `XRT_FEATURE_TASK_GROUP`：结构化 Future 作用域、嵌套组与结果统计，只依赖 Future。
- `XRT_FEATURE_TASK_POOL`：有界原生线程池，依赖任务核心与线程。
- `XRT_FEATURE_TASK_GROUP_POOL`：任务组与有界任务池的原子提交便利层，只在两者同时启用时引入。
- `XRT_FEATURE_TASK_COROUTINE`：协程调度任务，依赖任务核心与协程调度器。
- `XRT_FEATURE_TASK_GROUP_COROUTINE`：任务组与协程任务的原子提交便利层。
- `XRT_FEATURE_TASK_NET`：Engine 亲和任务与延迟任务，依赖任务核心和网络 Engine。
- `XRT_FEATURE_TASK_GROUP_NET`：任务组与网络任务的原子提交便利层。

只使用 Future/Promise 时不需要引入任务池；网络引擎、协程调度器和用户执行器也可以复用任务核心，而不依赖线程池。

## 任务结果

`xtaskproc` 接收借用的 `xcancel`、用户数据和预先清零的 `xtaskvalue`，并显式返回 `xtaskoutcome`：

- `XTASK_SUCCESS`：Future 进入 `XFUTURE_RESOLVED`。
- `XTASK_FAILED`：Future 进入 `XFUTURE_FAILED`，保存当前结构化错误；没有错误时运行库使用 `XERR_INTERNAL`。
- `XTASK_CANCELLED`：Future 进入 `XFUTURE_CANCELLED`。

成功值默认是借用值。设置 `xtaskvalue.Destroy` 后，值和析构过程转移给 Future，并在最后一个 Future 引用释放时销毁。失败、取消或完成冲突时，尚未转移的 owned 值由任务运行库销毁。

任务过程返回值是最终结果。取消请求只表示协作意图：过程观察并处理取消后仍可明确返回成功；只有返回 `XTASK_CANCELLED` 或执行前已经取消时，Future 才进入取消终态。

## 执行上下文

每个任务绑定独立的错误上下文和临时 arena：

- 前一个任务遗留的错误不会污染后一个任务。
- `xrtTempCurrent` 和 `xrtTemp` 只在当前任务生命周期内有效。
- 任务返回后，临时内存整体释放，不能作为 Future 结果返回。
- 任务数据析构也在该隔离上下文内执行。

## 数据所有权

`xtaskargs.Destroy` 描述任务数据在受理后的析构方式：

- 任一种提交函数成功后，执行器取得数据所有权；执行、跳过或取消后恰好析构一次。
- 提交因 OOM、队列已满、等待超时、等待取消或任务池关闭而失败时，调用方仍持有数据，析构过程不会执行。
- 数据析构发生在任务过程返回后、Future 终态发布前，因此观察到终态时任务上下文已经完成回收。结果若借用任务数据，不能同时配置数据析构；需要长期保存时应把结果所有权转移给 Future。

`xtaskargs.Cancel` 是可空父令牌。任务使用自己的子令牌，因此任务取消不会反向取消父作用域，而父取消会传播到任务。

## 结构化任务组

`xtaskgroup` 可以跟踪任务 Future、网络 Future 或用户 Promise，不要求源来自某一种执行器。它只为当前活动项保留一个监听节点和源引用，项进入终态后立即摘除并释放，因此内存占用与并发量相关，不随历史任务总数增长。

```c
xtaskgroup* pGroup = xrtTaskGroupCreate(NULL);
xrtTaskGroupAdd(pGroup, pFuture);
xrtTaskGroupWait(pGroup);
```

已有 Future 使用 `xrtTaskGroupAdd`。需要先启动异步操作再返回 Future 时，使用 `xrtTaskGroupStart` 和同步启动器 `xtaskgroupstartproc`：运行库先预留活动槽位，预留成功后才调用启动器，随后把返回的 Future 提交到同一槽位。关闭、活动上限、预留 OOM 或启动失败都不会留下已经启动却未登记的操作；关闭和取消发生在启动器执行期间时，组 Done Future 会等待预留完成，取消还会在 Future 提交后补发。

```c
xfuture* pFuture = xrtTaskGroupStart(pGroup, startRequest, pRequest);
```

生命周期语义保持单一口径：

- `xrtTaskGroupClose` 停止接纳新项，让当前项自然结束；重复关闭返回 `false`。
- `xrtTaskGroupCancel` 同时关闭组，并向当前项发出协作取消请求；源生产端仍决定各自最终状态。
- `xrtTaskGroupFuture` 返回稳定的 Done Future。只有组已关闭且活动项归零时，它才成功完成；子项失败不会被冒充为 Done Future 自身失败。
- `xrtTaskGroupWait`、`xrtTaskGroupWaitFor`、`xrtTaskGroupWaitFor` 和 `xrtTaskGroupWaitForCancel` 会先关闭组，再复用 Future 的统一等待语义。
- `xrtTaskGroupCancelToken` 返回组取消令牌的新增引用，调用方负责释放。
- `xrtTaskGroupDestroy` 会关闭并取消仍活动的项，但不伪造完成；活动监听持有内部引用，允许源稍后安全确认终态并完成延迟回收。

`xtaskgroupconfig.Limit` 是活动项硬上限，达到上限时 Add 返回 `XERR_AGAIN`；完成项立即释放槽位。`CancelOn` 可以组合 `XRT_TASK_GROUP_CANCEL_ON_FAILED`、`XRT_TASK_GROUP_CANCEL_ON_CANCELLED` 和 `XRT_TASK_GROUP_CANCEL_ON_CLOSED`，在指定异常出现后关闭组并取消仍活动的兄弟项。`XRT_TASK_GROUP_CANCEL_ON_STOPPED` 表示三者合集。默认值为零，即收集全部结果而不自动取消。

`xrtTaskGroupChild` 创建由父组跟踪的嵌套作用域。父 `Close` 只关闭子组并等待叶任务自然结束；父 `Cancel` 才向子组和叶任务传播取消。这样正常作用域退出与异常停止不会混为同一行为。

`xrtTaskGroupGet` 把活动数、受理数、完成数、成功/失败/取消/关闭数、拒绝数和首个非成功槽位写入 `xtaskgroupstats`。`xrtTaskGroupError` 借用首个失败项的结构化错误。组排空后满足：

```text
Completed = Succeeded + Failed + Cancelled + Closed
Added = Completed
```

### `xrtTaskGroupCreate`

创建结构化任务组；配置为空时使用全零默认值。

```c
xtaskgroup* xrtTaskGroupCreate(const xtaskgroupconfig* pConfig)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pConfig` | 输入 | 允许空 | 组配置，空 = 默认 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务组（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 创建任务组

```c
	pGroup = xrtTaskGroupCreate(&GroupConfig);
```


### `xrtTaskGroupChild`

创建由父组跟踪的子组；父关闭时关闭子组，父取消时取消子组。

```c
xtaskgroup* xrtTaskGroupChild(xtaskgroup* pParent, const xtaskgroupconfig* pConfig)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pParent` | 输入 | 非空 | 父组 |
| `pConfig` | 输入 | 允许空 | 组配置，空 = 默认 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 子组 | — |
| `NULL` | 创建失败 | `XERR_ARGUMENT` 等 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task_group_scope](../../examples/concurrency/task_group_scope/main.c) · 创建子组

```c
	pChild = xrtTaskGroupChild(pParent, NULL);
```


### `xrtTaskGroupAdd`

跟踪一个 Future；成功时组保留到该 Future 终态为止的引用。

```c
bool xrtTaskGroupAdd(xtaskgroup* pGroup, xfuture* pFuture)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |
| `pFuture` | 输入 | 非空 | 要跟踪的 Future |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已纳入跟踪 | — |
| `false` | 失败 | `XERR_ARGUMENT` / `XERR_CLOSED` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_STATE` — 组已进入完成路径

#### 范例

[task_group_scope](../../examples/concurrency/task_group_scope/main.c) · 跟踪 Future

```c
		!xrtTaskGroupAdd(pChild, pLeaf) ) {
```


### `xrtTaskGroupStart`

先预留组槽位，再同步启动并跟踪 Future；失败时不会留下未登记操作。

```c
xfuture* xrtTaskGroupStart(xtaskgroup* pGroup, xtaskgroupstartproc pProc, ptr pData)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |
| `pProc` | 输入 | 非空 | 启动过程 |
| `pData` | 输入 | 任意值 | 过程数据 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 同步启动

```c
			xfuture* pStarted = xrtTaskGroupStart(pGroup,
				exampleStarter, pPool2);
```


### `xrtTaskGroupFuture`

返回增加引用后的 Done Future；它在组关闭且活动项归零时成功完成。

```c
xfuture* xrtTaskGroupFuture(const xtaskgroup* pGroup)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | Done Future 新引用，用后释放 | — |
| `NULL` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[task_group_scope](../../examples/concurrency/task_group_scope/main.c) · Done Future

```c
	pDone = xrtTaskGroupFuture(pParent);
```


### `xrtTaskGroupClose`

停止接纳新项，并让当前项及子组自然结束。

```c
bool xrtTaskGroupClose(xtaskgroup* pGroup)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已关闭 | — |
| `false` | 参数或状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 组已销毁

#### 范例

[task](../../examples/network/task/main.c) · 关闭

```c
			!xrtTaskGroupClose(pGroup) ||
```


### `xrtTaskGroupCancel`

停止接纳新项，并向当前项及子组发出协作取消请求。

```c
bool xrtTaskGroupCancel(xtaskgroup* pGroup)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 请求已发出 | — |
| `false` | 参数或状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 组已销毁

#### 范例

[task_group_scope](../../examples/concurrency/task_group_scope/main.c) · 取消

```c
	if ( !xrtTaskGroupCancel(pParent) ||
		!xrtCancelRequested(pLeafCancel) ||
		!xrtPromiseCancel(pLeafPromise) ||
		(xrtFutureWait(pDone) != XWAIT_OK) ) {
```


### `xrtTaskGroupCancelToken`

返回增加引用后的组取消令牌。

```c
xcancel* xrtTaskGroupCancelToken(const xtaskgroup* pGroup)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 取消令牌新引用，用后 `xrtCancelDestroy` | — |
| `NULL` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 组取消令牌

```c
		if ( (xrtTaskGroupCancelToken(pGroup) == NULL) ) {
```


### `xrtTaskGroupGet`

复制当前负载、累计结果、首个异常槽位和生命周期状态。

```c
bool xrtTaskGroupGet(const xtaskgroup* pGroup, xtaskgroupstats* pStats)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |
| `pStats` | 输出 | 非空 | 接收统计快照 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 快照已写出 | — |
| `false` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[task_group_scope](../../examples/concurrency/task_group_scope/main.c) · 组统计

```c
		!xrtTaskGroupGet(pParent, &tStats) ) {
```


### `xrtTaskGroupError`

返回首个失败项的借用结构化错误；任务组存活期间保持有效。

```c
const xerror* xrtTaskGroupError(const xtaskgroup* pGroup)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 错误借用 | — |
| `NULL` | 尚无失败项 | 不设错误 |

#### 错误

- 尚无失败项返回 `NULL` 且不设置错误；句柄为空 `XERR_ARGUMENT`

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 首个异常

```c
		pError = xrtTaskGroupError(pGroup);
```


### `xrtTaskGroupWait`

关闭任务组并等待全部当前项进入终态。

```c
xwaitresult xrtTaskGroupWait(xtaskgroup* pGroup)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 全部项进入终态 | — |
| `XWAIT_TIMEOUT` | 期限或截止时间先到达 | 不设错误 |
| `XWAIT_CANCELLED` | 调用方取消触发 | 不设错误 |
| `XWAIT_ERROR` | 参数或状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 组已销毁

#### 范例

[task_group_pool](../../examples/concurrency/task_group_pool/main.c) · 关闭并等待

```c
	if ( xrtTaskGroupWait(pGroup) != XWAIT_OK ) {
```


### `xrtTaskGroupWaitFor`

关闭任务组并在相对毫秒数内等待全部当前项。

```c
xwaitresult xrtTaskGroupWaitFor(xtaskgroup* pGroup, int64 iTimeout)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |
| `iTimeout` | 输入 | — | 相对毫秒数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 全部项进入终态 | — |
| `XWAIT_TIMEOUT` | 期限或截止时间先到达 | 不设错误 |
| `XWAIT_CANCELLED` | 调用方取消触发 | 不设错误 |
| `XWAIT_ERROR` | 参数或状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 组已销毁

#### 范例

参见已注册的 [examples/network/task/main.c](../../examples/network/task/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtTaskGroupWaitFor(pGroup, 3000)
```
### `xrtTaskGroupWaitForCancel`

关闭任务组，并等待组完成、截止时间或调用方取消中的首个事件。

```c
xwaitresult xrtTaskGroupWaitForCancel(xtaskgroup* pGroup, int64 iTimeout, xcancel* pCancel)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |
| `iTimeout` | 输入 | — | 单调时钟截止时间 |
| `pCancel` | 输入 | 允许空 | 调用方取消令牌 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 全部项进入终态 | — |
| `XWAIT_TIMEOUT` | 期限或截止时间先到达 | 不设错误 |
| `XWAIT_CANCELLED` | 调用方取消触发 | 不设错误 |
| `XWAIT_ERROR` | 参数或状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 组已销毁

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 关闭并可取消等待

```c
			(xrtTaskGroupWaitForCancel(pGroup,
				EXAMPLE_TIMEOUT_MS,
				pCancel) != XWAIT_OK) ) {
```


### `xrtTaskGroupOwnership`

```c
xrtownershipref xrtTaskGroupOwnership(const xtaskgroup* pGroup);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pGroup` | 任务组句柄；调用方须按相应生命周期契约保持目标有效。 |


#### 返回值

返回声明中的状态、身份或计数；枚举取值见本模块类型及稳定契约。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/task_tour/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。



借用的物理拥有图视图。调用方必须保证全图冻结及相关代码驻留；
视图不增加引用，不授予循环收集或代码卸载权限。启动槽仍处于
预留状态、组回调仍在运行时拒绝 Count，并保持输出槽不变。

组持有 Cancel、owned Watch、完成 Future、尚未交付的 Promise、
首个失败 Error，以及每个活动项的独立引用。Future 与 Promise
是同一物理端点上的两个真实强槽，必须分别 Trace。活动项持有
所属组、可选子组和源 Future；源 Future 注册又持有活动项。
活动链表引用与注册引用独立计数。链表前后链接和传播快照链接
只借用节点存储，快照期间的临时引用仍保留在真实计数中。

空组的典型图为五节点七条边；只有调用方组引用是外部根。添加一个
由调用方保留 Future 和 Promise 的待决源后为八节点十二条边；
外部根还包括源端点。完成摘链、关闭和公开 Destroy 都按实际槽
释放引用，不使用根折扣或合成计数。

### `xrtTaskGroupWatchPolicyV1Get`

```c
const xfuturewatchownershipv1* xrtTaskGroupWatchPolicyV1Get(void);
```

#### 参数

无参数。


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

返回库内常驻只读策略，调用本身不分配动态内存。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/task_tour/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。



返回活动项完成注册的借用、不可变常驻策略。Data 是实际引用计数
活动项，其 Count 和 Trace 描述该项而不是所属组的替代身份。
只有认可完整生命周期协议的调用方才能将策略身份加入白名单；
单独认可它不能代替组和子节点的独立准入。

### `xrtTaskGroupCancelPolicyV1Get`

```c
const xcancelwatchownershipv1* xrtTaskGroupCancelPolicyV1Get(void);
```

#### 参数

无参数。


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

返回库内常驻只读策略，调用本身不分配动态内存。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/task_tour/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。



返回组取消观察者的借用、不可变常驻 owned 策略。Watch 真实持有
一份组引用；Notify 在短 mutation 之外执行，组自行标记传播在途
并在短 scope 内完成边转换。公开 Destroy 先移走自己的 Watch
槽，再在锁外 Unwatch；已开始的回调或派发退出后才归还 Data 引用。
组剩余活动项仍保持自身的组引用，不把取消请求当作任务终态。

可执行合同见
[任务组物理图测试](../../tests/concurrency/test_task_group_graph.c)。
视图本身不授予生命周期权限；完整的 Clear 后退役须使用下一节
适配器，并独立接通所有传递节点的相同代际协议。

### `xrtTaskGroupOwnershipAdapterV1`

```c
const xrtownershipadapterv1* xrtTaskGroupOwnershipAdapterV1(
    xrtownershipref Reference, const xrtownershipfinishv1** ppCompletion);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `Reference` | 借用的物理对象与精确 Count/Trace 操作表身份；不增加普通拥有引用。 |
| `ppCompletion` | 用于接收完成对象或任务组条目的输出指针。 |


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

空指针表示对象、精确策略或静止条件不满足；准入拒绝不等同于系统调用失败，不得对拒绝的对象继续执行接管协议。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/task_tour/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。



按精确原生身份查询组或真实活动项的生命周期适配器。全图冻结中
拒绝预留启动、在途回调、已退役和未知节点；拒绝不修改输出槽。
Hold 和 Drop 对应实际引用，不调用公开 Destroy 来提前关闭或取消。
Claim 不改变语义状态，Clear 前 Restore 保持原有取消和完成行为。

全部语义终结必须先完成，再全局 Clear。Clear 保留所有物理槽，
标记退役并阻止公开方法重新取得拥有值。配套的 mandatory completion
在冻结和 mutation 之外执行：组归还活动链表的引用，消费自己的
取消注册权，再释放端点等强槽；活动项自行解绑 Future 完成注册，
归还独立的注册引用、可选子组、源 Future 和所属组引用。所有节点
的实际计划引用必须保留到全部 Step 返回 READY。

如果完成 Future 单独被外部持有，它不随组 Clear，组完成职责仍
正常 resolve 该端点；不能把外部端点静默丢弃或改为 CLOSED。
已 Clear 组的公开 Destroy 只归还调用方的真实组引用，不重复触发
关闭或取消。链表和注册职责分别归还，允许组、活动项、Future 和
取消节点的完成顺序交错。READY 可重复确认，FAILED 不能靠缺少
错误对象判成成功。

须与 Future V5、Cancel Watch V2、Token V3 和真正的强槽拥有者
配套，不能将旧准备协议与新完成协议混用。完整可执行合同见
[TaskGroup 退役测试](../../tests/concurrency/test_task_group_retirement.c)，
包括真实外部根、嵌套组、64 种顺序、中止恢复与无分配清理。

### `xrtTaskGroupDestroy`

关闭并取消仍活动的项，随后以延迟回收方式释放任务组。

```c
void xrtTaskGroupDestroy(xtaskgroup* pGroup)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 允许空 | 空 = 空操作 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 已销毁 | — |

#### 错误

- 无 — 销毁不失败

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 销毁

```c
	xrtTaskGroupDestroy(pGroup);
```


## 有界任务池

`xrtTaskPoolCreate` 接受可空配置。全零字段分别表示逻辑处理器数量、`XRT_TASK_POOL_QUEUE_LIMIT_DEFAULT` 指定的默认队列上限 `1024` 和平台默认线程栈。线程数最大值由 `XRT_TASK_POOL_THREAD_LIMIT` 指定，当前为 `256`。

队列上限只统计尚未开始运行的任务。达到上限时，提交会先回收已经请求取消的排队任务，包括经父令牌取消的任务。队列持续满载时，运行库可以复用上次检查结果。任务出队或相关令牌取消后，下次满载提交会重新检查。

仍无可用槽位时，调用方可以选择立即返回或等待背压解除：

- `xrtTaskSubmit`：立即尝试。若可在创建作业前确认队列已满且没有可回收的槽位，直接返回空并设置 `XERR_AGAIN`。传入的任务已请求取消时，仍受理并返回取消态 Future。
- `xrtTaskSubmitWait`：一直等待槽位。
- `xrtTaskSubmitFor`：在相对毫秒数内等待槽位。
- `xrtTaskSubmitFor`：等待到指定单调时钟截止时间。
- `xrtTaskSubmitForCancel`：同时等待槽位、截止时间或调用方取消。

槽位已经可用时，受理成功优先于同时到达的超时或等待取消。等待调用尚未受理任务时，超时设置 `XERR_TIMEOUT`，调用方取消设置 `XERR_CANCELLED`，任务池关闭设置 `XERR_CLOSED`。关闭和整体取消都会唤醒全部容量等待者。

`xrtTaskSubmitForCancel` 的取消令牌只约束当前容量等待，不会成为任务的父令牌，也不会取消已经受理的任务。任务执行期取消必须通过 `xtaskargs.Cancel` 或 `xrtFutureCancel` 表达。任务池工作线程可以在槽位立即可用时提交到所属池，但队列已满时不得等待自身释放槽位，运行库返回 `XERR_STATE`，从契约上阻止自锁。

生命周期分为：

- 打开：接收任务。
- `xrtTaskPoolClose`：停止接收普通任务，排空已受理任务；工作线程保持休眠，继续服务运行库已经接管资源的 finalizer。
- `xrtTaskPoolCancel`：停止接收普通任务，取消排队任务，并向运行任务发出协作取消请求；资源回收过程不会被取消。
- `xrtTaskPoolDestroy`：等待普通任务和资源回收过程全部结束，再终止工作线程并释放任务池。

`xrtTaskPoolWait`、`xrtTaskPoolWaitFor`、`xrtTaskPoolWaitFor` 和 `xrtTaskPoolWaitForCancel` 只接受已经关闭的池。`xrtTaskPoolWaitForCancel` 的令牌只中止调用方等待，不改变池或池内任务状态；池已经排空时完成优先于同时到达的超时或取消。任务池自己的工作线程不能等待或销毁所属池，否则返回 `XERR_STATE`。`xrtTaskPoolDestroy` 默认关闭并自然排空；需要快速停止时先调用 `xrtTaskPoolCancel`。

内部资源回收通道只接收已经由运行库受理的资源，节点嵌入资源对象，不发生投递分配，也不占用 `QueueLimit`。它不是第二条用户任务队列，公共代码不能用它绕过背压。

销毁期间，调用方必须保证没有其他线程继续调用该任务池，并且所有绑定该池的异步资源都已经进入关闭流程。Future 生命周期独立于任务池，池销毁后，调用方已经持有的 Future 仍然有效。

### `xrtTaskPoolCreate`

创建有界工作线程池；配置为空或字段为零时使用对应默认值。

```c
xtaskpool* xrtTaskPoolCreate(const xtaskpoolconfig* pConfig)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pConfig` | 输入 | 允许空 | 池配置，空/零字段 = 默认 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务池 | — |
| `NULL` | 创建失败 | `XERR_ARGUMENT` 等 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_RANGE` — 容量或线程数字段越界
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 创建任务池

```c
	pPool = xrtTaskPoolCreate(&PoolConfig);
```


### `xrtTaskSubmit`

提交任务并返回其 Future；失败时任务数据所有权仍属于调用方。

```c
xfuture* xrtTaskSubmit(xtaskpool* pPool, xtaskproc pProc, ptr pData, const xtaskargs* pArgs)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPool` | 输入 | 非空 | 目标任务池 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_AGAIN` — 队列已满
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 提交

```c
	return xrtTaskSubmit((xtaskpool*)pData, exampleTask, NULL,
		NULL);
```


### `xrtTaskSubmitTraced`

```c
xfuture* xrtTaskSubmitTraced(xtaskpool* pPool, xtaskproc pProc, ptr pData, const xtaskargs* pArgs, xfutureownershiptrace pResultTrace);
```

Submit with an immutable ownership adapter for successful owned results.
pResultTrace is required and describes exactly the Value/DestroyData slots
released by xtaskvalue.Destroy. It is installed before the job is visible
to workers and published atomically with the result. Borrowed results and
failed/cancelled tasks have no result adapter. Submission failure consumes
no task data. This additive API does not change xtaskargs/xtaskvalue ABI.
The adapter/destructor must remain resident for the result lifetime; this
does not describe pending jobs or establish graph quiescence/code pinning.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pPool` | `xtaskpool*` | 借用的任务池；提交失败不消费任务数据。 |
| `pProc` | `xtaskproc` | 任务入口；代码在任务和结果清理结束前保持可调用。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pArgs` | `const xtaskargs*` | 任务参数与输入清理规则。 |
| `pResultTrace` | `xfutureownershiptrace` | 成功拥有型任务结果的真实所有权边枚举回调。 |

#### 返回值

成功交付调用方拥有的 Future 引用；提交或准备失败返回 NULL，尚未接受的数据仍归调用方。

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/task_tour/main.c](../../examples/concurrency/task_tour/main.c)，结合本节参数和生存期规则使用。



### `xrtTaskSubmitWait`

等待任务池出现队列槽位后提交；任务池工作线程不得阻塞等待所属池。

```c
xfuture* xrtTaskSubmitWait(xtaskpool* pPool, xtaskproc pProc, ptr pData, const xtaskargs* pArgs)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPool` | 输入 | 非空 | 目标任务池 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_STATE` — 在所属池工作线程内阻塞等待
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 等待槽位提交

```c
		((arrFutures[0] = xrtTaskSubmitWait(pPool, exampleTask,
			NULL, NULL)) == NULL) ||
```


### `xrtTaskSubmitFor`

在相对毫秒数内等待任务池出现队列槽位并提交。

```c
xfuture* xrtTaskSubmitFor(xtaskpool* pPool, xtaskproc pProc, ptr pData, const xtaskargs* pArgs, int64 iTimeout)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPool` | 输入 | 非空 | 目标任务池 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数 |
| `iTimeout` | 输入 | — | 相对毫秒数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_TIMEOUT` — 槽位等待超时
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 限时槽位提交

```c
		((arrFutures[1] = xrtTaskSubmitFor(pPool, exampleTask,
			NULL, NULL, EXAMPLE_TIMEOUT_MS)) == NULL) ||
```


### `xrtTaskSubmitForCancel`

等待槽位、截止时间或调用方取消；等待取消不取消已经受理的任务。

```c
xfuture* xrtTaskSubmitForCancel(xtaskpool* pPool, xtaskproc pProc, ptr pData, const xtaskargs* pArgs, int64 iTimeout, xcancel* pCancel)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPool` | 输入 | 非空 | 目标任务池 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数 |
| `iTimeout` | 输入 | — | 单调时钟截止时间 |
| `pCancel` | 输入 | 允许空 | 调用方取消令牌 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_TIMEOUT` — 槽位等待超时
- `XERR_CANCELLED` — 等待被取消，任务未受理
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 可取消槽位提交

```c
		((arrFutures[4] = xrtTaskSubmitForCancel(pPool,
			exampleTask, NULL, NULL,
			EXAMPLE_TIMEOUT_MS,
			pCancel)) == NULL) ) {
```


### `xrtTaskPoolClose`

停止接收普通任务，并让已经受理的任务与内部资源回收过程自然排空。

```c
bool xrtTaskPoolClose(xtaskpool* pPool)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPool` | 输入 | 非空 | 目标任务池 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已关闭 | — |
| `false` | 参数或状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 池已销毁

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 关闭

```c
	if ( !xrtTaskPoolClose(pPool) ||
		(xrtTaskPoolWaitFor(pPool, EXAMPLE_TIMEOUT_MS) !=
			XWAIT_OK) ||
		!xrtTaskPoolGet(pPool, &Stats) ||
		(Stats.Completed < 5u) ||
		(Stats.Succeeded < 5u) ||
		!Stats.Closed ) {
```


### `xrtTaskPoolCancel`

停止接收新任务，取消排队任务并请求运行任务协作取消。

```c
bool xrtTaskPoolCancel(xtaskpool* pPool)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPool` | 输入 | 非空 | 目标任务池 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 请求已发出 | — |
| `false` | 参数或状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 池已销毁

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 取消

```c
if ( !xrtTaskPoolCancel(pFullPool) ) goto Cleanup;
```


### `xrtTaskPoolWait`

等待已关闭任务池中的全部受理任务进入终态。

```c
xwaitresult xrtTaskPoolWait(xtaskpool* pPool)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPool` | 输入 | 非空 | 目标任务池 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 全部项进入终态 | — |
| `XWAIT_TIMEOUT` | 期限或截止时间先到达 | 不设错误 |
| `XWAIT_CANCELLED` | 调用方取消触发 | 不设错误 |
| `XWAIT_ERROR` | 参数或状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 池未关闭或已销毁

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 等待排空

```c
		(void)xrtTaskPoolWait(pFullPool);
```


### `xrtTaskPoolWaitFor`

在相对毫秒数内等待已关闭任务池排空。

```c
xwaitresult xrtTaskPoolWaitFor(xtaskpool* pPool, int64 iTimeout)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPool` | 输入 | 非空 | 目标任务池 |
| `iTimeout` | 输入 | — | 相对毫秒数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 全部项进入终态 | — |
| `XWAIT_TIMEOUT` | 期限或截止时间先到达 | 不设错误 |
| `XWAIT_CANCELLED` | 调用方取消触发 | 不设错误 |
| `XWAIT_ERROR` | 参数或状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 池未关闭或已销毁

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 限时等待排空

```c
		(xrtTaskPoolWaitFor(pPool, EXAMPLE_TIMEOUT_MS) !=
			XWAIT_OK) ||
```


### `xrtTaskPoolWaitForCancel`

等待池排空、截止时间或调用方取消中的首个事件。

```c
xwaitresult xrtTaskPoolWaitForCancel(xtaskpool* pPool, int64 iTimeout, xcancel* pCancel)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPool` | 输入 | 非空 | 目标任务池 |
| `iTimeout` | 输入 | — | 单调时钟截止时间 |
| `pCancel` | 输入 | 允许空 | 调用方取消令牌 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 全部项进入终态 | — |
| `XWAIT_TIMEOUT` | 期限或截止时间先到达 | 不设错误 |
| `XWAIT_CANCELLED` | 调用方取消触发 | 不设错误 |
| `XWAIT_ERROR` | 参数或状态非法 | `XERR_ARGUMENT` / `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 池未关闭或已销毁

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 可取消等待排空

```c
			xwaitresult iWait = xrtTaskPoolWaitForCancel(
				pFullPool,
				EXAMPLE_TIMEOUT_MS,
				pCancel);
```


### `xrtTaskPoolGet`

复制任务池统计快照。

```c
bool xrtTaskPoolGet(const xtaskpool* pPool, xtaskpoolstats* pStats)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPool` | 输入 | 非空 | 目标任务池 |
| `pStats` | 输出 | 非空 | 接收统计快照 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 快照已写出 | — |
| `false` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 池统计

```c
		!xrtTaskPoolGet(pPool, &Stats) ||
```


### `xrtTaskPoolDestroy`

关闭、排空、终止工作线程并释放任务池；工作线程不能销毁自身所属的池。

```c
bool xrtTaskPoolDestroy(xtaskpool* pPool)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPool` | 输入 | 非空 | 目标任务池 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已销毁 | — |
| `false` | 工作线程自销毁或状态非法 | `XERR_STATE` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_STATE` — 在所属池工作线程内调用或池状态非法

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 销毁

```c
		xrtTaskPoolDestroy(pPool2);
```


## 任务组与任务池

`XRT_FEATURE_TASK_GROUP_POOL` 提供原子组合入口，避免先调用任务池、再调用 `xrtTaskGroupAdd` 时在两步之间关闭任务组：

- `xrtTaskGroupSubmit`：立即尝试任务池提交。
- `xrtTaskGroupSubmitWait`：永久等待任务池槽位。
- `xrtTaskGroupSubmitFor`：在相对毫秒数内等待。
- `xrtTaskGroupSubmitFor`：等待到单调时钟截止时间。
- `xrtTaskGroupSubmitForCancel`：再叠加调用方取消。

可等待版本会自动把组取消合并到容量等待。组在任务尚未受理时取消，提交返回 `XERR_CANCELLED`、组预留回滚且数据仍归调用方；任务已经受理时，Future 正常纳入组并收到协作取消请求。正常 `Close` 不取消容量等待，因为 Close 的含义是停止新增预留并自然等待已经预留的操作。

### `xrtTaskGroupSubmit`

立即向任务池提交并原子纳入组；队列已满时完整回滚组预留。

```c
xfuture* xrtTaskGroupSubmit(xtaskgroup* pGroup, xtaskpool* pPool, xtaskproc pProc, ptr pData, const xtaskargs* pArgs)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |
| `pPool` | 输入 | 非空 | 目标任务池 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数（名称、取消令牌等） |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_AGAIN` — 队列已满，组预留完整回滚
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[report](../../examples/concurrency/report/main.c) · 组提交

```c
		arrFuture[i] = xrtTaskGroupSubmit(
			pGroup,
			pContext->Pool,
			reportPartRun,
			&pContext->Parts[i],
			NULL
		);
```


### `xrtTaskGroupSubmitWait`

等待任务池槽位后提交；组取消会中止尚未受理的容量等待。

```c
xfuture* xrtTaskGroupSubmitWait(xtaskgroup* pGroup, xtaskpool* pPool, xtaskproc pProc, ptr pData, const xtaskargs* pArgs)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |
| `pPool` | 输入 | 非空 | 目标任务池 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数（名称、取消令牌等） |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_STATE` — 在所属池工作线程内阻塞等待
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 组等待槽位提交

```c
			((arrFutures[5] = xrtTaskGroupSubmitWait(pGroup,
				pPool2, exampleTask, NULL, NULL)) ==
				NULL) ||
```


### `xrtTaskGroupSubmitFor`

在相对毫秒数内等待任务池槽位并原子纳入组。

```c
xfuture* xrtTaskGroupSubmitFor(xtaskgroup* pGroup, xtaskpool* pPool, xtaskproc pProc, ptr pData, const xtaskargs* pArgs, int64 iTimeout)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |
| `pPool` | 输入 | 非空 | 目标任务池 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数（名称、取消令牌等） |
| `iTimeout` | 输入 | — | 相对毫秒数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_TIMEOUT` — 槽位等待超时
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

参见已注册的 [examples/concurrency/task_group_pool/main.c](../../examples/concurrency/task_group_pool/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtTaskGroupSubmitFor(
			pGroup,
			pPool,
			groupedWork,
			&arrValue[i],
			NULL,
			INT64_C(2000)
		);
```
### `xrtTaskGroupSubmitForCancel`

同时受截止时间、调用方取消和任务组取消约束地等待提交。

```c
xfuture* xrtTaskGroupSubmitForCancel(xtaskgroup* pGroup, xtaskpool* pPool, xtaskproc pProc, ptr pData, const xtaskargs* pArgs, int64 iTimeout, xcancel* pCancel)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |
| `pPool` | 输入 | 非空 | 目标任务池 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数（名称、取消令牌等） |
| `iTimeout` | 输入 | — | 单调时钟截止时间 |
| `pCancel` | 输入 | 允许空 | 调用方取消令牌 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_TIMEOUT` — 槽位等待超时
- `XERR_CANCELLED` — 等待被取消
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task_tour](../../examples/concurrency/task_tour/main.c) · 组可取消槽位提交

```c
			xfuture* pThird = xrtTaskGroupSubmitForCancel(
				pGroup, pPool2, exampleTask, NULL, NULL,
				EXAMPLE_TIMEOUT_MS,
				pCancel);
```


## 协程任务

`xrtTaskCo` 把同一个 `xtaskproc` 提交到指定协程调度器；调度器为空时使用当前协程所属调度器。显式指定调度器时可以从任意线程提交，内部先进入调度器 FIFO post 队列，再由所属线程创建协程。调用发生在普通执行路径且没有显式调度器时返回 `XERR_STATE`。

协程任务使用分离协程，用户只持有 Future。Future 的取消令牌是协程取消令牌的父级，因此取消 Future 会唤醒正在 park、sleep 或 await 的任务协程。首次调度前取消不会进入任务过程，但协程终结过程仍会把 Future 完成为取消并释放受理后的任务数据。

任务过程的显式结果优先于取消请求：过程从取消等待恢复后仍可返回 `XTASK_SUCCESS`，此时 Future 成功；返回 `XTASK_CANCELLED` 时 Future 才是取消终态。协程栈大小为零时使用协程默认值。

提交成功表示调度器已经受理任务数据和 Future 生命周期，不表示协程已经创建。调度器在处理该投递前关闭时，Future 以 `XERR_CLOSED` 失败并析构受理的数据；关闭后直接提交返回空、设置 `XERR_CLOSED`，数据所有权仍归调用方。

`XRT_FEATURE_TASK_GROUP_COROUTINE` 提供 `xrtTaskGroupCo`，在任务组预留窗口中调用 `xrtTaskCo`。组已经关闭时不会触碰调度器或任务数据；提交与组取消竞争时，成功受理的 Future 会先登记，再收到取消请求。

### `xrtTaskCo`

从任意线程向指定或当前协程调度器提交任务，并返回独立生命周期的 Future。

```c
xfuture* xrtTaskCo(struct xcosched* pSched, xtaskproc pProc, ptr pData, const xtaskargs* pArgs, size_t iStackSize)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pSched` | 输入 | 允许空 | 协程调度器，空 = 当前 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数 |
| `iStackSize` | 输入 | 0 = 默认 | 协程栈字节数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task_coroutine](../../examples/concurrency/task_coroutine/main.c) · 协程任务

```c
	pFuture = xrtTaskCo(pSched, delayedValue, &iValue, NULL, 0);
```


### `xrtTaskGroupCo`

向协程调度器提交任务，并在同一预留窗口内原子纳入任务组。

```c
xfuture* xrtTaskGroupCo(xtaskgroup* pGroup, struct xcosched* pSched, xtaskproc pProc, ptr pData, const xtaskargs* pArgs, size_t iStackSize)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |
| `pSched` | 输入 | 允许空 | 协程调度器，空 = 当前 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数 |
| `iStackSize` | 输入 | 0 = 默认 | 协程栈字节数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task_group_coroutine](../../examples/concurrency/task_group_coroutine/main.c) · 组协程任务

```c
	pFuture = xrtTaskGroupCo(
		pGroup,
		pSched,
		groupedCoroutine,
		&iValue,
		NULL,
		0
	);
```


## 网络 Engine 任务

`XRT_FEATURE_TASK_NET` 是任务体系到网络 Engine 的可选桥，不会让 Future、Task 或
TaskGroup 核心反向依赖网络。`xtasknetproc` 在普通任务参数之前额外借用亲和
`xnetworker`，因此过程可以直接访问 Worker 缓冲池和 Engine 上下文；它仍使用相同的
`xcancel`、`xtaskvalue`、结构化错误、临时 arena 和数据所有权合同。

- `xrtTaskNet`：尽快在指定亲和 Worker 上执行。
- `xrtTaskNetAfter`：在相对毫秒数到期后执行。
- `xrtTaskNetFor`：在单调时钟截止时间到期后执行。

网络任务运行在事件循环线程，不得执行阻塞系统调用或长时间 CPU 工作；这些工作应
提交到 `xtaskpool`。立即任务一旦受理，即使 Engine 随后停止也会在排空阶段执行。
延迟任务在 Engine 到期时执行；Future 取消会请求摘除 Timer，确认后以
`XFUTURE_CANCELLED` 终结。Engine 在截止时间前停止时，任务不进入用户过程，并以
`XERR_CLOSED` 的结构化错误失败。底层 Timer 完成、取消监听注销和任务数据析构全部
先于 Future 终态发布，因此消费者不会观察到仍被 Worker 使用的任务上下文。

`XRT_FEATURE_TASK_GROUP_NET` 提供 `xrtTaskGroupNet`、
`xrtTaskGroupNetAfter` 和 `xrtTaskGroupNetFor`。这些函数先预留 TaskGroup 活动槽位，
再提交 Engine 操作；组已关闭、达到活动上限或预留 OOM 时不会启动网络任务，也不会
接管用户数据。组取消会传播到任务 Future，并等待 Timer 的真实取消回调完成。

### `xrtTaskNet`

向指定亲和 Worker 提交任务；任务过程不得阻塞网络事件循环。

```c
xfuture* xrtTaskNet(xnetengine* pEngine, uint64 iAffinity, xtasknetproc pProc, ptr pData, const xtaskargs* pArgs)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 非空 | 网络 Engine |
| `iAffinity` | 输入 | — | 亲和 Worker 标识 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task](../../examples/network/task/main.c) · 网络任务

```c
	pFuture = xrtTaskNet(
		pEngine,
		0,
		buildValue,
		&iValue,
		NULL
	);
```


### `xrtTaskNetAfter`

在相对毫秒数到期后向指定亲和 Worker 提交任务。

```c
xfuture* xrtTaskNetAfter(xnetengine* pEngine, uint64 iAffinity, xtasknetproc pProc, ptr pData, const xtaskargs* pArgs, int64 iTimeout)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 非空 | 网络 Engine |
| `iAffinity` | 输入 | — | 亲和 Worker 标识 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数 |
| `iTimeout` | 输入 | — | 相对毫秒数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

参见已注册的 [examples/network/task/main.c](../../examples/network/task/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtTaskNetAfter(pEngine, 0, buildValue, &iValue,
		NULL, 0);
```
### `xrtTaskNetFor`

在指定单调时钟截止时间到期后向亲和 Worker 提交任务。

```c
xfuture* xrtTaskNetFor(xnetengine* pEngine, uint64 iAffinity, xtasknetproc pProc, ptr pData, const xtaskargs* pArgs, int64 iTimeout)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pEngine` | 输入 | 非空 | 网络 Engine |
| `iAffinity` | 输入 | — | 亲和 Worker 标识 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数 |
| `iTimeout` | 输入 | — | 单调时钟截止时间 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task](../../examples/network/task/main.c) · 限期网络任务

```c
	pFuture = xrtTaskNetFor(pEngine, 0, buildValue, &iValue,
		NULL, 0);
```


### `xrtTaskGroupNet`

向亲和 Worker 提交任务，并在同一预留窗口内原子纳入任务组。

```c
xfuture* xrtTaskGroupNet(xtaskgroup* pGroup, xnetengine* pEngine, uint64 iAffinity, xtasknetproc pProc, ptr pData, const xtaskargs* pArgs)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |
| `pEngine` | 输入 | 非空 | 网络 Engine |
| `iAffinity` | 输入 | — | 亲和 Worker 标识 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task_group](../../examples/network/task_group/main.c) · 组网络任务

```c
		pFirst = xrtTaskGroupNet(
			pGroup,
			pEngine,
			0,
			buildGroupValue,
			&iFirst,
			NULL
		);
```


### `xrtTaskGroupNetAfter`

延迟提交网络任务，并在同一预留窗口内原子纳入任务组。

```c
xfuture* xrtTaskGroupNetAfter(xtaskgroup* pGroup, xnetengine* pEngine, uint64 iAffinity, xtasknetproc pProc, ptr pData, const xtaskargs* pArgs, int64 iTimeout)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |
| `pEngine` | 输入 | 非空 | 网络 Engine |
| `iAffinity` | 输入 | — | 亲和 Worker 标识 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数 |
| `iTimeout` | 输入 | — | 相对毫秒数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

参见已注册的 [examples/network/task_group/main.c](../../examples/network/task_group/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtTaskGroupNetAfter(
			pGroup,
			pEngine,
			0,
			buildGroupValue,
			&iSecond,
			NULL,
			1
		);
```
### `xrtTaskGroupNetFor`

按单调截止时间提交网络任务，并原子纳入任务组。

```c
xfuture* xrtTaskGroupNetFor(xtaskgroup* pGroup, xnetengine* pEngine, uint64 iAffinity, xtasknetproc pProc, ptr pData, const xtaskargs* pArgs, int64 iTimeout)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pGroup` | 输入 | 非空 | 目标任务组 |
| `pEngine` | 输入 | 非空 | 网络 Engine |
| `iAffinity` | 输入 | — | 亲和 Worker 标识 |
| `pProc` | 输入 | 非空 | 任务过程 |
| `pData` | 输入 | 任意值 | 任务数据，受理后所有权转移 |
| `pArgs` | 输入 | 允许空 | 任务参数 |
| `iTimeout` | 输入 | — | 单调时钟截止时间 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 任务 Future（引用 1） | — |
| `NULL` | 提交失败 | 见错误 |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_CLOSED` — 组或池已关闭，不再接纳新项
- `XERR_MEMORY` — 对象或槽位分配失败

#### 范例

[task](../../examples/network/task/main.c) · 组限期网络任务

```c
			(xrtTaskGroupNetFor(pGroup, pEngine, 0,
				buildValue, &iValue, NULL,
				0) == NULL) ||
```


## 统计

`xrtTaskPoolGet` 把一致快照写入 `xtaskpoolstats`：线程数、队列硬上限、排队数、运行数、受理数、完成数、成功数、失败数、取消数、拒绝数，以及关闭和取消状态。

恒等式在池排空后成立：

```text
Completed = Succeeded + Failed + Cancelled
Submitted = Completed
```

父令牌在受理时已经取消的任务仍会完成数据析构并返回取消态 Future。它不占队列槽位，清理结束前计入 `Queued`，关闭后的排空等待也会等到清理完成。

拒绝任务不计入 `Submitted`，只计入 `Rejected`。

## 示例

```c
xtaskpoolconfig tConfig = { 4, 1024, 0 };
xtaskpool* pPool = xrtTaskPoolCreate(&tConfig);
xtaskgroup* pGroup = xrtTaskGroupCreate(NULL);
xfuture* pFuture = xrtTaskGroupSubmitFor(
	pGroup,
	pPool,
	work,
	pData,
	NULL,
	UINT64_C(2000000)
);

if ( (pFuture != NULL) && (xrtTaskGroupWait(pGroup) == XWAIT_OK) ) {
	ptr pValue = xrtFutureValue(pFuture);
	(void)pValue;
}
xrtFutureDestroy(pFuture);
xrtTaskGroupDestroy(pGroup);
xrtTaskPoolDestroy(pPool);
```

完整示例位于 `examples/concurrency/task_group/main.c`、`examples/concurrency/task_group_scope/main.c`、`examples/concurrency/task_pool/main.c`、`examples/concurrency/task_coroutine/main.c`、`examples/network/task/main.c` 和 `examples/network/task_group/main.c`。`task_group_scope` 明确演示父级取消、子组传播和叶生产端确认终态之间的边界。

## 任务结果的显式生命周期策略

`xrtTaskSubmitOwnedPolicyV1(pool, proc, data, args, policy)` 在原生任务受理前
选择与 Future 共用的不可变结果策略，不改变 `xtaskargs`／`xtaskvalue` 布局。
成功返回的拥有结果必须使用该策略的实际 Drop 地址和空 DestroyData；三字段
全空的 void 结果也合法。错误组合在任务数据释放及结果发布之前转为 FAILED，
使用原来的实际释放函数回滚一次，不会把错误载荷认证后交给消费者。

原有 `xrtTaskSubmitTraced` 的追踪接口保持兼容，但不自动变成回收认证。
新接口认证的是完成后的结果，不是任务帧、执行中的原生作业或等待回调。

## 原生 Job 的实际拥有关系与准备协议

`xrtTaskSubmitOwnedJobV1(pool, data, cancel, dataPolicy, resultPolicy)` 同时选择
不可变 `xtaskdataownershipv1` 和结果策略。数据策略明确 Proc、Drop 与实际 Data
拥有节点的 Ops；受理只接管调用方现有的一次 Data 引用，不额外保留。拒绝时
不运行 Proc、Drop 或 Data 的 Count/Trace，调用方仍负责原数据。描述符和所有
回调必须存活到 Job 的最后一个引用释放，包括检查器持有的引用。

所有任务的 pending Future 现在实际拥有一个原生 Job 引用，执行器另有一个
真实引用。Job 拥有 Promise、取消令牌和受理的数据；借用 Future 指针及队列
链接不重复计为拥有边。普通终态发布释放 Future 的 Job 引用，执行器则在工作、
数据释放、通知和自身清理返回后释放其引用。排队任务仍有执行器外部根，不能
通过修正计数或忽略执行器引用把它当成无根垃圾。

`xrtTaskProducerPolicyV1Get()` 只标识这条真实的 producer 边，不认证未知 Data。
`xrtTaskOwnershipAdapterV1` 在独占 freeze 下先匹配调用方允许的数据策略身份，
再检查实际 Proc/Drop/数据布局；旧 Submit、未知策略以及执行或释放中的 Job
仍拒绝生命周期准入，不会先调用其不可信的 Data Count/Trace。

返回的强制 preparation 不取消任务、不摘队列，也不跳过已受理工作。排队或
尚未归还执行器职责的 Job 返回 BUSY；只有正常执行、数据释放、结果发布和
执行器清理完成后才可 READY/Clear。所有用户 Proc/Drop 和普通 Future 通知都
在 ownership mutation/freeze 外执行，Clear/Finish 不重放这些语义职责。

`tests/concurrency/test_task_job_ownership.c` 及其单头入口覆盖真实四节点/六边
图、执行器/producer/检查器引用、成功/失败/取消/错误载荷、拒绝不消费数据、
分配失败、执行中的前置拒绝和 BUSY/READY。此协议不等于未知任务数据已认证，
也不定义封闭 producer 依赖环的关停策略。

## 原生任务池的拥有图与 join 边界

`xrtTaskPoolOwnership` 返回真实任务池的借用视图；Create 的一个 owner 引用、
原生 API 调用期间的引用，以及 adapter Hold 的引用都进入实际计数。Destroy
只消费一次 owner；检查器的引用可以让已 join 的终态外壳继续存活。外壳中的
锁和条件变量直到最后一次实际 Drop 才释放，不把“工作线程已退出”误当作
所有调用者都不再访问池。

`xrtTaskPoolOwnershipAdapterV1` 要求调用方独占 freeze。全部 worker 必须已经
休眠或退出，原生调用、执行中的 Job、摘除后的取消链、清理尾部以及未建模
的 finalizer 都拒绝检查。worker/control 是池唯一拥有、join 前不可释放的
内部资源，并非独立 RC 节点；休眠不猜减引用，运行中的原生栈也不冒充无根。
Trace 对每个排队 Job 报告一次实际 executor 引用，不重复报告 Tail/Next。
Job 的 Data policy 仍需检查器独立白名单准入；池被认证不等于所有任务被认证。
异步文件从创建到原生关闭及对象清理返回实际持有一个池引用，创建失败也准确
归还。尚未认证的文件不是池的可清理子节点，这个实际引用始终形成外部根；
即使池空闲也不能 Claim/Prepare 为可卸载。不能仅检查 finalizer 队列而漏掉
尚未开始关闭、将来才会投递 finalizer 的资源。

仅在不可达图已被授权 Claim 后，Prepare 才关闭新准入，保留已受理任务的原有
执行、成功/失败/取消和数据清理。它不主动取消、摘取或跳过任务。排空包含
Job 物理释放及 finalizer 尾部；随后通知 worker 退出，在所有锁和 ownership
scope 外用零超时 join 检查真正的线程终态。BUSY 不能当作完成。Clear 要求
READY，Finish 只回收已 join 的 worker 资源并可重复调用；原始 owner 仍须由
调用方 Destroy 归还。

已有公开 API 的并发销毁限制不变：调用方必须先停止其他并发访问。额外的
原生 entry 保活保证在 Submit 的同步取消清理中重入 Destroy 时，拒绝发生在
关闭或释放池之前，避免外层 Submit 继续访问已释放的统计字段。内部资源的
finalizer 仍须满足原有 accepted-resource lifetime，不允许向已 join 的池投递。

`test_task_pool_ownership.c` 的模块化和单头入口覆盖精确队列图、外部根、策略
拒绝、运行/清理中 freeze、真实 join、终态外壳、finalizer、分配失败及准确的
内存数量/字节平衡。`test_task_pool_native_entry.c` 只使用原有公开 API，可直接
对修正前的池实现复现重入销毁问题。这是原生拥有契约，不宣称语言模块 task
pool 接线或 task/callback/native 混合依赖环已经完成。

### `xrtTaskOwnershipAdapterV1`

```c
const xrtownershipadapterv1* xrtTaskOwnershipAdapterV1(xrtownershipref Reference, const xtaskdataownershipv1* const* pPolicies, size_t iPolicyCount, const xrtownershippreparationv1** ppPreparation);
```

Query under the caller's exclusive ownership freeze. Match an explicitly
accepted Data policy identity BEFORE inspecting callbacks or traversing Data.
Legacy jobs and active execution refuse admission. Preparation waits for the
executor's real completion/release; it never cancels, steals or skips work.
ppPreparation is written only on success. No callbacks are invoked here.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `Reference` | `xrtownershipref` | 借用的物理所有权视图；查询前保证整个可达图静止及代码驻留。 |
| `pPolicies` | `const xtaskdataownershipv1* const*` | 调用方认可的常驻、不可变策略指针白名单；按真实指针身份匹配。 |
| `iPolicyCount` | `size_t` | 策略白名单元素数，零表示没有显式授权策略。 |
| `ppPreparation` | `const xrtownershippreparationv1**` | 成功时交付语义准备协议；失败不修改。必须与生命周期适配器配套使用。 |

#### 返回值

借用的常驻适配器；不满足完整准入协议返回 NULL。拒绝不等于空图。

#### 错误

NULL 表示准入拒绝或不识别；不调用未知策略回调，不授予生命周期或代码卸载权限。

#### 范例

参见已注册的 [examples/concurrency/task_tour/main.c](../../examples/concurrency/task_tour/main.c)，结合本节参数和生存期规则使用。



### `xrtTaskPoolOwnership`

```c
xrtownershipref xrtTaskPoolOwnership(const xtaskpool* pPool);
```

A borrowed view of the real pool owner slot. Create contributes one actual
reference; successful Destroy consumes it once. Collector Hold/Release pins
keep the terminal shell alive after joined worker resources are retired.
Native entries, executing workers and opaque finalizers refuse inspection.
Accepted opaque resources hold real pool references until their finalizers
return; these remain external roots, even when the pool is otherwise idle.
Parked worker/control storage is uniquely contained until join, not a fake
RC node or a guessed subtraction from a live reference count.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pPool` | `const xtaskpool*` | 借用的任务池；提交失败不消费任务数据。 |

#### 返回值

借用的物理视图；空视图不产生拥有引用，检查前仍需保证全图静止。

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/task_tour/main.c](../../examples/concurrency/task_tour/main.c)，结合本节参数和生存期规则使用。



### `xrtTaskPoolOwnershipAdapterV1`

```c
const xrtownershipadapterv1* xrtTaskPoolOwnershipAdapterV1(xrtownershipref Reference, const xrtownershippreparationv1** ppPreparation);
```

Query under the caller's exclusive ownership freeze. Trace reports each
accepted queued Job reference exactly once; each Job still needs independent
admission through xrtTaskOwnershipAdapterV1 with explicit Data policies.
Prepare is called only for an authorized unreachable claim, outside freeze:
close new admission, let accepted work/cleanup finish, then nonblocking join.
It never cancels, steals or skips work. Active native stacks remain roots.
Clear requires completed joins; Finish retires worker resources, not the
caller's owner reference. ppPreparation changes only on success.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `Reference` | `xrtownershipref` | 借用的物理所有权视图；查询前保证整个可达图静止及代码驻留。 |
| `ppPreparation` | `const xrtownershippreparationv1**` | 成功时交付语义准备协议；失败不修改。必须与生命周期适配器配套使用。 |

#### 返回值

借用的常驻适配器；不满足完整准入协议返回 NULL。拒绝不等于空图。

#### 错误

NULL 表示准入拒绝或不识别；不调用未知策略回调，不授予生命周期或代码卸载权限。

#### 范例

参见已注册的 [examples/concurrency/task_tour/main.c](../../examples/concurrency/task_tour/main.c)，结合本节参数和生存期规则使用。



### `xrtTaskProducerPolicyV1Get`

```c
const xfutureproducerownershipv1* xrtTaskProducerPolicyV1Get(void);
```

Every pending native task Future owns its actual Job, including legacy jobs.
This policy identifies that physical edge, not certification of opaque Data.

#### 参数

无参数。

#### 返回值

借用的常驻策略指针，不释放、不修改。

#### 错误

NULL 表示准入拒绝或不识别；不调用未知策略回调，不授予生命周期或代码卸载权限。

#### 范例

参见已注册的 [examples/concurrency/task_tour/main.c](../../examples/concurrency/task_tour/main.c)，结合本节参数和生存期规则使用。



### `xrtTaskSubmitOwnedJobV1`

```c
xfuture* xrtTaskSubmitOwnedJobV1(xtaskpool* pPool, ptr pData, xcancel* pCancel, const xtaskdataownershipv1* pDataPolicy, const xfuturepayloadownershipv1* pResultPolicy);
```

Immediate submit with separate certified Data and successful-result policies.
Data must name one existing owned reference; no extra Data retain is hidden.
The returned Future actually owns its Job, while the accepted executor owns
another Job reference. Rejection consumes no Data and leaves no producer
cycle. Both policies are required; void results remain valid. The executor
drops Data before publishing the result, preserving existing task semantics.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pPool` | `xtaskpool*` | 借用的任务池；提交失败不消费任务数据。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pCancel` | `xcancel*` | 借用的取消令牌；返回对象按接口契约保留其实际引用。 |
| `pDataPolicy` | `const xtaskdataownershipv1*` | 任务输入拥有型引用的认证策略；成功提交转移一个已有引用。 |
| `pResultPolicy` | `const xfuturepayloadownershipv1*` | 成功结果的认证策略；Drop 身份和上下文必须符合约定。 |

#### 返回值

成功交付调用方拥有的 Future 引用；提交或准备失败返回 NULL，尚未接受的数据仍归调用方。

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/task_tour/main.c](../../examples/concurrency/task_tour/main.c)，结合本节参数和生存期规则使用。



### `xrtTaskSubmitOwnedPolicyV1`

```c
xfuture* xrtTaskSubmitOwnedPolicyV1(xtaskpool* pPool, xtaskproc pProc, ptr pData, const xtaskargs* pArgs, const xfuturepayloadownershipv1* pPolicy);
```

Select a certified result lifecycle BEFORE native admission. A successful
owned result must return exactly this resident Drop and NULL context; a
mismatch becomes FAILED while task data/code is still alive. A void result
(all three fields NULL) is allowed. The immutable policy outlives every
accepted result. Failure to submit consumes no task data. This certifies
only the result, never pending jobs, waiters or arbitrary task callbacks.

#### 参数

| 参数 | 类型 | 说明 |
|---|---|---|
| `pPool` | `xtaskpool*` | 借用的任务池；提交失败不消费任务数据。 |
| `pProc` | `xtaskproc` | 任务入口；代码在任务和结果清理结束前保持可调用。 |
| `pData` | `ptr` | 借用的 ptr 对象或调用方结果槽，按上述操作契约使用。 |
| `pArgs` | `const xtaskargs*` | 任务参数与输入清理规则。 |
| `pPolicy` | `const xfuturepayloadownershipv1*` | 不可变、常驻的认证策略；必须覆盖实际回调和强引用槽。 |

#### 返回值

成功交付调用方拥有的 Future 引用；提交或准备失败返回 NULL，尚未接受的数据仍归调用方。

#### 错误

无效参数、生命周期状态或内存不足按当前模块错误模型报告。尚未接受的数据和未提交的拥有关系保持调用方所有；策略身份不匹配拒绝调用未知回调。详见上述逐接口契约。

#### 范例

参见已注册的 [examples/concurrency/task_tour/main.c](../../examples/concurrency/task_tour/main.c)，结合本节参数和生存期规则使用。



### `xtaskdataownershipv1`

任务的显式输入上下文、入口和真实所有权策略；接受时转移一份已有数据引用，拒绝不消费。

```c
typedef struct xtaskdataownershipv1 {
	size_t size;
	xtaskproc Proc;
	xfuturefreeproc Drop;
	const xrtownershipops* Ops;
} xtaskdataownershipv1;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 描述符字节大小，必须与当前协议版本相符。 |
| `Proc` | `xtaskproc` | `Proc` 的 xtaskproc 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |
| `Drop` | `xfuturefreeproc` | `Drop` 的 xfuturefreeproc 数据；初始化、有效范围和生存期按本节协议，不独立推断拥有权。 |
| `Ops` | `const xrtownershipops*` | 同一物理 Data 节点的计数和真实边枚举操作表。 |

### `xrtTaskGroupProducerPolicyV1Get`

```c
const xfutureproducerownershipv1* xrtTaskGroupProducerPolicyV1Get(void);
```

#### 参数

无参数。


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

返回库内常驻只读策略，调用本身不分配动态内存。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/task_tour/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。



返回 TaskGroup 的常驻生产者策略。未完成的 Done Future 实际持有一份
组引用，终态发布在通知等待者之前归还该引用。它独立于创建者、取消
观察者和活动项的引用；拥有图逐一计数，不合并成虚拟节点。

持有 Done 会保活它的生产者及其实际可达资源。仅释放 Done 观察引用
不会关闭或取消组；组所有者仍负责 Close、Cancel 或 Destroy。已关闭
且活动项归零时，Done 仍按既有规则成功完成。Future 的收集器必须把
此策略明确加入生产者准入集合；未知策略继续拒绝，准备阶段不能把
尚有生产者的 Done 当成无生产者端点提前关闭。构造失败先归还生产者
权再释放创建者权，保留原始诊断。

这项关系不替代语言回调和 finally 的准备职责，也不单独授予 TaskGroup
全局循环回收权限。

### TaskGroup 的准备和等待依赖

`xrtTaskGroupOwnershipAdapterV2(ref, &preparation, &completion)` 使用独立于
V1 的描述符。准备阶段正常 Close，允许已接纳任务发布结果并完成回调，
全部活动项归零后才注销组自己的取消观察者。它不取消任务或伪造 Done。
正常摘除后仍有计划引用的 item 保持真实 Count/Trace；V1 的活动项准入
边界不变。准备在冻结之外运行，Clear 仍在所有语义清理完成之后。

`xrtTaskGroupWaitV1(ref, token, &wait, visitor, context)` 在完整图冻结并以
同一不可达 token 声明组和全部活动项后，提供关闭组的 ALL-terminal
等待事实。`wait.Output` 借用真实 Promise，`wait.Count` 是实际活动项数。
NULL visitor 只查询元数据；非空 visitor 按链表顺序借用每个 Future，
重复输入逐项报告，不分配输入数组、不增加引用。开放、忙碌、未声明、
不同 token 或已完成的状态拒绝；验证全链表后才回调。visitor 拒绝时
输出不变，但它已经使用的私有分析空间不回滚。visitor 只能运行收集器
分析，不得修改组、保留引用、阻塞或执行语言代码。

等待事实不是拥有边，也不是循环证明或取消授权。收集器必须独立准入
所有真实节点；语言执行节点仍负责自己的协作取消和 catch/finally。

### 任务组与任务池的暂态准入

任务组的 `xrtTaskGroupOwnershipQuiescenceV1Get()` 与活动项的
`xrtTaskGroupItemOwnershipQuiescenceV1Get()` 使用同一精确暂态协议。
组操作、私有 Start 预留、监听发布以及活动项完成通知只推迟快照，不放宽
物理 Count／Trace。提交操作独立保留真实组引用，覆盖同步回调销毁公共
拥有者后的操作尾部。链表不一致本身不是 BUSY 证明。

`xrtTaskPoolOwnershipQuiescenceV1Get()` 返回不可变的
`xrtownershipquiescencev1`。收集器先核对精确 `Ops` 身份，再在完整图
冻结期间调用 `Busy(data)`。任务执行、原生入口、数据析构尾部及正在
进行的 join／销毁返回忙碌，允许稍后重新建立快照。查询不分配、不加锁、
不改变引用，也不执行 Count、Trace 或用户代码。

`Busy` 为 false 不代表节点获得准入，仍须通过原有适配器及物理
Count／Trace 检查。未知任务数据、opaque 回调与外部引用不因此取得
回收权限；收集器不能把所有快照拒绝都改成重试。描述符及回调必须与
提供它的 XRT 实例共同常驻，调用者负责节点生存期。

### `xtaskpoolworkerexitownershipv1`

| 字段 | 类型 | 合同 |
| --- | --- | --- |
| `size` | `size_t` | 精确为 `sizeof(xtaskpoolworkerexitownershipv1)`。 |
| `Exit` | `void (*)(ptr)` | 在每个真实工作线程的任务／finalizer 尾部之后调用一次，借用共享 Data。 |
| `Drop` | `xfuturefreeproc` | 所有线程完成后，以 `Drop(Data, NULL)` 归还池实际持有的一份引用。 |
| `Ops` | `const xrtownershipops*` | 同一 Data 节点的真实计数和拥有边。 |

策略及回调必须常驻且不可变。退出回调在锁和 ownership mutation 之外执行，
不能跨 C 边界非局部跳转；其语言错误由 Data 自己的 checked 协议保存，不
覆盖原生物理完成状态。每任务清理不等于线程退出；原生任务统计仍只计任务。

### `xrtTaskPoolCreateOwnedExitV1`

```c
xtaskpool* xrtTaskPoolCreateOwnedExitV1(const xtaskpoolconfig* pConfig,
    ptr pData, const xtaskpoolworkerexitownershipv1* pPolicy);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pConfig` | 当前操作的配置；合法字段和默认行为见相应配置类型。 |
| `pData` | 交给操作或回调的用户上下文；接管点和失败时释放责任见当前接口的所有权契约。 |
| `pPolicy` | 对象或操作要求的精确策略描述符，生命周期覆盖受理的上下文。 |


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

依照上述参数、状态和回调契约处理拒绝；需要错误详情时读取 `xrtGetError()`。条件查询与非等待接口的正常拒绝不得当作部分成功。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/task_tour/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。



成功接管调用方已有的一份 Data 引用；失败不接管，也不调用 Exit／Drop，含部分
线程启动失败的回滚。Data 和完整 policy 必须非空；无退出能力使用普通 Create。
多个 worker 借用同一拥有上下文，调用方负责它的并发协议，不能将裸栈地址当作
异步长期借用。上下文图节点仍需独立准入，不因提供了 policy 就自动可回收。

### `xrtTaskPoolTryJoinV1`

```c
xwaitresult xrtTaskPoolTryJoinV1(xtaskpool* pPool);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pPool` | 缓冲池句柄；调用方须按相应生命周期契约保持目标有效。 |


#### 返回值

返回声明中的状态、身份或计数；枚举取值见本模块类型及稳定契约。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/task_tour/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。



这是 Close／Cancel 之后的非阻塞停止与线程完成检查。普通 Wait 继续只保证任务
和数据／finalizer 尾部排空，不因为新增 API 而提前终止资源回收线程。TryJoin 在
任务、析构、资源 finalizer、实际资源信用和冲突原生入口均排空后才原子开始停止；
该时刻之后拒绝新资源信用，之前的受理任务仍可按原规则创建并关闭原生资源。

`XWAIT_OK` 表示所有 XRT 线程都已完成，包含 worker 的退出回调和线程包装器的
ThreadKey 清理；不是只观察 worker body 的 Exited 标志。`XWAIT_TIMEOUT` 表示
仍忙（含调用回调、保留资源、并发控制），不设置错误；`XWAIT_ERROR` 表示非法
状态或操作失败。未关闭的池和所属 worker 自 join 均拒绝。重复完成查询幂等，
健康轮询不分配；调用方保持实际引用，不在 freeze／mutation 内调用。

TryJoin 不取消任务、不抢占阻塞代码、不丢弃资源、不归还创建者引用。完成后
仍可 Get／Wait；由 Destroy 或图退休释放线程资源及退出上下文。原有 Destroy
仍是调用方停止并发访问后的阻塞终结接口。需要保证超时的宿主控制线程应使用
TryJoin，而不是在 Wait(0) 后假设 Destroy 不会执行用户退出代码。

### `xrtTaskPoolOwnershipAdapterV2`

```c
const xrtownershipadapterv1* xrtTaskPoolOwnershipAdapterV2(
    xrtownershipref Reference, const xtaskpoolworkerexitownershipv1* const* pPolicies,
    size_t iPolicyCount, const xrtownershippreparationv1** ppPreparation);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `Reference` | 借用的物理对象与精确 Count/Trace 操作表身份；不增加普通拥有引用。 |
| `pPolicies` | 允许的精确策略指针数组，与相应的策略数量参数配对。 |
| `iPolicyCount` | 对应输入数组的有效元素数量。 |
| `ppPreparation` | 适配成功后返回的准备协议描述符；只有准入成功后才能使用。 |


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

空指针表示对象、精确策略或静止条件不满足；准入拒绝不等同于系统调用失败，不得对拒绝的对象继续执行接管协议。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/task_tour/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。



在完整图独占冻结下查询。V1 拒绝尚持有退出上下文的池；V2 在访问上下文的
Count／Trace 前匹配注册 policy 的精确地址，描述符副本不授予能力。未知策略、
忙碌或非法参数不修改输出。Trace 在已有 Job 边之外报告一份实际退出上下文边，
该子节点及其所有真实孩子仍需独立准入。

准备复用同一资源感知停止／零超时线程完成检查，不取消工作制造 READY。停止
开始至真实线程完成之间拒绝 Count，Busy 返回真，覆盖 body Exited 后仍执行的
原生 ThreadKey 析构。Restore 不重新打开已关闭的受理门；Clear 要求真实完成。
Finish 在锁／freeze 之外调用上下文 Drop，collector pin 保留空终态壳直至实际
引用归零，不能以猜测减计数代替真实拥有者。

## 原生对象与异步协议补充参考

拥有图引用描述实际强引用边，不是额外 pin；适配器要求精确策略身份和静止条件，只在准入成功后使用准备、接管和释放协议。普通查询与非等待拒绝须按各接口契约区分。

### `xtaskgroupwaitv1`

```c
typedef struct xtaskgroupwaitv1 {
	size_t size;
	xpromise* Output;
	size_t Count;
} xtaskgroupwaitv1;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 策略结构的字节大小，用于版本与形状校验。 |
| `Output` | `xpromise*` | 声明中的公开字段；取值和生命周期须符合本类型及使用接口的契约。 |
| `Count` | `size_t` | 声明中的公开字段；取值和生命周期须符合本类型及使用接口的契约。 |


字段、回调签名和版本布局如上；须与本模块相应操作的所有权、静止及精确策略身份契约配对。


### `xtaskgroupwaitvisitorv1`

```c
typedef bool (*xtaskgroupwaitvisitorv1)(xfuture* pSource, ptr pContext);
```

字段、回调签名和版本布局如上；须与本模块相应操作的所有权、静止及精确策略身份契约配对。
### `xrtTaskGroupItemOwnershipQuiescenceV1Get`

返回该原生对象或异步结果的常驻只读策略描述符，供精确身份匹配使用。

公开声明与相关策略见 [task.h](../../include/xrt/task.h)。

```c
const xrtownershipquiescencev1* xrtTaskGroupItemOwnershipQuiescenceV1Get(void);
```

#### 参数

无参数。


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

返回库内常驻只读策略，调用本身不分配动态内存。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/task_tour/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtTaskGroupOwnershipAdapterV2`

V2 adds normal Close/drain preparation, without cancellation or invented
completion. A normally completed item remains an honest physical anchor
while a plan pin owns it; V1 keeps its active-item refusal boundary.
Prepare runs outside freeze, with the whole graph independently admitted,
claimed unreachable and pinned. Semantic callbacks/finally finish normally
before Clear; completion still requires all transitive pins until READY.
Both mandatory outputs are unchanged on refusal. Group/Item identities
are distinct from V1; never replace descriptors in an existing plan.

公开声明与相关策略见 [task.h](../../include/xrt/task.h)。

```c
const xrtownershipadapterv1* xrtTaskGroupOwnershipAdapterV2(xrtownershipref Reference, const xrtownershippreparationv1** ppPreparation, const xrtownershipfinishv1** ppCompletion);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `Reference` | 借用的物理对象与精确 Count/Trace 操作表身份；不增加普通拥有引用。 |
| `ppPreparation` | 适配成功后返回的准备协议描述符；只有准入成功后才能使用。 |
| `ppCompletion` | 用于接收完成对象或任务组条目的输出指针。 |


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

空指针表示对象、精确策略或静止条件不满足；准入拒绝不等同于系统调用失败，不得对拒绝的对象继续执行接管协议。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/task_tour/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtTaskGroupOwnershipQuiescenceV1Get`

Exact resident group/item operations, including private Start reservation
and waiter publication. Whole-graph freeze only; no Count/Trace or callback.
These descriptors do not weaken the physical views or lifecycle adapters.

公开声明与相关策略见 [task.h](../../include/xrt/task.h)。

```c
const xrtownershipquiescencev1* xrtTaskGroupOwnershipQuiescenceV1Get(void);
```

#### 参数

无参数。


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

返回库内常驻只读策略，调用本身不分配动态内存。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/task_tour/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtTaskGroupWaitV1`

Borrowed ALL-terminal dependencies of a closed, stable, pending group.
Caller holds the entire physical graph's exclusive freeze and one same
unreachable claim on the group AND every active item. Ordered duplicate
sources are visited once per real item, without allocation or new refs.
A NULL visitor queries metadata only. The visitor is collector code: no
mutation, retain, semantic callback, waiting or reentrant group operations;
private analysis scratch is allowed. Invalid state is checked before any
visit; visitor refusal leaves output unchanged (its own scratch may change).
This fact neither proves a cycle nor grants cancellation/collection.

公开声明与相关策略见 [task.h](../../include/xrt/task.h)。

```c
bool xrtTaskGroupWaitV1(xrtownershipref Reference, const void* pToken, xtaskgroupwaitv1* pWait, xtaskgroupwaitvisitorv1 pVisit, ptr pContext);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `Reference` | 借用的物理对象与精确 Count/Trace 操作表身份；不增加普通拥有引用。 |
| `pToken` | 本次接管或取消协议使用的身份令牌。 |
| `pWait` | 任务组等待对象句柄；调用方须按相应生命周期契约保持目标有效。 |
| `pVisit` | 同步访问或完成回调；回调线程、借用参数和生命周期遵守当前接口契约。 |
| `pContext` | 交给操作或回调的用户上下文；接管点和失败时释放责任见当前接口的所有权契约。 |


#### 返回值

| 返回 | 含义 | 状态约定 |
|---|---|---|
| `true` | 操作完成或满足声明中的条件 | 按上述契约使用结果 |
| `false` | 操作拒绝或条件不成立 | 区分正常拒绝与实际错误 |


#### 错误

依照上述参数、状态和回调契约处理拒绝；需要错误详情时读取 `xrtGetError()`。条件查询与非等待接口的正常拒绝不得当作部分成功。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/task_tour/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtTaskPoolOwnershipQuiescenceV1Get`

Exact native transition capability; does not relax Count/Trace admission.
Queued opaque jobs and retained resources still require their own policies.
The immutable descriptor and callback reside with this XRT instance.

公开声明与相关策略见 [task.h](../../include/xrt/task.h)。

```c
const xrtownershipquiescencev1* xrtTaskPoolOwnershipQuiescenceV1Get(void);
```

#### 参数

无参数。


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

返回库内常驻只读策略，调用本身不分配动态内存。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/task_tour/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


## TaskNet 显式拥有型激活

完整的受理、取消与物理 Frame 合同见 [TaskNet 拥有型任务](task-net-owned.md)。策略描述符和回调代码须驻留到最后一个拥有图 pin 释放。

### `xrtTaskNetDataPolicyV1`

向亲和 Worker 立即提交显式拥有型任务。成功受理前完成所有可失败装配；Data 在 Future 发布终态之前释放。

```c
xfuture* xrtTaskNetDataPolicyV1(xnetengine* pEngine, uint64 iAffinity, ptr pData, xcancel* pCancel, const xtasknetdataownershipv1* pDataPolicy, const xfuturepayloadownershipv1* pResultPolicy)
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pEngine` | 已启动且在调用期间有效的 Engine；成功受理后由原生激活持有必要的外壳引用。 |
| `iAffinity` | 任务的 Worker 亲和键；Proc 在选定 Worker 上执行，不得阻塞事件循环。 |
| `pData` | 非空用户对象的一份真实拥有引用；只有成功受理才转移，失败仍由调用方负责。 |
| `pCancel` | 可选取消令牌；Proc 借用该令牌，预先取消与发布过程中的取消遵循受理合同。 |
| `pDataPolicy` | 非空且大小、Proc、Drop、Count/Trace 均有效的常驻描述符；Drop(Data,NULL) 恰好消费转移的引用。 |
| `pResultPolicy` | 非空且大小、Drop、Trace 均有效的结果策略；成功结果的拥有权独立于输入 Data。 |

#### 返回值

成功返回调用方拥有的 Future 观察引用，使用完毕调用 `xrtFutureDestroy()`；输入 Data 已转移给激活。失败返回 NULL，输入 Data 未转移。

#### 错误

无效 Engine、Data、策略或超时参数产生参数错误；分配失败或 Engine 拒绝受理时返回 NULL，并保留当前线程的错误详情。失败路径不消费输入 Data。

#### 范例

[任务与 Future 的基础组合](../../examples/concurrency/task_tour/main.c)；显式 Data 转移、策略登记和取消重放见 [拥有型 TaskNet 合同](task-net-owned.md) 及对应测试。

### `xrtTaskNetAfterDataPolicyV1`

按相对毫秒数调度显式拥有型任务。Timer 发布和取消重放在受理协议内完成，调用方不会得到已受理但返回空的装配失败。

```c
xfuture* xrtTaskNetAfterDataPolicyV1(xnetengine* pEngine, uint64 iAffinity, ptr pData, xcancel* pCancel, const xtasknetdataownershipv1* pDataPolicy, const xfuturepayloadownershipv1* pResultPolicy, int64 iTimeout)
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pEngine` | 已启动且在调用期间有效的 Engine；成功受理后由原生激活持有必要的外壳引用。 |
| `iAffinity` | 任务的 Worker 亲和键；Proc 在选定 Worker 上执行，不得阻塞事件循环。 |
| `pData` | 非空用户对象的一份真实拥有引用；只有成功受理才转移，失败仍由调用方负责。 |
| `pCancel` | 可选取消令牌；Proc 借用该令牌，预先取消与发布过程中的取消遵循受理合同。 |
| `pDataPolicy` | 非空且大小、Proc、Drop、Count/Trace 均有效的常驻描述符；Drop(Data,NULL) 恰好消费转移的引用。 |
| `pResultPolicy` | 非空且大小、Drop、Trace 均有效的结果策略；成功结果的拥有权独立于输入 Data。 |
| `iTimeout` | 相对毫秒数；-1 表示无限等待，其他负值拒绝。 |

#### 返回值

成功返回调用方拥有的 Future 观察引用，使用完毕调用 `xrtFutureDestroy()`；输入 Data 已转移给激活。失败返回 NULL，输入 Data 未转移。

#### 错误

无效 Engine、Data、策略或超时参数产生参数错误；分配失败或 Engine 拒绝受理时返回 NULL，并保留当前线程的错误详情。失败路径不消费输入 Data。

#### 范例

[任务与 Future 的基础组合](../../examples/concurrency/task_tour/main.c)；显式 Data 转移、策略登记和取消重放见 [拥有型 TaskNet 合同](task-net-owned.md) 及对应测试。

### `xrtTaskNetForDataPolicyV1`

相对毫秒调度的同义入口，行为与 xrtTaskNetAfterDataPolicyV1 一致。输入不是绝对单调时钟截止值。

```c
xfuture* xrtTaskNetForDataPolicyV1(xnetengine* pEngine, uint64 iAffinity, ptr pData, xcancel* pCancel, const xtasknetdataownershipv1* pDataPolicy, const xfuturepayloadownershipv1* pResultPolicy, int64 iTimeout)
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pEngine` | 已启动且在调用期间有效的 Engine；成功受理后由原生激活持有必要的外壳引用。 |
| `iAffinity` | 任务的 Worker 亲和键；Proc 在选定 Worker 上执行，不得阻塞事件循环。 |
| `pData` | 非空用户对象的一份真实拥有引用；只有成功受理才转移，失败仍由调用方负责。 |
| `pCancel` | 可选取消令牌；Proc 借用该令牌，预先取消与发布过程中的取消遵循受理合同。 |
| `pDataPolicy` | 非空且大小、Proc、Drop、Count/Trace 均有效的常驻描述符；Drop(Data,NULL) 恰好消费转移的引用。 |
| `pResultPolicy` | 非空且大小、Drop、Trace 均有效的结果策略；成功结果的拥有权独立于输入 Data。 |
| `iTimeout` | 相对毫秒数；-1 表示无限等待，其他负值拒绝。 |

#### 返回值

成功返回调用方拥有的 Future 观察引用，使用完毕调用 `xrtFutureDestroy()`；输入 Data 已转移给激活。失败返回 NULL，输入 Data 未转移。

#### 错误

无效 Engine、Data、策略或超时参数产生参数错误；分配失败或 Engine 拒绝受理时返回 NULL，并保留当前线程的错误详情。失败路径不消费输入 Data。

#### 范例

[任务与 Future 的基础组合](../../examples/concurrency/task_tour/main.c)；显式 Data 转移、策略登记和取消重放见 [拥有型 TaskNet 合同](task-net-owned.md) 及对应测试。

### `xrtTaskNetOwnershipAdapterV1`

在整图独占冻结期间验证 Frame 和显式策略身份；拒绝发生在任何用户 Count/Trace 分派之前。

```c
const xrtownershipadapterv1* xrtTaskNetOwnershipAdapterV1(xrtownershipref Reference, const xtasknetdataownershipv1* const* pPolicies, size_t iPolicyCount, const xrtownershippreparationv1** ppPreparation)
```

#### 参数

| 参数 | 说明 |
|---|---|
| `Reference` | 冻结期间借用的物理 Frame 引用；Ops 必须匹配原生 TaskNet 操作表的精确身份。 |
| `pPolicies` | 显式允许的用户 Data 策略身份数组；同形但不同地址的描述符不获得准入。 |
| `iPolicyCount` | 策略数组元素数；非零时数组必须有效。 |
| `ppPreparation` | 成功时写入常驻准备协议；拒绝时保持原值。准备阶段只观察完成，不替代 Engine 的排空或取消。 |

#### 返回值

准入成功返回常驻接管适配器，并设置准备协议。未知策略、发布中或活动记录返回 NULL，准备输出保持原值。

#### 错误

这是准入拒绝，不是语义任务失败；拒绝不改写诊断，不能据此触发取消或假定 Data 已被接管。

#### 范例

[任务与 Future 的基础组合](../../examples/concurrency/task_tour/main.c)；显式 Data 转移、策略登记和取消重放见 [拥有型 TaskNet 合同](task-net-owned.md) 及对应测试。

### `xrtTaskNetPostPolicyV1Get`

返回 Post 对物理 TaskNet Frame 所持引用的原生任务策略。

```c
const xnettaskownershipv1* xrtTaskNetPostPolicyV1Get(void)
```

#### 参数

无参数。

#### 返回值

返回本 XRT 实例内常驻、只读的策略描述符；借用该指针，不释放、不修改，不创建额外拥有图节点。

#### 错误

无动态分配；该 getter 不执行用户回调。

#### 范例

[任务与 Future 的基础组合](../../examples/concurrency/task_tour/main.c)；显式 Data 转移、策略登记和取消重放见 [拥有型 TaskNet 合同](task-net-owned.md) 及对应测试。

### `xrtTaskNetTimerPolicyV1Get`

返回 Timer 对物理 TaskNet Frame 所持引用的原生计时器策略。

```c
const xnettimerownershipv1* xrtTaskNetTimerPolicyV1Get(void)
```

#### 参数

无参数。

#### 返回值

返回本 XRT 实例内常驻、只读的策略描述符；借用该指针，不释放、不修改，不创建额外拥有图节点。

#### 错误

无动态分配；该 getter 不执行用户回调。

#### 范例

[任务与 Future 的基础组合](../../examples/concurrency/task_tour/main.c)；显式 Data 转移、策略登记和取消重放见 [拥有型 TaskNet 合同](task-net-owned.md) 及对应测试。

### `xrtTaskNetJobDataPolicyV1Get`

返回 Job Data 所持 Frame 引用的任务数据策略。

```c
const xtaskdataownershipv1* xrtTaskNetJobDataPolicyV1Get(void)
```

#### 参数

无参数。

#### 返回值

返回本 XRT 实例内常驻、只读的策略描述符；借用该指针，不释放、不修改，不创建额外拥有图节点。

#### 错误

无动态分配；该 getter 不执行用户回调。

#### 范例

[任务与 Future 的基础组合](../../examples/concurrency/task_tour/main.c)；显式 Data 转移、策略登记和取消重放见 [拥有型 TaskNet 合同](task-net-owned.md) 及对应测试。

### `xrtTaskNetCancelPolicyV1Get`

返回取消 Watch 所持 Frame 引用的常驻策略。

```c
const xcancelwatchownershipv1* xrtTaskNetCancelPolicyV1Get(void)
```

#### 参数

无参数。

#### 返回值

返回本 XRT 实例内常驻、只读的策略描述符；借用该指针，不释放、不修改，不创建额外拥有图节点。

#### 错误

无动态分配；该 getter 不执行用户回调。

#### 范例

[任务与 Future 的基础组合](../../examples/concurrency/task_tour/main.c)；显式 Data 转移、策略登记和取消重放见 [拥有型 TaskNet 合同](task-net-owned.md) 及对应测试。

### `xrtTaskNetOwnershipQuiescenceV1Get`

返回该 Frame 的原生静止能力；能力身份不放宽用户 Data 策略准入。

```c
const xrtownershipquiescencev1* xrtTaskNetOwnershipQuiescenceV1Get(void)
```

#### 参数

无参数。

#### 返回值

返回本 XRT 实例内常驻、只读的策略描述符；借用该指针，不释放、不修改，不创建额外拥有图节点。

#### 错误

无动态分配；该 getter 不执行用户回调。

#### 范例

[任务与 Future 的基础组合](../../examples/concurrency/task_tour/main.c)；显式 Data 转移、策略登记和取消重放见 [拥有型 TaskNet 合同](task-net-owned.md) 及对应测试。

### `xtasknetdataownershipv1`

描述显式拥有型 TaskNet 激活的一份用户 Data 引用。Proc 借用 Worker、Cancel 和 Data；Drop(Data,NULL) 在结果终态发布前退休这份引用。Ops 描述同一物理对象的真实引用数与强拥有边，不制造虚拟节点。

```c
typedef struct xtasknetdataownershipv1 {
    size_t size;
    xtasknetproc Proc;
    xfuturefreeproc Drop;
    const xrtownershipops* Ops;
} xtasknetdataownershipv1;
```

#### 字段

| 字段 | 类型 | 说明 |
|---|---|---|
| `size` | `size_t` | 必须等于当前版本的 sizeof(xtasknetdataownershipv1)。 |
| `Proc` | `xtasknetproc` | 非空任务过程，借用亲和 Worker、取消令牌和 Data，按任务合同写入结果。 |
| `Drop` | `xfuturefreeproc` | 非空释放过程，以 Drop(Data,NULL) 消费被受理的用户引用。 |
| `Ops` | `const xrtownershipops*` | 非空真实 Count/Trace 操作表；描述符和代码驻留至所有拥有图 pin 释放。 |
### 清理阶段的工作线程身份

`xrtTaskPoolIsCurrentWorkerV1(pool)` 查询当前线程是否仍属于该池，包含任务函数返回后的 ThreadKey 析构与退出回调。调用者必须持有真实池引用。它不执行 join、不转移所有权；无效状态仍报告 checked 错误。

非阻塞清理驱动应先检查该身份，在所属工作线程上保留未完成状态，交给外部控制线程继续清理。语言任务的活动计数结束不代表系统线程已经退出。`xrtTaskPoolTryJoinV1` 的原有约束保持不变：同池线程直接尝试 join 自身仍是调用错误；该查询不把错误静默转换成成功。

原生 `test_task_pool_worker_exit.c` 保留自 join 拒绝测试，并验证退出回调仍具有工作线程身份。

## 工作线程归属

### `xrtTaskPoolIsCurrentWorkerV1`

查询当前线程是否属于给定任务池，不加入线程也不转移资源。

```c
bool xrtTaskPoolIsCurrentWorkerV1(const xtaskpool* pPool);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pPool` | 输入 | 持有真实引用 | 要检查的任务池 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 当前线程是该池的工作线程 | — |
| `false` | 当前线程不属于该池，或池无效 | 见下文 |

#### 错误

正常的否定结果不代表调用失败。传入无效池时检查 `xrtGetError()`。

#### 范例

[concurrency/task_pool](../../examples/concurrency/task_pool/main.c) · 保持池引用直到工作线程检查结束。

```c
xrtTaskPoolCreate(&tConfig);
```
