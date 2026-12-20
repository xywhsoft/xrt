# Executor

`Executor` 是独立可裁剪的高吞吐 detached 工作执行器。它不创建 `Future`，不传递返回值，
也不提供运行中任务的强制取消；需要结果、错误传播或协作取消时应使用 `TaskPool`。

## 受管理任务与拥有图

### 可选的真实工作线程退出合同

`xrtExecutorCreateOwnedExitV1(config, data, policy)` 成功时接管一个真实的上下文
引用，由所有工作线程借用；失败（包括部分线程已创建后的回滚）不接管引用，
也不调用 Exit／Drop。`xexecutorworkerexitownershipv1` 的函数、Ops、合同地址
必须永久驻留。上下文的节点还须由宿主独立准入，不能因为回调已知就准入任意数据。

每个真实工作线程在全部作业／析构尾部之后、发布退出之前调用一次 `Exit(data)`，
不在锁或 ownership mutation 中调用。关闭后排空即退出，Wait 覆盖每个 Exit 尾部；
不是每次作业后清空线程局部状态。所有线程 join 后 `Drop(data, NULL)` 恰好消费
上下文引用一次。Exit 自身不能销毁或等待所属执行器；此类调用返回 checked 错误。
Exit 的语义错误由上下文记录，不能阻断物理 join／退休。统计仍只计原生作业。

带活跃退出上下文时，旧 `xrtExecutorOwnershipAdapterV1` 拒绝准入；使用 `xrtExecutorOwnershipAdapterV2`，
显式提供已知合同地址。相同字段的合同副本不是授权。身份匹配发生在 Count／Trace
之前；错误或 BUSY 不修改输出。Trace 交付实际上下文引用，不虚构 Worker 引用。
普通 `xrtExecutorCreate` 不安装退出合同，原有行为不变。

`xrtExecutorSubmitOwnedV1(executor, data, policy)` 与
`xrtExecutorSubmitOwnedBatchV1(executor, items, count)` 复用同一有界槽位和工作窃取
机制，不为每次提交申请通用堆内存。每项成功转移一个真实 Data 引用；整批失败时
一项也不接管。`xexecutordataownershipv1` 包含 `size`、`Proc`、`Drop` 和 `Ops`；
`xexecutorowneditemv1` 包含 `Data` 和 `Policy`。`Proc(Data)` 借用数据，完成或排队
取消后由 `Drop(Data, NULL)` 恰好消费一次。合同及其函数必须驻留到槽位最后的 pin
释放；不能传递栈上或短命动态库中的合同，也不能把额外析构上下文藏在合同以外。

`xrtExecutorOwnership`、`xrtExecutorOwnershipAdapterV1` 与
`xrtExecutorOwnershipQuiescenceV1Get` 描述真实执行器。排队槽位是独立的物理节点：
队列持有一个引用，槽位持有 Data 引用和一个保证包含它的分配存活的执行器引用。
不能为 Worker 或队列链接捏造 RC。槽位由执行器 Trace 交付，调用
`xrtExecutorJobOwnershipAdapterV1(ref, policies, count, &preparation)` 时，先按地址
匹配调用者明确准入的常驻 Data 合同，再读取合同字段和遍历数据；
`xrtExecutorJobOwnershipQuiescenceV1Get` 提供槽位活动状态。所有查询均要求整个图
处于独占 ownership freeze。旧 `Submit`／`SubmitBatch` 的裸指针任务不获此认证：
保留原生使用，但存在不透明排队项时拒绝拥有图快照。

运行体、析构回调、取消摘链和原生 API 尾声没有完成时，不能把瞬间的空队列当作静止。
Wait 包括已取消项的析构尾声；Worker 和取消析构回调等待或销毁自身执行器会 checked
拒绝，其他线程仍可正常等待。`Running` 包括已从队列摘除但析构尚未结束的取消项。
`Completed` 只在用户过程、析构及清理结束后发布。Destroy 仍要求调用者停止其他并发
访问；重入或重叠的原生入口不会提前释放执行器。

Adapter 的 Prepare 关闭新受理，让原有工作及清理自然完成，通知空闲 Worker 退出，
在 freeze 和 mutation 之外进行零超时 join。繁忙时返回 BUSY，不取消、不代执行任务，
也不在锁内调用用户过程。只有线程真实 join 后才能 Clear，Finish 退役线程资源。
固定住的已完成槽位暂不复用，执行器本身被销毁后也保留其包含分配，直到最后实际引用
释放。因此 pin 很多槽位时，即使队列为空也可能返回容量不足；不会偷偷申请新槽位。

`executor_ownership_tests` 专项覆盖模块化和单头布局、实际引用/边、旧不透明合同拒绝、
并行回调、取消析构尾声、pin 阻止 ABA 复用、两种销毁顺序以及调用线程的创建/快照
分配失败前缀和完整内存账本；调用线程注入不等于 Worker 分配失败已认证。

## 类型与常量

### `xexecutoritem`

批量描述符只在提交调用期间借用，成功后各项数据责任转移给执行器。

```c
typedef struct xexecutoritem {
	xexecutorproc Proc;
	ptr Data;
	xexecutorfreeproc Destroy;
	ptr DestroyContext;
} xexecutoritem;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Proc` | `xexecutorproc` | 过程指针 |
| `Data` | `ptr` | 数据 |
| `Destroy` | `xexecutorfreeproc` | Destroy |
| `DestroyContext` | `ptr` | DestroyContext |


### `xexecutorconfig`

QueueLimit 是每个 Worker 的硬队列上限；总排队容量等于 Threads 乘 QueueLimit。

```c
typedef struct xexecutorconfig {
	uint32 Threads;
	size_t QueueLimit;
	size_t StackSize;
} xexecutorconfig;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Threads` | `uint32` | 线程数 |
| `QueueLimit` | `size_t` | QueueLimit |
| `StackSize` | `size_t` | 栈大小 |


### `xexecutorstats`

统计区分瞬时负载、累计受理、执行、窃取、取消和拒绝数量。

```c
typedef struct xexecutorstats {
	uint32 Threads;
	size_t QueueLimit;
	size_t Queued;
	size_t Running;
	uint64 Submitted;
	uint64 Completed;
	uint64 Executed;
	uint64 Stolen;
	uint64 Cancelled;
	uint64 Rejected;
	bool Closed;
	bool Cancelling;
} xexecutorstats;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Threads` | `uint32` | 线程数 |
| `QueueLimit` | `size_t` | QueueLimit |
| `Queued` | `size_t` | Queued |
| `Running` | `size_t` | Running |
| `Submitted` | `uint64` | Submitted |
| `Completed` | `uint64` | Completed |
| `Executed` | `uint64` | Executed |
| `Stolen` | `uint64` | Stolen |
| `Cancelled` | `uint64` | Cancelled |
| `Rejected` | `uint64` | Rejected |
| `Closed` | `bool` | Closed |
| `Cancelling` | `bool` | Cancelling |


### `xexecutor`

Executor 是无 Future 的有界高吞吐执行器，与传播结果和取消的 TaskPool 分工。

```c
typedef struct xexecutor xexecutor;
```

不透明句柄或别名；生命周期与所有权见各使用方 API 节。


### `xexecutorproc`

工作过程不返回结果；错误上下文只在当前工作内有效，返回后由执行器清理。

```c
typedef void (*xexecutorproc)(ptr pData);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


### `xexecutorfreeproc`

工作数据析构在过程返回或排队工作被取消后执行一次。

```c
typedef void (*xexecutorfreeproc)(ptr pData, ptr pContext);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


### 常量总表

| 常量 | 值 | 语义 |
|---|---|---|
| `XRT_EXECUTOR_QUEUE_LIMIT_DEFAULT` | `((size_t)1024u)` | QUEUE超限默认值 |
| `XRT_EXECUTOR_THREAD_LIMIT` | `256u` | 线程标识超限 |

## 性能契约

- 创建时按 `Threads * QueueLimit` 预分配全部作业槽。
- 提交、批量提交、窃取和完成不申请通用堆内存。
- 每个 Worker 独立维护双端队列，本地从新端执行，空闲 Worker 从旧端窃取。
- `QueueLimit` 是每个 Worker 的硬上限；满载立即返回 `XERR_AGAIN`。
- 批量提交在一个 Worker 队列中全成或全败，成功后才整体转移数据析构责任。

## 所有权

`xrtExecutorSubmit` 和 `xrtExecutorSubmitBatch` 成功后接管每项 `Destroy`。工作执行完成，或
`xrtExecutorCancel` 丢弃尚未开始的工作时，析构恰好执行一次。提交失败时执行器不会调用析构。

## API

### `xrtExecutorCreate`

创建预分配作业槽、Worker 本地队列和工作窃取线程。

```c
xexecutor* xrtExecutorCreate(const xexecutorconfig* pConfig);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pConfig` | 输入 | 允许空 | 空 = 默认配置；`Threads` 与 `QueueLimit` 零值自动取默认 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 运行中的执行器 | — |
| `NULL` | 配置非法、溢出或分配失败 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — 配置字段非法
- `XERR_RANGE` — `Threads * QueueLimit` 槽位计算溢出
- `XERR_MEMORY` — 作业槽或线程分配失败

#### 范例

[concurrency/executor_tour · 批量](../../examples/concurrency/executor_tour/main.c) · 显式 2 线程 8 槽

```c
xexecutorconfig Config = { 2, 8, 0 };
```


### `xrtExecutorSubmit`

提交一个 detached 工作；成功后接管数据析构，失败时所有权仍属于调用方。

```c
bool xrtExecutorSubmit(
	xexecutor* pExecutor,
	xexecutorproc pProc,
	ptr pData,
	xexecutorfreeproc pDestroy,
	ptr pDestroyContext
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pExecutor` | 输入/输出 | 非空、未关闭 | 目标执行器 |
| `pProc` | 输入 | 非空 | 工作过程 |
| `pData` | 输入 | 任意值 | 过程数据；成功后析构责任移交 |
| `pDestroy` | 输入 | 允许空 | 数据析构过程；空 = 无析构 |
| `pDestroyContext` | 输入 | 任意值 | 原样传给析构过程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已受理；执行完成或被取消丢弃时析构恰好一次 | — |
| `false` | 队列满、已关闭或参数非法 | 数据所有权不变 |

#### 错误

- `XERR_ARGUMENT` — 执行器或过程为空
- `XERR_AGAIN` — 目标 Worker 队列达到 `QueueLimit`（满载背压）
- `XERR_CLOSED` — 执行器已 Close/Cancel

#### 范例

[concurrency/executor · 提交](../../examples/concurrency/executor/main.c) · 千次提交后销毁收口

```c
if ( !xrtExecutorSubmit(
	pExecutor,
	executorExampleRun,
	&Count,
	NULL,
	NULL
) ) {
	(void)xrtExecutorCancel(pExecutor);
```


### `xrtExecutorSubmitBatch`

原子提交一组 detached 工作；整组成功或整组失败，不保证执行顺序。

```c
bool xrtExecutorSubmitBatch(
	xexecutor* pExecutor,
	const xexecutoritem* pItems,
	size_t iCount
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pExecutor` | 输入/输出 | 非空、未关闭 | 目标执行器 |
| `pItems` | 输入 | 非空 | 工作数组（每项含 Proc/Data/Destroy/DestroyContext） |
| `iCount` | 输入 | `> 0` | 工作数量 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 整组受理；析构责任整体移交 | — |
| `false` | 容量不足、已关闭或参数非法 | 整组所有权不变（全成或全败） |

#### 错误

- `XERR_ARGUMENT` — 指针为空或计数为零
- `XERR_AGAIN` — 单 Worker 队列容不下整组
- `XERR_CLOSED` — 已停止受理

#### 范例

[concurrency/executor_tour · 批量](../../examples/concurrency/executor_tour/main.c) · 三项原子受理

```c
if ( !xrtExecutorSubmitBatch(pExecutor, Items, 3u) ) {
	goto Cleanup;
}
```


### `xrtExecutorClose`

停止受理新工作，并让已经受理的工作自然排空。

```c
bool xrtExecutorClose(xexecutor* pExecutor);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pExecutor` | 输入/输出 | 非空 | 目标执行器；幂等 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已停止受理；已受理工作继续执行 | — |
| `false` | 指针为空 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空

#### 范例

参见已注册的 [examples/concurrency/executor_tour/main.c](../../examples/concurrency/executor_tour/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtExecutorClose(pExecutor)
```
### `xrtExecutorCancel`

停止受理，丢弃尚未开始的工作并执行其数据析构；运行中工作不会被强停。

```c
bool xrtExecutorCancel(xexecutor* pExecutor);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pExecutor` | 输入/输出 | 非空 | 目标执行器 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已停止受理；排队工作的析构被立即执行 | — |
| `false` | 指针为空 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空

#### 范例

[concurrency/executor · 失败路径](../../examples/concurrency/executor/main.c) · 提交失败即取消销毁

```c
	(void)xrtExecutorCancel(pExecutor);
	(void)xrtExecutorDestroy(pExecutor);
	return 2;
```


### `xrtExecutorWait`

永久等待已经关闭的执行器排空；Executor Worker 不能等待自身。

```c
xwaitresult xrtExecutorWait(xexecutor* pExecutor);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pExecutor` | 输入 | 非空、已关闭 | 目标执行器 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已排空 | — |
| `XWAIT_ERROR` | 未关闭、参数非法或本执行器 Worker 调用 | 错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — 指针为空
- `XERR_STATE` — 未先 Close，或从本执行器 Worker 线程等待自身

#### 范例

[concurrency/executor_tour · 收口](../../examples/concurrency/executor_tour/main.c) · Close 后三形态依次核对

```c
	(xrtExecutorWait(pExecutor) != XWAIT_OK) ||
	!xrtExecutorGet(pExecutor, &Stats) ||
	!Stats.Closed ||
```


### `xrtExecutorWaitFor`

在相对毫秒数内等待已经关闭的执行器排空。

```c
xwaitresult xrtExecutorWaitFor(xexecutor* pExecutor, int64 iTimeout);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pExecutor` | 输入 | 非空 | 目标执行器 |
| `iTimeout` | 输入 | 毫秒 | 相对时限 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 已排空（排空优先于超时） | — |
| `XWAIT_TIMEOUT` | 到期未排空 | 不设置错误 |
| `XWAIT_ERROR` | 同 `xrtExecutorWait` 的失败条件 | 错误经 `xrtGetError()` 报告 |

#### 错误

- 同 `xrtExecutorWait`（`XERR_ARGUMENT` / `XERR_STATE`）

#### 范例

参见已注册的 [examples/concurrency/executor_tour/main.c](../../examples/concurrency/executor_tour/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtExecutorWaitFor(pExecutor,
			INT64_C(3000))
```
### `xrtExecutorIsCurrent`

查询当前原生控制上下文是否属于指定的活跃执行器。供独立扩展的阻塞门面在等待前
拒绝自身工作依赖，避免单 Worker 把后续作业等住。不是运行数量或队列空闲判断。

```c
bool xrtExecutorIsCurrent(const xexecutor* pExecutor);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pExecutor` | 输入 | 允许空；非空时调用者保证对象活跃 | 待判断的执行器 |

#### 返回值

| 返回 | 含义 | 状态 |
|---|---|---|
| `true` | 当前线程是其 Worker，或正执行它的排队取消析构 | 包括 Worker 中的 Proc、Drop、worker-exit 回调 |
| `false` | 空参数、外部控制线程或无该执行器上下文 | 不改变受理、关闭、统计或所有权 |

嵌套跨执行器取消时，当前线程可以同时属于多个执行器的控制上下文；查询逐个匹配，
内部取消返回后其上下文即消失。全部 Worker join 后执行的退出上下文 Drop 不属于
Worker／排队取消上下文。这个查询不提供对象引用，也不授权销毁或动态库卸载。

#### 错误

不设置或替换调用线程的现有错误。正常 Core 上下文建立后，每次查询不申请堆存储。
Worker 使用已有 TLS／原生线程回退；其他调用者查询已有同步回调登记表，可能取得
内部锁。和普通原生控制接口一样，不能在 ownership freeze 内调用；拥有图使用专门
的 ownership adapters。本接口没有无锁、无等待或整个运行时零开销的承诺。

#### 范例

完整可运行示例：[executor_current](../../examples/concurrency/executor_current/main.c)。
它只创建一个 Worker，提交依赖作业后检查上下文并返回，让该依赖获得执行机会。

```c
if (xrtExecutorIsCurrent(pool)) {
    /* Return a local self-dependency error before a blocking facade waits. */
    return false;
}
```

### `xrtExecutorGet`

复制当前负载和累计统计快照。

即使其他线程正在提交、执行或取消任务，同一次成功查询也满足以下关系。

- `Submitted = Queued + Running + Completed`
- `Completed = Executed + Cancelled`

取消项从队列摘除后计入 `Running`，直到清理结束才计入 `Cancelled` 和 `Completed`。
因此取消期间 `Running` 可以大于 `Threads`。`Stolen`、`Rejected` 和关闭状态分别读取。
关闭后需要确认任务已排空时，请调用 `xrtExecutorWaitFor` 或 `xrtExecutorWait`。

```c
bool xrtExecutorGet(
	const xexecutor* pExecutor,
	xexecutorstats* pStats
);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pExecutor` | 输入 | 非空 | 目标执行器 |
| `pStats` | 输出 | 非空 | 接收 Threads/QueueLimit/Queued/Running 与 Submitted/Completed/Executed/Stolen/Cancelled/Rejected |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 任务负载和完成计数一致的快照已写入 | — |
| `false` | 指针为空 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 任一指针为空

#### 范例

参见已注册的 [examples/concurrency/executor_tour/main.c](../../examples/concurrency/executor_tour/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtExecutorGet(pExecutor, &Stats)
```
### `xrtExecutorDestroy`

关闭、排空、停止 Worker 并释放执行器；Worker 不能销毁自身执行器。

```c
bool xrtExecutorDestroy(xexecutor* pExecutor);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pExecutor` | 输入 | 允许空 | 空 = 空操作 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已关闭、排空并释放 | — |
| `false` | 参数非法或 Worker 自销毁 | 对象保留；错误经 `xrtGetError()` 报告 |

#### 错误

- `XERR_ARGUMENT` — 指针为空（非空操作路径）
- `XERR_STATE` — 从本执行器 Worker 线程销毁自身

#### 范例

[concurrency/executor · 收口](../../examples/concurrency/executor/main.c) · 内部执行 Close+排空+释放

```c
if ( !xrtExecutorDestroy(pExecutor) ) {
	return 3;
}
printf("completed: %u\n", xrtAtomic32Load(&Count, XMEMORY_ACQUIRE));
```


## 示例

```c
xexecutor* pExecutor = xrtExecutorCreate(NULL);

xrtExecutorSubmit(pExecutor, run, pData, destroy, pContext);
xrtExecutorClose(pExecutor);
xrtExecutorWait(pExecutor);
xrtExecutorDestroy(pExecutor);
```

完整示例位于 `examples/concurrency/executor/main.c` 与 `examples/concurrency/executor_tour/main.c`。

## 原生对象与异步协议补充参考

拥有图引用描述实际强引用边，不是额外 pin；适配器要求精确策略身份和静止条件，只在准入成功后使用准备、接管和释放协议。普通查询与非等待拒绝须按各接口契约区分。

### `xexecutordataownershipv1`

```c
typedef struct xexecutordataownershipv1 {
	size_t size;
	xexecutorproc Proc;
	xexecutorfreeproc Drop;
	const xrtownershipops* Ops;
} xexecutordataownershipv1;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 策略结构的字节大小，用于版本与形状校验。 |
| `Proc` | `xexecutorproc` | 工作过程回调。 |
| `Drop` | `xexecutorfreeproc` | 释放当前拥有引用的回调。 |
| `Ops` | `const xrtownershipops*` | 精确匹配的所有权计数和追踪操作表。 |


字段、回调签名和版本布局如上；须与本模块相应操作的所有权、静止及精确策略身份契约配对。


### `xexecutorowneditemv1`

```c
typedef struct xexecutorowneditemv1 {
	ptr Data;
	const xexecutordataownershipv1* Policy;
} xexecutorowneditemv1;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Data` | `ptr` | 拥有型上下文或负载地址。 |
| `Policy` | `const xexecutordataownershipv1*` | 与负载配对的精确策略描述符。 |


字段、回调签名和版本布局如上；须与本模块相应操作的所有权、静止及精确策略身份契约配对。


### `xexecutorworkerexitownershipv1`

```c
typedef struct xexecutorworkerexitownershipv1 {
	size_t size;
	xexecutorproc Exit;
	xexecutorfreeproc Drop;
	const xrtownershipops* Ops;
} xexecutorworkerexitownershipv1;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `size` | `size_t` | 策略结构的字节大小，用于版本与形状校验。 |
| `Exit` | `xexecutorproc` | 工作线程退出阶段执行的回调。 |
| `Drop` | `xexecutorfreeproc` | 释放当前拥有引用的回调。 |
| `Ops` | `const xrtownershipops*` | 精确匹配的所有权计数和追踪操作表。 |


字段、回调签名和版本布局如上；须与本模块相应操作的所有权、静止及精确策略身份契约配对。
### `xrtExecutorCreateOwnedExitV1`

Success consumes ONE Data reference. Failure consumes none and invokes no
Exit/Drop, including partial native-thread creation rollback. Unlike plain
Create, Close+drain stops these workers; Wait includes every Exit tail.
Native queue statistics still count jobs only. Exit records semantic errors
in its owned context; it cannot change physical completion into a lost
native creator. NULL Data/policy are invalid; use plain Create without it.

公开声明与相关策略见 [executor.h](../../include/xrt/executor.h)。

```c
xexecutor* xrtExecutorCreateOwnedExitV1(const xexecutorconfig* pConfig, ptr pData, const xexecutorworkerexitownershipv1* pPolicy);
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

[同模块资源的基础组合示例](../../examples/concurrency/executor/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtExecutorJobOwnershipAdapterV1`

Match an admitted resident Data policy identity BEFORE following its fields.
A pinned completed slot is not reused and keeps its containing allocation
alive, even after Executor destruction. Outputs change only on success.

公开声明与相关策略见 [executor.h](../../include/xrt/executor.h)。

```c
const xrtownershipadapterv1* xrtExecutorJobOwnershipAdapterV1(xrtownershipref Reference, const xexecutordataownershipv1* const* pPolicies, size_t iPolicyCount, const xrtownershippreparationv1** ppPreparation);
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

[同模块资源的基础组合示例](../../examples/concurrency/executor/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtExecutorJobOwnershipQuiescenceV1Get`

返回该原生对象或异步结果的常驻只读策略描述符，供精确身份匹配使用。

公开声明与相关策略见 [executor.h](../../include/xrt/executor.h)。

```c
const xrtownershipquiescencev1* xrtExecutorJobOwnershipQuiescenceV1Get(void);
```

#### 参数

无参数。


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

返回库内常驻只读策略，调用本身不分配动态内存。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/executor/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtExecutorOwnership`

Read under the entire graph's exclusive ownership freeze. Queued slots own
their actual Data and one containing Executor reference. Active callbacks,
cleanup tails and native entries refuse Count. Legacy opaque queued items
refuse admission; worker/control allocations are uniquely contained, not
fabricated reference-counted nodes. Preparation closes admission and drains
original work, then joins at zero timeout outside freeze; it never cancels
work to manufacture readiness. Clear requires physical join.

公开声明与相关策略见 [executor.h](../../include/xrt/executor.h)。

```c
xrtownershipref xrtExecutorOwnership(const xexecutor* pExecutor);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pExecutor` | 执行器句柄；调用方须按相应生命周期契约保持目标有效。 |


#### 返回值

返回声明中的状态、身份或计数；枚举取值见本模块类型及稳定契约。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/executor/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtExecutorOwnershipAdapterV1`

验证物理所有权描述、精确策略身份和静止条件，成功时返回接管适配器及相应准备协议。

公开声明与相关策略见 [executor.h](../../include/xrt/executor.h)。

```c
const xrtownershipadapterv1* xrtExecutorOwnershipAdapterV1(xrtownershipref Reference, const xrtownershippreparationv1** ppPreparation);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `Reference` | 借用的物理对象与精确 Count/Trace 操作表身份；不增加普通拥有引用。 |
| `ppPreparation` | 适配成功后返回的准备协议描述符；只有准入成功后才能使用。 |


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

空指针表示对象、精确策略或静止条件不满足；准入拒绝不等同于系统调用失败，不得对拒绝的对象继续执行接管协议。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/executor/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtExecutorOwnershipAdapterV2`

V1 refuses a live owned exit context. V2 matches its exact registered policy
identity BEFORE Count/Trace. Equal descriptor copies are not authority.
Unknown/BUSY leaves output unchanged; plain executors are still admitted.

公开声明与相关策略见 [executor.h](../../include/xrt/executor.h)。

```c
const xrtownershipadapterv1* xrtExecutorOwnershipAdapterV2(xrtownershipref Reference, const xexecutorworkerexitownershipv1* const* pPolicies, size_t iPolicyCount, const xrtownershippreparationv1** ppPreparation);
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

[同模块资源的基础组合示例](../../examples/concurrency/executor/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtExecutorOwnershipQuiescenceV1Get`

返回该原生对象或异步结果的常驻只读策略描述符，供精确身份匹配使用。

公开声明与相关策略见 [executor.h](../../include/xrt/executor.h)。

```c
const xrtownershipquiescencev1* xrtExecutorOwnershipQuiescenceV1Get(void);
```

#### 参数

无参数。


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

返回库内常驻只读策略，调用本身不分配动态内存。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/executor/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtExecutorSubmitOwnedBatchV1`

按拥有型条目批量提交工作；已受理和未受理条目的释放责任按批提交契约划分。

公开声明与相关策略见 [executor.h](../../include/xrt/executor.h)。

```c
bool xrtExecutorSubmitOwnedBatchV1(xexecutor* pExecutor, const xexecutorowneditemv1* pItems, size_t iCount);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pExecutor` | 执行器句柄；调用方须按相应生命周期契约保持目标有效。 |
| `pItems` | 工作条目、订阅分支或拥有型切片数组；与有效数量及接管规则配对。 |
| `iCount` | 对应输入数组的有效元素数量。 |


#### 返回值

| 返回 | 含义 | 状态约定 |
|---|---|---|
| `true` | 操作完成或满足声明中的条件 | 按上述契约使用结果 |
| `false` | 操作拒绝或条件不成立 | 区分正常拒绝与实际错误 |


#### 错误

依照上述参数、状态和回调契约处理拒绝；需要错误详情时读取 `xrtGetError()`。条件查询与非等待接口的正常拒绝不得当作部分成功。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/executor/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtExecutorSubmitOwnedV1`

Same bounded, allocation-free admission as Submit/SubmitBatch. Batch is
all-or-nothing; each item transfers a separate actual Data reference.

公开声明与相关策略见 [executor.h](../../include/xrt/executor.h)。

```c
bool xrtExecutorSubmitOwnedV1(xexecutor* pExecutor, ptr pData, const xexecutordataownershipv1* pPolicy);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pExecutor` | 执行器句柄；调用方须按相应生命周期契约保持目标有效。 |
| `pData` | 交给操作或回调的用户上下文；接管点和失败时释放责任见当前接口的所有权契约。 |
| `pPolicy` | 对象或操作要求的精确策略描述符，生命周期覆盖受理的上下文。 |


#### 返回值

| 返回 | 含义 | 状态约定 |
|---|---|---|
| `true` | 操作完成或满足声明中的条件 | 按上述契约使用结果 |
| `false` | 操作拒绝或条件不成立 | 区分正常拒绝与实际错误 |


#### 错误

依照上述参数、状态和回调契约处理拒绝；需要错误详情时读取 `xrtGetError()`。条件查询与非等待接口的正常拒绝不得当作部分成功。


#### 范例

[同模块资源的基础组合示例](../../examples/concurrency/executor/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。
