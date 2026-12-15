# Event deadline waiter

Select `XRT_MODULE_EVENT_WAITER` before including `<xrt.h>`, or include
`<xrt/features.h>` before the direct `<xrt/event_waiter.h>` header. The leaf depends
only on event/sync/wait/time/Core, not thread creation, executors or networking.
It provides an explicitly owned reusable deadline context for an existing event.
There is no timer thread, callback, shared runtime, busy poll or requested heap
allocation. On Windows it owns one native nonperiodic timer handle; POSIX reuses
the borrowed event condition. It calls no global/process timer-resolution API;
kernel clock/power effects are not claimed to be zero or qualified here.

## Choosing the wait path

Use `xrtEventWaitFor` for ordinary timeouts. For repeated short deadlines on
Windows, initialize one `xeventwaiter` per waiting thread and event. Reuse it
on that thread, then call `xrtEventWaiterUnit` before releasing the event.
Other threads can signal the borrowed event. Use flags zero if the standard
timer is acceptable. Request `XRT_EVENT_WAITER_REQUIRE_PRECISE` when a fallback
would break the application's backend requirements. Check the result of Init
and inspect `xrtEventWaiterGet` before drawing conclusions from timings.
On POSIX both paths use the same event condition.

Run `python tools/measure_performance.py --compiler gcc --profiles event_waiter --report out/wait.json`
on the target host. The profile requests 256 one-millisecond timeouts per mode.
It records the backend (0 platform, 1 Windows high resolution, 2 Windows
standard, 3 POSIX monotonic), native timer count and sample count as facts.
Compare P99 overshoot and CPU per wait under the same conditions. Per-run P50,
maximum overshoot and wall time are observations. A measured P99 cannot guarantee
a deadline under load.

The [Microsoft CreateWaitableTimerEx documentation](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createwaitabletimerexw)
defines the high-resolution flag (Windows10 version1803+). The
[waitable timer lifecycle](https://learn.microsoft.com/en-us/windows/win32/sync/waitable-timer-objects)
defines rearming/reset and cancellation. No implementation source was copied.

## Types and capability

```c
typedef union xeventwaiter {
    uint64 Alignment;
    uint8 Storage[XRT_EVENT_WAITER_STORAGE_SIZE];
} xeventwaiter;
typedef enum xeventwaiterbackend {
    XEVENT_WAITER_PLATFORM=0,
    XEVENT_WAITER_WINDOWS_HIGH_RESOLUTION,
    XEVENT_WAITER_WINDOWS_STANDARD,
    XEVENT_WAITER_POSIX_MONOTONIC
} xeventwaiterbackend;
typedef struct xeventwaiterinfo {
    size_t StorageBytes;
    xeventwaiterbackend Backend;
    uint32 NativeTimers;
} xeventwaiterinfo;
```

`XRT_EVENT_WAITER_STORAGE_SIZE` is40 bytes on Windows and32 on POSIX, aligned by
Alignment; no feature selection changes that platform's layout. `Storage` is
opaque. `StorageBytes` reports that context size, `Backend` reports the actual
mechanism, and `NativeTimers` is1 on Windows,0 on POSIX. The separate borrowed
event/native handle is not counted as waiter-owned storage/timers. Metadata is
immutable until caller-exclusive Unit, so another thread can inspect it while
the owner waits, provided no Init/Unit races with it.

`XRT_EVENT_WAITER_REQUIRE_PRECISE` is flag bit1. Flags0 prefers the precise backend
but permits a reported fallback: Windows standard waitable timer or POSIX platform
event condition. REQUIRE_PRECISE rejects a missing high-resolution Windows timer
or non-monotonic POSIX condition with UNSUPPORTED. Native resource/permission
errors never trigger silent fallback. This is a backend selection contract,
not an upper bound on hardware, kernel scheduling, wake or application latency.

## API and ownership

```c
bool xrtEventWaiterInit(xeventwaiter* Waiter,xevent* Event,uint32 Flags);
bool xrtEventWaiterUnit(xeventwaiter* Waiter);
xwaitresult xrtEventWaiterWaitFor(xeventwaiter* Waiter,int64 Timeout);
bool xrtEventWaiterGet(const xeventwaiter* Waiter,xeventwaiterinfo* Info);
```

Init borrows an initialized Event through successful Unit. Waiter storage must be
uninitialized and disjoint from Event; unknown flags/invalid spans fail without
writing it. Success consumes only the new native timer, not Event. Failure
preserves storage and releases new resources. Do not initialize live storage
again. WaitFor belongs to the native Init thread. Signal/reset the event with
ordinary EventSet/EventReset; manual/auto-reset behavior and competing waiters
remain ordinary event semantics. A shared auto event is not a broadcast channel.

Timeout is relative signed milliseconds: -1 forever,0 poll, positive finite.
Values below-1 and foreign-owner calls fail without consuming a signal. A ready
event wins over timeout. One original monotonic budget survives backend/spurious
wakes; no restart of the full interval. Very large finite budgets are chunked
before outward conversion to signed100ns durations, avoiding overflow. Timer
signals do not consume Event. The event is first in the native wait set; after an
event wins the timer is cancelled. Each next finite wait resets/rearms the timer,
so a late/cancelled timer signal cannot shorten its new budget. Infinite waits
need no timer arming. Backend failure is observable and may have consumed a ready
event; errors are not misreported as normal timeouts.

Unit is caller-exclusive with no live WaitFor. It can run on a different thread
after a physical handoff/join. It releases only the owned timer, clears storage
on success, and leaves a valid context intact on native close failure for retry.
Owner error-handler reentry while actively waiting is rejected as STATE/busy.
No API makes concurrent Unit/reinitialization or destruction/reuse of borrowed
Event safe. Get rejects output aliases with either public storage object.

Success and normal timeout preserve ambient XRT error. Failures set structured
errors in `xrt.event_waiter` with Operation/SystemCode; clock failures may retain
`xrt.time`. ARGUMENT covers invalid flags/spans/outputs/timeouts; STATE covers
uninitialized context/event, foreign owner or active cleanup; UNSUPPORTED covers
strict precision rejection; IO covers native operations. Diagnostic allocation
failure may replace a diagnostic with MEMORY, consistently with other Core APIs.

## Runnable example, costs and qualification

```sh
python tools/build.py --compiler gcc --suite event_waiter --cflag=-O2
python tools/build.py --compiler gcc --suite event_waiter_tests --cflag=-O2
python tools/package.py --compiler gcc --suite event_waiter --kind static --verify
python tools/package.py --compiler gcc --suite event_waiter --kind shared --verify
python tools/measure_performance.py --compiler gcc --profiles event_waiter --smoke
```

The `concurrency_event_waiter_main` example signals/polls, waits5ms, releases the
context, then proves the borrowed event is still usable. Expected `[PASS]` reports
the backend/timer count/storage size. It needs no external service/files and
releases all resources. No observed overshoot is asserted as a tight CI bound.
Windows finite waits add ready polling, monotonic clock reads, timer arm,
two-object wait and event-won timer cancel; this is not zero syscall/call overhead.
POSIX delegates to the existing event absolute condition wait. There are no
per-wait copies/allocations of business data or per-wait native handle creation.
One native handle/context per waiter is explicit; benchmark CPU counters exclude
system-wide interrupt/power costs, and a measured zero CPU delta is not proof of
zero CPU work.

Public tests cover auto/manual reset, outward deadlines, event interruption,
large/infinite budgets, owner guard and physical cleanup handoff, alias/span
rejection,20,000 ready cycles,32 armed cycles and1,000 requested-heap-free context
lifetimes. Native Windows fault tests cover unsupported/fallback/resource errors,
diagnostic OOM, arm/wait/cancel/unit errors, retry and active cleanup reentry;
handle counts return to baseline. POSIX tests construct a real realtime-condition
fallback and prove strict rejection/default behavior. Modular/single, sanitizer,
static/shared consumer, trim, size and timing evidence are recorded separately.
This prerequisite does not itself integrate xcron, qualify native Linux, or
complete pinned throughput/P99/CPU/power/72h production acceptance.

## 补充类型

### `xeventwaiter`

调用方提供的等待上下文。初始化后保持地址稳定，销毁前保持借用事件有效。

```c
typedef union xeventwaiter {uint64 Alignment;uint8 Storage[XRT_EVENT_WAITER_STORAGE_SIZE];} xeventwaiter;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Alignment` | `uint64` | 保证上下文所需对齐 |
| `Storage` | `uint8[XRT_EVENT_WAITER_STORAGE_SIZE]` | 后端私有存储，调用方不得解释 |

### `xeventwaiterbackend`

由等待上下文的能力查询报告实际采用的计时后端。

```c
typedef enum xeventwaiterbackend {
    XEVENT_WAITER_PLATFORM=0,XEVENT_WAITER_WINDOWS_HIGH_RESOLUTION,
    XEVENT_WAITER_WINDOWS_STANDARD,XEVENT_WAITER_POSIX_MONOTONIC
} xeventwaiterbackend;
```

| 值 | 语义 |
|---|---|
| `XEVENT_WAITER_PLATFORM` | 平台默认等待 |
| `XEVENT_WAITER_WINDOWS_HIGH_RESOLUTION` | Windows 高分辨率定时器 |
| `XEVENT_WAITER_WINDOWS_STANDARD` | Windows 标准定时器 |
| `XEVENT_WAITER_POSIX_MONOTONIC` | POSIX 单调时钟条件等待 |

### `xeventwaiterinfo`

等待上下文的只读能力快照。选择精细定时器不保证线程的调度延迟。

```c
typedef struct xeventwaiterinfo {size_t StorageBytes;xeventwaiterbackend Backend;uint32 NativeTimers;} xeventwaiterinfo;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `StorageBytes` | `size_t` | 上下文存储字节数 |
| `Backend` | `xeventwaiterbackend` | 实际后端 |
| `NativeTimers` | `uint32` | 持有的原生定时器数量 |

## 等待上下文操作

### `xrtEventWaiterGet`

读取实际后端和存储能力，可与所有者的等待并发。

```c
bool xrtEventWaiterGet(const xeventwaiter* Waiter,xeventwaiterinfo* Info);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Waiter` | 输入 | 已初始化 | 允许与等待并发，禁止并发销毁 |
| `Info` | 输出 | 独立可写 | 接收布局与计时能力 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 写入能力快照 | — |
| `false` | 不发布快照 | 见下文 |

#### 错误

`XERR_ARGUMENT` 表示输出无效或重叠，`XERR_STATE` 表示上下文状态无效。

#### 范例

[concurrency/event_waiter](../../examples/concurrency/event_waiter/main.c) · 同一事件与等待上下文的生命周期。

```c
xrtEventWaiterGet(&Waiter,&Info)
```

### `xrtEventWaiterInit`

借用事件并建立可复用的单调时限等待上下文，后续等待由初始化线程执行。

```c
bool xrtEventWaiterInit(xeventwaiter* Waiter,xevent* Event,uint32 Flags);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Waiter` | 输出 | 未初始化 | 为等待上下文预留的独立存储 |
| `Event` | 输入 | 已初始化 | 借用到上下文销毁，不与其重叠 |
| `Flags` | 输入 | 0 或 `XRT_EVENT_WAITER_REQUIRE_PRECISE` | 控制是否允许后端回退 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已选择后端并完成初始化 | — |
| `false` | 保持原存储和事件不变，释放新增资源 | 见下文 |

#### 错误

`XERR_ARGUMENT` 表示标志或存储无效。要求精细后端而系统不支持时报 `XERR_UNSUPPORTED`。

#### 范例

[concurrency/event_waiter](../../examples/concurrency/event_waiter/main.c) · 同一事件与等待上下文的生命周期。

```c
xrtEventWaiterInit(&Waiter,&Event,0)
```

### `xrtEventWaiterUnit`

在全部等待退出后独占销毁上下文。完成线程交接后可由其他线程执行。

```c
bool xrtEventWaiterUnit(xeventwaiter* Waiter);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Waiter` | 输入输出 | 独占存储 | 调用方持有的等待上下文 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 释放原生计时资源并清空存储，事件仍由调用方持有 | — |
| `false` | 未成功销毁，不能复用存储 | 见下文 |

#### 错误

等待期间重入会被拒绝。无效上下文报参数或状态错误。

#### 范例

[concurrency/event_waiter](../../examples/concurrency/event_waiter/main.c) · 同一事件与等待上下文的生命周期。

```c
xrtEventWaiterUnit(&Waiter)
```

### `xrtEventWaiterWaitFor`

在初始化线程按单调时限等待。就绪优先于超时，自动复位事件只消费一个信号。

```c
xwaitresult xrtEventWaiterWaitFor(xeventwaiter* Waiter,int64 Timeout);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Waiter` | 输入输出 | 独占存储 | 调用方持有的等待上下文 |
| `Timeout` | 输入 | 毫秒，最小为 -1 | 负一无限等待，零仅检查当前状态 |

#### 返回值

| 返回 | 含义 |
|---|---|
| `XWAIT_OK` | 已收到信号 |
| `XWAIT_TIMEOUT` | 预算耗尽，未收到信号 |
| `XWAIT_ERROR` | 检查参数、线程归属和原生后端错误 |

#### 错误

无效超时或线程不符不会消费信号。原生后端失败时信号可已被消费。

#### 范例

[concurrency/event_waiter](../../examples/concurrency/event_waiter/main.c) · 同一事件与等待上下文的生命周期。

```c
xrtEventWaiterWaitFor(&Waiter,0)
```
