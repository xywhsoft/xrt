# Process API

`<xrt/process.h>` 提供直接执行、真实标准流管道、等待、退出状态和进程树控制。详细设计与平台约束见 [Process 设计](../design/process.md)。

## 类型与常量

### `xprocesserror`

xrt.process 域错误码稳定区分配置、平台操作和资源边界。

```c
typedef enum xprocesserror {
	XPROCESS_ERROR_ARGUMENT = 1,
	XPROCESS_ERROR_CONFIG,
	XPROCESS_ERROR_COMMAND,
	XPROCESS_ERROR_ENVIRONMENT,
	XPROCESS_ERROR_PIPE,
	XPROCESS_ERROR_SPAWN,
	XPROCESS_ERROR_OPEN,
	XPROCESS_ERROR_WAIT,
	XPROCESS_ERROR_READ,
	XPROCESS_ERROR_WRITE,
	XPROCESS_ERROR_CLOSE,
	XPROCESS_ERROR_SIGNAL,
	XPROCESS_ERROR_CALLBACK,
	XPROCESS_ERROR_TERMINAL,
	XPROCESS_ERROR_THREAD,
	XPROCESS_ERROR_LIMIT
} xprocesserror;
```

| 值 | 语义 |
|---|---|
| `XPROCESS_ERROR_ARGUMENT` | 参数非法 |
| `XPROCESS_ERROR_CONFIG` | 配置非法 |
| `XPROCESS_ERROR_COMMAND` | 失败 |
| `XPROCESS_ERROR_ENVIRONMENT` | 失败 |
| `XPROCESS_ERROR_PIPE` | 失败 |
| `XPROCESS_ERROR_SPAWN` | 失败 |
| `XPROCESS_ERROR_OPEN` | 失败 |
| `XPROCESS_ERROR_WAIT` | 失败 |
| `XPROCESS_ERROR_READ` | 读方向 |
| `XPROCESS_ERROR_WRITE` | 写方向 |
| `XPROCESS_ERROR_CLOSE` | 失败 |
| `XPROCESS_ERROR_SIGNAL` | 失败 |
| `XPROCESS_ERROR_CALLBACK` | 回调失败 |
| `XPROCESS_ERROR_TERMINAL` | 失败 |
| `XPROCESS_ERROR_THREAD` | 线程标识 |
| `XPROCESS_ERROR_LIMIT` | 缓冲上限 |


### `xprocesstarget`

直接执行不经过命令解释器；Shell 模式只用于明确需要解释语法的命令。

```c
typedef enum xprocesstarget {
	XPROCESS_EXEC = 0,
	XPROCESS_SHELL = 1
} xprocesstarget;
```

| 值 | 语义 |
|---|---|
| `XPROCESS_EXEC` | 直接执行形态 |
| `XPROCESS_SHELL` | 系统 Shell 形态 |


### `xprocessiomode`

标准流可以继承、建立父子管道、连接空设备或复制调用方原生句柄。

```c
typedef enum xprocessiomode {
	XPROCESS_IO_INHERIT = 0,
	XPROCESS_IO_PIPE,
	XPROCESS_IO_NULL,
	XPROCESS_IO_HANDLE,
	XPROCESS_IO_MERGE
} xprocessiomode;
```

| 值 | 语义 |
|---|---|
| `XPROCESS_IO_INHERIT` | 系统 IO 失败 |
| `XPROCESS_IO_PIPE` | 系统 IO 失败 |
| `XPROCESS_IO_NULL` | 空值 |
| `XPROCESS_IO_HANDLE` | 系统 IO 失败 |
| `XPROCESS_IO_MERGE` | 合并到另一管道（仅 STDERR 可选） |


### `xprocessstream`

标准流标识同时用于读写、关闭、原生句柄和输出回调。

```c
typedef enum xprocessstream {
	XPROCESS_STDIN = 0,
	XPROCESS_STDOUT,
	XPROCESS_STDERR
} xprocessstream;
```

| 值 | 语义 |
|---|---|
| `XPROCESS_STDIN` | 标准输入流 |
| `XPROCESS_STDOUT` | 标准输出 |
| `XPROCESS_STDERR` | 标准错误流 |


### `xprocessstate`

成功启动后的进程只有运行与退出两种公共状态。

```c
typedef enum xprocessstate {
	XPROCESS_RUNNING = 0,
	XPROCESS_EXITED = 1
} xprocessstate;
```

| 值 | 语义 |
|---|---|
| `XPROCESS_RUNNING` | XPROCESS运行中 |
| `XPROCESS_EXITED` | 已退出 |


### `xprocessexitkind`

正常退出、信号退出和平台等待失败保持互斥。

```c
typedef enum xprocessexitkind {
	XPROCESS_EXIT_NONE = 0,
	XPROCESS_EXIT_CODE,
	XPROCESS_EXIT_SIGNAL,
	XPROCESS_EXIT_LOST
} xprocessexitkind;
```

| 值 | 语义 |
|---|---|
| `XPROCESS_EXIT_NONE` | 无 |
| `XPROCESS_EXIT_CODE` | 退出码终态 |
| `XPROCESS_EXIT_SIGNAL` | 信号终态 |
| `XPROCESS_EXIT_LOST` | 退出码丢失 |


### `xprocessstop`

停止强度逐级增加，KILL_TREE 以创建时的进程组为边界。

```c
typedef enum xprocessstop {
	XPROCESS_STOP_NONE = 0,
	XPROCESS_STOP_INTERRUPT,
	XPROCESS_STOP_TERMINATE,
	XPROCESS_STOP_KILL,
	XPROCESS_STOP_KILL_TREE
} xprocessstop;
```

| 值 | 语义 |
|---|---|
| `XPROCESS_STOP_NONE` | 无 |
| `XPROCESS_STOP_INTERRUPT` | 中断（Ctrl+C/SIGINT） |
| `XPROCESS_STOP_TERMINATE` | 温和终止 |
| `XPROCESS_STOP_KILL` | 强制结束 |
| `XPROCESS_STOP_KILL_TREE` | 结束进程树 |


### `xprocessio`

HANDLE 模式借用原生句柄，Spawn 在返回前完成复制，不接管调用方句柄。

```c
typedef struct xprocessio {
	xprocessiomode Mode;
	intptr_t Handle;
} xprocessio;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Mode` | `xprocessiomode` | 模式 |
| `Handle` | `intptr_t` | 平台句柄 |


### `xprocessenv`

Value 为空表示从子进程环境删除变量，非空值允许为空字符串。

```c
typedef struct xprocessenv {
	cstr Name;
	cstr Value;
} xprocessenv;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Name` | `cstr` | 名称 |
| `Value` | `cstr` | 值 |


### `xprocessstatus`

退出状态由进程对象保存，成功等待后可重复读取。

```c
typedef struct xprocessstatus {
	xprocessexitkind Kind;
	int32 Code;
	int32 Signal;
	xprocessstop Stop;
	bool CoreDumped;
} xprocessstatus;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Kind` | `xprocessexitkind` | 错误种类 |
| `Code` | `int32` | 错误码 |
| `Signal` | `int32` | Signal |
| `Stop` | `xprocessstop` | Stop |
| `CoreDumped` | `bool` | CoreDumped |


### `xprocessconfig`

配置中的全部字符串、数组和原生句柄只借用到 Spawn 返回。 Args 不包含 argv[0]；Arg0 为空时直接使用 Program。

```c
typedef struct xprocessconfig {
	xprocesstarget Target;
	cstr Program;
	cstr Arg0;
	const cstr* Args;
	size_t ArgCount;
	cstr Command;
	cstr WorkDir;
	const xprocessenv* Env;
	size_t EnvCount;
	bool InheritEnv;
	bool NewGroup;
	bool NewConsole;
	bool HideWindow;
	bool Terminal;
	uint32 Columns;
	uint32 Rows;
	xprocessio Stdin;
	xprocessio Stdout;
	xprocessio Stderr;
} xprocessconfig;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Target` | `xprocesstarget` | 目标视图 |
| `Program` | `cstr` | Program |
| `Arg0` | `cstr` | Arg0 |
| `Args` | `const cstr*` | Args |
| `ArgCount` | `size_t` | ArgCount |
| `Command` | `cstr` | Command |
| `WorkDir` | `cstr` | WorkDir |
| `Env` | `const xprocessenv*` | Env |
| `EnvCount` | `size_t` | EnvCount |
| `InheritEnv` | `bool` | InheritEnv |
| `NewGroup` | `bool` | NewGroup |
| `NewConsole` | `bool` | NewConsole |
| `HideWindow` | `bool` | HideWindow |
| `Terminal` | `bool` | Terminal |
| `Columns` | `uint32` | Columns |
| `Rows` | `uint32` | Rows |
| `Stdin` | `xprocessio` | Stdin |
| `Stdout` | `xprocessio` | Stdout |
| `Stderr` | `xprocessio` | Stderr |


### `xprocessoverflow`

捕获达到上限时可以失败、保留开头或保留结尾。

```c
typedef enum xprocessoverflow {
	XPROCESS_OVERFLOW_ERROR = 0,
	XPROCESS_OVERFLOW_KEEP_FIRST,
	XPROCESS_OVERFLOW_KEEP_LAST
} xprocessoverflow;
```

| 值 | 语义 |
|---|---|
| `XPROCESS_OVERFLOW_ERROR` | 失败 |
| `XPROCESS_OVERFLOW_KEEP_FIRST` | 溢出 |
| `XPROCESS_OVERFLOW_KEEP_LAST` | 保留上一次 |


### `xprocessrunoptions`

Run 选项把等待控制、输入、捕获边界和流式观察集中在一个稳定结构中。 Timeout 为 XRT_WAIT_FOREVER 时不超时；Cancel 只借用到 Run 返回。

```c
typedef struct xprocessrunoptions {
	xbytesview Input;
	int64 Timeout;
	xcancel* Cancel;
	int64 StopGrace;
	size_t StdoutLimit;
	size_t StderrLimit;
	xprocessoverflow Overflow;
	xprocessoutputproc Output;
	ptr UserData;
} xprocessrunoptions;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Input` | `xbytesview` | 输入视图 |
| `Timeout` | `int64` | 相对毫秒时限；`XRT_WAIT_FOREVER` 表示无限等待 |
| `Cancel` | `xcancel*` | 取消令牌 |
| `StopGrace` | `int64` | 每级停止的宽限毫秒数，必须非负 |
| `StdoutLimit` | `size_t` | StdoutLimit |
| `StderrLimit` | `size_t` | StderrLimit |
| `Overflow` | `xprocessoverflow` | Overflow |
| `Output` | `xprocessoutputproc` | 输出缓冲 |
| `UserData` | `ptr` | 用户数据 |


### `xprocessresult`

Run 结果拥有两个动态输出；基础设施成功不等价于子进程退出码为零。

```c
typedef struct xprocessresult {
	xprocessstatus Status;
	xwaitresult Wait;
	size_t InputWritten;
	bytes Stdout;
	size_t StdoutSize;
	bytes Stderr;
	size_t StderrSize;
	bool StdoutTruncated;
	bool StderrTruncated;
	uint64 Duration;
} xprocessresult;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Status` | `xprocessstatus` | 状态输出 |
| `Wait` | `xwaitresult` | Wait |
| `InputWritten` | `size_t` | InputWritten |
| `Stdout` | `bytes` | Stdout |
| `StdoutSize` | `size_t` | StdoutSize |
| `Stderr` | `bytes` | Stderr |
| `StderrSize` | `size_t` | StderrSize |
| `StdoutTruncated` | `bool` | stdout 超出捕获上限，或因取消/超时而未排空 |
| `StderrTruncated` | `bool` | stderr 超出捕获上限，或因取消/超时而未排空 |
| `Duration` | `uint64` | Duration |


### `xprocesspipelineoptions`

Pipeline 选项独立表达首段输入、共享等待控制和逐流捕获边界。

```c
typedef struct xprocesspipelineoptions {
	xbytesview Input;
	int64 Timeout;
	xcancel* Cancel;
	int64 StopGrace;
	size_t StdoutLimit;
	size_t StderrLimit;
	xprocessoverflow Overflow;
	xprocesspipelineoutputproc Output;
	ptr UserData;
} xprocesspipelineoptions;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Input` | `xbytesview` | 输入视图 |
| `Timeout` | `int64` | 相对毫秒时限；`XRT_WAIT_FOREVER` 表示无限等待 |
| `Cancel` | `xcancel*` | 取消令牌 |
| `StopGrace` | `int64` | 每级停止的宽限毫秒数，必须非负 |
| `StdoutLimit` | `size_t` | StdoutLimit |
| `StderrLimit` | `size_t` | StderrLimit |
| `Overflow` | `xprocessoverflow` | Overflow |
| `Output` | `xprocesspipelineoutputproc` | 输出缓冲 |
| `UserData` | `ptr` | 用户数据 |


### `xprocessstageresult`

每段结果独立拥有 stderr，避免跨阶段拼接后丢失错误归属。

```c
typedef struct xprocessstageresult {
	xprocessstatus Status;
	bytes Stderr;
	size_t StderrSize;
	bool StderrTruncated;
} xprocessstageresult;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Status` | `xprocessstatus` | 状态输出 |
| `Stderr` | `bytes` | Stderr |
| `StderrSize` | `size_t` | StderrSize |
| `StderrTruncated` | `bool` | stderr 超出捕获上限，或因取消/超时而未排空 |


### `xprocesspipelineresult`

Pipeline 结果拥有全部阶段结果与末段 stdout。

```c
typedef struct xprocesspipelineresult {
	xprocessstageresult* Stages;
	size_t StageCount;
	size_t InputWritten;
	bytes Stdout;
	size_t StdoutSize;
	bool StdoutTruncated;
	xwaitresult Wait;
	uint64 Duration;
} xprocesspipelineresult;
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `Stages` | `xprocessstageresult*` | Stages |
| `StageCount` | `size_t` | StageCount |
| `InputWritten` | `size_t` | InputWritten |
| `Stdout` | `bytes` | Stdout |
| `StdoutSize` | `size_t` | StdoutSize |
| `StdoutTruncated` | `bool` | stdout 超出捕获上限，或因取消/超时而未排空 |
| `Wait` | `xwaitresult` | Wait |
| `Duration` | `uint64` | Duration |


### `xprocess`

进程对象使用引用计数；内部等待引用保证提前释放调用方引用仍可安全回收。

```c
typedef struct xprocess xprocess;
```

不透明句柄或别名；生命周期与所有权见各使用方 API 节。


### `xprocessoutputproc`

输出回调借用当前读取块；stdout 与 stderr 回调可能并发执行。

```c
typedef bool (*xprocessoutputproc)(
	xprocessstream Stream,
	xbytesview Data,
	ptr pUserData
);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


### `xprocesspipelineoutputproc`

Pipeline 流式回调携带阶段索引；不同阶段与流可能并发调用。

```c
typedef bool (*xprocesspipelineoutputproc)(
	size_t iStage,
	xprocessstream Stream,
	xbytesview Data,
	ptr pUserData
);
```

回调类型；参数与返回语义见签名及各使用方 API 节。


## 快速开始

```c
xprocessconfig config;
xprocessstatus status;
xprocess* process;
const cstr args[] = { "--version" };

xrtProcessConfigInit(&config);
config.Program = "git";
config.Args = args;
config.ArgCount = 1;

process = xrtProcessSpawn(&config);
if ( process != NULL ) {
	xrtProcessWait(process);
	xrtProcessStatus(process, &status);
	xrtProcessDestroy(process);
}
```

直接执行不会经过 Shell。只有命令明确需要管道、重定向、变量展开或 Shell 内建语法时，才使用 `xrtProcessShellConfigInit()`。



## 使用默认程序打开

启用 `process_open` 后，`xrtProcessOpen()` 请求操作系统使用默认关联程序打开文件路径或 URI：

```c
if ( !xrtProcessOpen("https://example.com/") ) {
	const xerror* error = xrtGetError();

	fprintf(stderr, "%s\n", xrtErrorMessage(error));
}
```

Windows 使用 Shell 关联处理器，macOS 使用 `/usr/bin/open`，其他 POSIX 平台直接执行 `xdg-open`。目标始终作为独立参数传递，不经过命令解释器，因此不需要也不允许调用方自行拼接 shell 转义。

返回 `true` 只表示系统已经接受打开请求。关联程序可能复用已有进程，POSIX 桌面启动器也可能稍后失败，所以该入口不会伪造可等待的 `xprocess` 或“界面已经显示”的结果。空目标、非法 UTF-8、缺少桌面启动器和系统关联失败都进入 `xrt.process` 域的 `XPROCESS_ERROR_OPEN`。



## 配置

`xrtProcessConfigInit()` 设置以下默认值：

- `Target = XPROCESS_EXEC`
- 继承当前环境
- 创建独立进程组
- 三个标准流都继承
- Terminal 默认尺寸为 120 x 30

`Args` 不包含 `argv[0]`，每项都是独立零结尾 UTF-8 字符串。`Arg0` 为空时使用 `Program`。全部配置数据只需存活到 `xrtProcessSpawn()` 返回。

环境使用 `xprocessenv` 的 Name/Value 表达。Value 为空指针表示删除变量，指向空字符串表示保留变量但设置空值；重复名称采用最后一项。



## 标准流

| 模式 | 含义 |
|---|---|
| `XPROCESS_IO_INHERIT` | 继承父进程对应标准流 |
| `XPROCESS_IO_PIPE` | 创建由父进程持有的真实管道 |
| `XPROCESS_IO_NULL` | 连接空设备 |
| `XPROCESS_IO_HANDLE` | Spawn 复制借用的原生句柄 |
| `XPROCESS_IO_MERGE` | 仅用于 stderr，连接到最终 stdout |

PIPE stdin 使用 `xrtProcessWrite()`，写完后必须用 `xrtProcessClose(..., XPROCESS_STDIN)` 发送 EOF。stdout 和 stderr 使用 `xrtProcessRead()`；返回零表示 EOF，负数表示结构化错误。

启用 `process_file` 后，`xrtProcessFile()` 把借用的 `xfile` 映射为 HANDLE 配置。Spawn 在返回前复制底层句柄，不接管原文件；因此 Spawn 成功后调用方可以立即关闭文件，子进程仍持有自己的副本。

没有原生句柄的 VFS backend 返回无效 HANDLE，并保留 File 的原始错误
（例如 Unsupported 或构造错误时的 Memory），不覆盖成进程参数错误。
NULL 文件仍返回 `XPROCESS_ERROR_ARGUMENT`。该函数只取得借用能力，不复制
句柄、不延长文件寿命；配置到 Spawn 之前文件必须保持有效。

Process 核心不缓存输出。需要并发排空和有界结果时选择 `process_run`，不要在子进程可能同时大量写 stdout/stderr 时顺序读两个流。



## Terminal

启用 `process_terminal` 后，把 `Terminal` 设为 true 即可使用 Windows ConPTY 或 POSIX PTY。`Columns` 与 `Rows` 的有效范围都是 1 到 32767；运行中使用 `xrtProcessResize()` 修改尺寸。启动前可用 `xrtProcessTerminalSupported()` 探测当前系统运行时能力。

启动尺寸应通过配置中的 `Columns` / `Rows` 指定。`Spawn` 成功不等于子程序
已经完成控制台初始化；Windows 10 系统 ConPTY 在启动期可能接受 resize
请求却丢失该次调整。需要在启动后动态调整尺寸时，先通过应用协议确认子程序
已经附着并就绪，再调用 `xrtProcessResize()`。库保留系统后端，不隐式等待、
重发或引入其他 ConPTY 依赖。运行中返回成功也只是平台接受请求，不是子程序
已经观察到新尺寸的确认；依赖尺寸的程序仍应处理尺寸事件并按需回复确认。

Terminal 会取代三项标准流配置：父端通过 stdin 写入，通过 stdout 读取终端的统一字节流；子进程 stderr 也进入该字节流，因此 `xrtProcessStreamNative(..., XPROCESS_STDERR)` 返回 `-1`。终端输出可能包含输入回显、平台换行和程序产生的控制序列，调用方应按终端流而不是普通 stdout 文本处理。

POSIX PTY 的读端和写端共享同一个 master。普通 `xrtProcessClose()` 只关闭父端写描述符，
不等于向规范模式终端发送 EOF；手动交互程序应写入 EOT、发送退出命令或明确停止进程。
`xrtProcessRun()` 是有限输入的一次性路径，会在输入末尾补充平台规范终端 EOF 序列；
Windows 的 Ctrl-Z 必须位于新行起点，因此未以换行结束的输入会先补一个终端换行。
原始/非 processed 输入模式可能把控制字符作为普通输入，程序此时应使用退出命令或
普通管道。使用 Terminal 时 stderr 合并进 `Result.Stdout`，`Result.Stderr` 为空。



## 一次性运行

`xrtProcessRun()` 同时写入可选 stdin、并发排空 stdout/stderr、等待退出并返回有界结果。默认每个输出流最多保留 16 MiB；达到上限时可选择失败、保留开头或保留结尾。

```c
xprocessresult result;
const cstr args[] = { "--version" };

if ( xrtProcessCapture("git", args, 1u, &result) ) {
	fwrite(result.Stdout, 1u, result.StdoutSize, stdout);
	xrtProcessResultUnit(&result);
}
```

`xprocessresult.InputWritten` 表示 stdin 在子进程提前关闭前实际写入的字节数。基础设施成功与退出码为零是两个概念：`xrtProcessRun()` 的 true 只表示运行与收口成功，使用 `xrtProcessResultSuccess()` 判断正常零退出。

`Run` 和 `Pipeline` 的 `Timeout` 必须非负或为 `XRT_WAIT_FOREVER`，`StopGrace` 必须非负。非法 `Timeout` 返回 `xrt.wait` 参数错误；非法 `StopGrace` 返回 `xrt.process` / `XPROCESS_ERROR_CONFIG` 参数错误。两者均在启动前失败，结果保持为空。

`Timeout` 从启动前建立单调截止时间，与 `Cancel` 一起覆盖直接子进程等待、输入写入和输出排空。直接子进程已退出但其他进程仍持有输出写端时，排空也能因超时或取消结束。此时 `Wait` 是 `XWAIT_TIMEOUT` 或 `XWAIT_CANCELLED`，直接子进程的退出状态和已经捕获的输出仍保留，未排空的输出流标记为截断。底层 I/O 和泵均在返回前回收。

这不是硬性的函数返回时间上限：平台启动、分级停止的 `StopGrace`、操作系统完成回收和已经开始的用户回调，都可能超出 I/O 等待期限。XRT 不强制中止用户回调；回调必须自行及时返回。`XRT_WAIT_FOREVER` 且没有请求取消时，仍按正常 EOF 排空。

`xrtProcessWaitForCancel()` 在进程退出、绝对 Deadline 或取消令牌中等待第一个事件；进程退出与取消同时可见时，退出优先。超时与取消不会由该等待函数隐式停止进程。



## Pipeline

`xrtProcessPipeline()` 先创建 `N - 1` 条真实 OS pipe，再启动全部阶段。中间数据不经过父进程完整缓存，天然保留流式传输和内核背压；只捕获末段 stdout。

每个 `xprocessstageresult` 独立拥有对应阶段的 stderr 与退出状态，不会把多个工具的诊断文本混成无法定位的一块。`xprocesspipelineoutputproc` 同时收到阶段索引和流标识；回调可能由多个输出线程并发调用。

`xprocesspipelineoptions` 的 `Input` 只写入首段，Deadline 与 Cancel 对全部阶段共享。捕获上限分别应用于末段 stdout 和每一段 stderr。调用结束后使用 `xrtProcessPipelineResultUnit()` 释放全部结果。

Pipeline 是同步捕获器：返回前收口输入/输出泵以及各阶段的私有 waiter，
不会留下尚在释放进程引用和线程上下文的退役尾部。基础
`xrtProcessWait()` 仍只等待终态发布，不具备该额外保证。部分启动、分配
失败和停止清理保留首个基础设施错误，不复制并覆盖该错误；失败的
setup 不获取或关闭无关父进程描述符。所有返回路径仍需调用结果 Unit。



## 等待与状态

- `xrtProcessWait()`：无限等待。
- `xrtProcessWaitFor()`：相对毫秒数。
- `xrtProcessWaitFor()`：绝对单调 Deadline。
- `xrtProcessStatus()`：成功等待后复制不可变状态。

超时不会自动杀死进程。调用方可以继续等待，或依次调用 Interrupt、Terminate、KillTree。发送请求和观察退出是两个独立步骤。

`xprocessstatus` 的 `Kind` 区分退出码、POSIX 信号和平台等待失败。`Stop` 保存 XRT 成功发出的最高停止强度。

`xrtProcessWaitAsync()` 返回每个 Process 唯一的共享 Future。Future 成功值是由 Future 自身拥有的只读 `xprocessstatus` 快照，因此调用方可以先释放 Process，再等待或读取结果。平台等待失败时 Future 进入失败终态并保留同一结构化错误。

对该共享 Future 请求取消不会隐式停止进程，也不会替其他观察者伪造取消终态；需要停止子进程时应明确调用 Process 停止 API。启用 `future_coroutine` 后，同一个 Future 可以直接由 `xrtFutureAwait()` 等待。



## 生命周期

Process 使用引用计数。`xrtProcessDestroy()` 可以在进程运行时调用；最后一个调用方引用会关闭父端管道，内部等待引用继续回收进程。此操作不会隐式杀死子进程。

多个线程可以等待同一对象。每个输出流只允许一个并发读取者，stdin 只允许一个并发写入者；不要在 I/O 进行时从其他线程关闭同一管道。



## 错误

API 失败时使用 `xrtGetError()` 读取 `xrt.process` 域错误。错误包含通用类别、Process 错误码、操作名和平台错误码。后台等待错误还可以通过 `xrtProcessError()` 取得新的错误引用。



### `xrtProcessConfigInit`

初始化直接执行配置，并启用继承环境与独立进程组。

```c
bool xrtProcessConfigInit(xprocessconfig* pConfig)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pConfig` | 输出 | 非空 | 接收配置 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已初始化 | — |
| `false` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[stream](../../examples/process/stream/main.c) · 直接执行配置

```c
	if ( !xrtProcessConfigInit(&Config) ) {
```


### `xrtProcessShellConfigInit`

初始化系统 Shell 配置；`Command` 只借用到 Spawn 返回。

```c
bool xrtProcessShellConfigInit(
	xprocessconfig* pConfig,
	cstr sCommand
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pConfig` | 输出 | 非空 | 接收配置 |
| `sCommand` | 输入 | 非空、零结尾 | Shell 命令行 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已初始化 | — |
| `false` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[file](../../examples/process/file/main.c) · Shell 配置

```c
		if ( !xrtProcessShellConfigInit(&Config, "echo redirected output") ) {
```


### `xrtProcessSpawn`

启动子进程；失败不返回半初始化对象，详情写入当前结构化错误。

```c
xprocess* xrtProcessSpawn(const xprocessconfig* pConfig)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pConfig` | 输入 | 非空且通过校验 | 进程配置 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 进程对象（引用 1） | — |
| `NULL` | 启动失败 | `xrt.process` 域错误 |

#### 错误

- `xrt.process` 域错误 — 启动失败：`ARGUMENT`（参数）、`CONFIG`（`XERR_VALUE`，配置组合）、`COMMAND`（程序路径）、`ENVIRONMENT`（`XERR_VALUE`，环境块）、`PIPE`（管道创建）、`SPAWN`（平台创建）

#### 范例

[stream](../../examples/process/stream/main.c) · 启动进程

```c
	pProcess = xrtProcessSpawn(&Config);
```


### `xrtProcessRef`

增加进程对象引用并返回原指针。

```c
xprocess* xrtProcessRef(xprocess* pProcess)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 原指针，引用 +1 | — |
| `NULL` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tour](../../examples/process/tour/main.c) · 共享引用

```c
	pRef = xrtProcessRef(pProcess);
```


### `xrtProcessDestroy`

释放进程对象引用；最后一个调用方引用可在进程运行时释放，此时关闭父端标准流并由内部等待者回收子进程，不隐式杀死子进程。

```c
void xrtProcessDestroy(xprocess* pProcess)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 允许空 | 空 = 空操作 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 引用 -1 | — |

#### 错误

- 无 — 释放不失败

#### 范例

[stream](../../examples/process/stream/main.c) · 释放引用

```c
		xrtProcessDestroy(pProcess);
```


### `xrtProcessState`

返回进程状态快照。

```c
xprocessstate xrtProcessState(const xprocess* pProcess)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XPROCESS_RUNNING` | 尚未退出 | — |
| `XPROCESS_EXITED` | 已退出 | — |

#### 错误

- 无 — 快照读取不设置错误；空句柄返回 `XPROCESS_RUNNING`

#### 范例

[tour](../../examples/process/tour/main.c) · 状态快照

```c
		(xrtProcessState(pProcess) != XPROCESS_RUNNING) ||
```


### `xrtProcessId`

返回平台进程标识，失败返回零。

```c
uint64 xrtProcessId(const xprocess* pProcess)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非零 | 平台进程标识 | — |
| `0` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tour](../../examples/process/tour/main.c) · 进程标识

```c
		(xrtProcessId(pProcess) == 0u) ||
```


### `xrtProcessNative`

返回借用的原生进程句柄；POSIX 返回 pid，Windows 返回 HANDLE。

```c
intptr_t xrtProcessNative(const xprocess* pProcess)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 句柄 | 原生进程句柄借用 | — |
| `-1` 等异常值 | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tour](../../examples/process/tour/main.c) · 原生句柄

```c
		(xrtProcessNative(pProcess) == 0) ||
```


### `xrtProcessStreamNative`

返回借用的父端标准流句柄；未配置 PIPE 或已关闭时返回 -1。

该数值不是安全的 I/O 持有权；解锁后可能被并发 Close 或后台 waiter
退役并由 OS 复用。不要自行关闭它，也不要用它实现并发安全的流适配器。
应使用 xrtProcessRead / xrtProcessWrite；调用期间保持有效的 Process 引用。

```c
intptr_t xrtProcessStreamNative(
	const xprocess* pProcess,
	xprocessstream Stream
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |
| `Stream` | 输入 | — | 标准流选择 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 句柄 | 原生流句柄借用 | — |
| `-1` | 未配置 PIPE 或已关闭 | 不设错 |

#### 错误

- 无句柄时返回 `-1` 且不设置错误；空句柄 `XERR_ARGUMENT`

#### 范例

[tour](../../examples/process/tour/main.c) · 标准流原生句柄

```c
		(xrtProcessStreamNative(pProcess,
			XPROCESS_STDOUT) == 0) ) {
```


### `xrtProcessStatus`

复制退出状态；进程尚未退出时返回 `false` 并设置状态错误。

```c
bool xrtProcessStatus(
	const xprocess* pProcess,
	xprocessstatus* pStatus
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |
| `pStatus` | 输出 | 非空 | 接收状态快照 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 状态已复制 | — |
| `false` | 尚未退出 | `XERR_STATE` |

#### 错误

- `XERR_STATE` — 进程尚未退出；句柄或输出为空 `XERR_ARGUMENT`

#### 范例

[tour](../../examples/process/tour/main.c) · 退出状态

```c
		!xrtProcessStatus(pProcess, &Status) ||
```


### `xrtProcessError`

返回进程后台等待失败的新错误引用，没有后台错误时返回空；用后 `xrtErrorFree` 释放。

```c
xerror* xrtProcessError(const xprocess* pProcess)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 错误新引用 | — |
| `NULL` | 无后台错误 | 不设错 |

#### 错误

- 无错误 — 尚无后台失败时返回 `NULL` 且不设置错误

#### 范例

[tour](../../examples/process/tour/main.c) · 后台错误

```c
		(xrtProcessError(pProcess) != NULL) ) {
```


### `xrtProcessRead`

从 stdout 或 stderr 管道同步读取；零表示 EOF，负数表示错误。同一标准流同一时刻只允许一个读取者。

非零请求在流槽位锁下取得不可继承的操作副本，随后在锁外阻塞读取，
结束后释放副本。并发 Close 不会把此次读取重定向到复用的无关句柄。
复制失败报告 READ 错误；成功读取或 EOF 后释放失败报告 CLOSE 错误，
此时数据可能已被消耗。读取失败时保留首个原生错误，不被释放错误覆盖。

```c
int64 xrtProcessRead(
	xprocess* pProcess,
	xprocessstream Stream,
	void* pData,
	size_t iSize
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |
| `Stream` | 输入 | STDOUT/ERR | 读取管道 |
| `pData` | 输出 | 非空 | 接收缓冲 |
| `iSize` | 输入 | > 0 | 缓冲容量 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `> 0` | 实际读取字节数 | — |
| `0` | EOF | — |
| `< 0` | 失败 | `xrt.process` 域错误 |

#### 错误

- `xrt.process` / `XPROCESS_ERROR_READ` — 读取失败（含句柄或流配置非法 `XERR_ARGUMENT`）

#### 范例

[stream](../../examples/process/stream/main.c) · 同步读取

```c
	while ( (iRead = xrtProcessRead(
		pProcess,
		XPROCESS_STDOUT,
		pOutput,
		sizeof(pOutput)
	)) > 0 ) {
```


### `xrtProcessWrite`

向 stdin 管道同步写入，返回实际写入字节数，负数表示错误。函数可能部分写入；同一时刻只允许一个写入者。

与 Read 相同，非零请求取得私有操作副本，不跨阻塞 I/O 持有 Process
锁。复制失败报告 WRITE 错误；成功写入后释放失败报告 CLOSE 错误，
此时数据可能已写入，不能假定负数意味着没有副作用或盲目重试。
写入失败保留首个原生错误。

```c
int64 xrtProcessWrite(
	xprocess* pProcess,
	const void* pData,
	size_t iSize
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |
| `pData` | 输入 | 非空 | 待写入数据 |
| `iSize` | 输入 | > 0 | 写入字节数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `>= 0` | 实际写入字节数（可部分写入） | — |
| `< 0` | 失败 | `xrt.process` 域错误 |

#### 错误

- `xrt.process` / `XPROCESS_ERROR_WRITE` — 写入失败（含参数非法 `XERR_ARGUMENT`）

#### 范例

[stream](../../examples/process/stream/main.c) · 同步写入

```c
	if ( xrtProcessWrite(pProcess, sInput, sizeof(sInput) - 1u) <= 0 ) {
```


### `xrtProcessClose`

关闭父进程持有的指定管道端；重复关闭成功。

Close 只退役该槽位并阻止之后的非零读写，不取消已经取得操作副本的
阻塞 I/O，也不等待这些调用结束。stdin 的最后一个操作副本释放前，
子进程可能尚未看到 EOF。需要停止阻塞调用时，应由协议结束对端或
终止子进程；不能把 Close 当作跨平台 CancelIo。调用期间保留有效
Process 引用；单读者 / 单写者约束不因此放宽。

```c
bool xrtProcessClose(
	xprocess* pProcess,
	xprocessstream Stream
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |
| `Stream` | 输入 | — | 要关闭的流 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已关闭（或本就关闭） | — |
| `false` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `xrt.process` / `XPROCESS_ERROR_CLOSE` — 平台关闭失败

#### 范例

[stream](../../examples/process/stream/main.c) · 关闭管道端

```c
	(void)xrtProcessClose(pProcess, XPROCESS_STDIN);
```


### `xrtProcessWait`

等待进程退出。

```c
xwaitresult xrtProcessWait(xprocess* pProcess)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 进程已退出，状态可读 | — |
| `XWAIT_TIMEOUT` | 期限或截止时间先到达 | 不设错误 |
| `XWAIT_ERROR` | 参数或等待失败 | `XERR_ARGUMENT` / `xrt.process` 域错误 |

#### 错误

- `XERR_ARGUMENT` — 句柄为空
- `xrt.process` / `XPROCESS_ERROR_WAIT` — 平台等待失败

#### 范例

[file](../../examples/process/file/main.c) · 无限等待

```c
	if ( xrtProcessWait(pProcess) != XWAIT_OK ) {
```


### `xrtProcessWaitFor`

在相对毫秒数内等待进程退出。

```c
xwaitresult xrtProcessWaitFor(
	xprocess* pProcess,
	int64 iTimeout
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |
| `iTimeout` | 输入 | — | 相对等待毫秒数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 进程已退出，状态可读 | — |
| `XWAIT_TIMEOUT` | 期限或截止时间先到达 | 不设错误 |
| `XWAIT_ERROR` | 参数或等待失败 | `XERR_ARGUMENT` / `xrt.process` 域错误 |

#### 错误

- `XERR_ARGUMENT` — 句柄为空
- `xrt.process` / `XPROCESS_ERROR_WAIT` — 平台等待失败

#### 范例

参见已注册的 [examples/process/tour/main.c](../../examples/process/tour/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtProcessWaitFor(pProcess, 100)
```
### `xrtProcessWaitForCancel`

等待进程、Deadline 或取消令牌中的首个事件。

```c
xwaitresult xrtProcessWaitForCancel(
	xprocess* pProcess,
	int64 iTimeout,
	xcancel* pCancel
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |
| `iTimeout` | 输入 | — | 截止时间 |
| `pCancel` | 输入 | 允许空 | 取消令牌 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `XWAIT_OK` | 进程已退出，状态可读 | — |
| `XWAIT_TIMEOUT` | 期限先到达 | 不设错误 |
| `XWAIT_ERROR` | 参数或等待失败 | `XERR_ARGUMENT` / `xrt.process` 域错误 |
| `XWAIT_CANCELLED` | 取消令牌触发 | 不设错误 |

#### 错误

- `XERR_ARGUMENT` — 句柄为空
- `xrt.process` / `XPROCESS_ERROR_WAIT` — 平台等待失败

#### 范例

[tour](../../examples/process/tour/main.c) · 可取消等待

```c
		(xrtProcessWaitForCancel(pProcess,
			INT64_C(3000),
			pCancel) != XWAIT_CANCELLED) ) {
```


### `xrtProcessInterrupt`

请求控制台中断或 POSIX SIGINT，不等待进程退出。

```c
bool xrtProcessInterrupt(xprocess* pProcess)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 请求已发出 | — |
| `false` | 失败 | `xrt.process` 域错误 |

#### 错误

- `xrt.process` / `XPROCESS_ERROR_SIGNAL` — 平台信号发送失败；句柄为空 `XERR_ARGUMENT`

#### 范例

[tour](../../examples/process/tour/main.c) · 请求中断

```c
	if ( !xrtProcessInterrupt(pProcess) ) {
```


### `xrtProcessTerminate`

请求温和终止并关闭 stdin，不等待进程退出。

```c
bool xrtProcessTerminate(xprocess* pProcess)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 请求已发出 | — |
| `false` | 失败 | `xrt.process` 域错误 |

#### 错误

- `xrt.process` / `XPROCESS_ERROR_SIGNAL` — 平台终止失败；句柄为空 `XERR_ARGUMENT`

#### 范例

[tour](../../examples/process/tour/main.c) · 温和终止

```c
	if ( !xrtProcessTerminate(pProcess) ||
		!xrtProcessKill(pProcess) ||
		(xrtProcessWaitFor(pProcess,
			INT64_C(2000)) !=
			XWAIT_OK) ) {
```


### `xrtProcessKill`

强制结束根进程，不等待进程退出。

```c
bool xrtProcessKill(xprocess* pProcess)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 请求已发出 | — |
| `false` | 失败 | `xrt.process` 域错误 |

#### 错误

- `xrt.process` / `XPROCESS_ERROR_SIGNAL` — 平台结束失败；句柄为空 `XERR_ARGUMENT`

#### 范例

[tour](../../examples/process/tour/main.c) · 强制结束

```c
		!xrtProcessKill(pProcess) ||
```


### `xrtProcessKillTree`

强制结束创建时进程组中的完整进程树，不等待进程退出。

```c
bool xrtProcessKillTree(xprocess* pProcess)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 请求已发出 | — |
| `false` | 失败 | `xrt.process` 域错误 |

#### 错误

- `xrt.process` / `XPROCESS_ERROR_SIGNAL` — 平台结束失败；句柄为空 `XERR_ARGUMENT`

#### 范例

[tour](../../examples/process/tour/main.c) · 结束进程树

```c
			xrtProcessKillTree(pVictim) &&
```


### `xrtProcessOpen`

请求系统使用默认关联程序打开 UTF-8 文件路径或 URI；返回 `true` 只表示系统接受请求，不表示目标应用已经完成展示。

```c
bool xrtProcessOpen(cstr sTarget)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `sTarget` | 输入 | 非空、零结尾 | 文件路径或 URI |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 系统已接受请求 | — |
| `false` | 失败 | `xrt.process` 域错误 |

#### 错误

- `xrt.process` / `XPROCESS_ERROR_OPEN` — 系统打开请求失败；参数非法 `XERR_ARGUMENT`

#### 范例

[open](../../examples/process/open/main.c) · 默认程序打开

```c
	if ( !xrtProcessOpen(argv[1]) ) {
```


### `xrtProcessFile`

从借用的 XRT 文件构造 HANDLE 标准流配置。

```c
xprocessio xrtProcessFile(xfile File)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `File` | 输入 | 非空 | 打开的文件句柄 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| IO 配置 | 可赋给 `xprocessconfig` 的流配置 | — |
| 无效配置 | 文件为空 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[file](../../examples/process/file/main.c) · 文件标准流

```c
	Config.Stdout = xrtProcessFile(File);
```


### `xrtProcessTerminalSupported`

判断当前系统是否具备 ConPTY 或 POSIX PTY 支持。

```c
bool xrtProcessTerminalSupported(void)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| 无参数 | — | — | — |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 是支持终端 | — |
| `false` | 不是支持终端 | — |

#### 错误

- 无 — 纯能力查询，不设置错误

#### 范例

[terminal](../../examples/process/terminal/main.c) · 终端能力

```c
	if ( !xrtProcessTerminalSupported() ) {
```


### `xrtProcessResize`

请求调整 Terminal 进程窗口；成功不是子进程的尺寸观察屏障。

```c
bool xrtProcessResize(
	xprocess* pProcess,
	uint32 iColumns,
	uint32 iRows
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空、Terminal 进程 | 目标进程 |
| `iColumns` | 输入 | 1..32767 | 列数 |
| `iRows` | 输入 | 1..32767 | 行数 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 平台已接受调整请求；未等待应用确认 | — |
| `false` | 失败 | `xrt.process` 域错误 |

#### 错误

- `xrt.process` / `XPROCESS_ERROR_TERMINAL` — 非终端进程或平台调整失败；句柄为空 `XERR_ARGUMENT`
- 尺寸不在 1..32767 时返回 `XERR_RANGE`。

Windows 10 系统 ConPTY 的启动期限制和应用就绪前置条件见上文 Terminal。
`true` 不能证明启动期请求未丢失，也不能替代应用对实际尺寸的查询或确认。

#### 范例

[tour](../../examples/process/tour/main.c) · 调整终端窗口

```c
				(void)xrtProcessResize(pTerm, 120u, 30u);
```


### `xrtProcessRunOptionsInit`

初始化有界捕获、无限等待和 250 ms 分级停止宽限。

```c
bool xrtProcessRunOptionsInit(xprocessrunoptions* pOptions)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pOptions` | 输出 | 非空 | 接收选项 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已初始化 | — |
| `false` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tour](../../examples/process/tour/main.c) · 运行选项

```c
	if ( !xrtProcessRunOptionsInit(&RunOptions) ||
		!xrtProcessRun(&Config, &RunOptions, &Result) ||
		!xrtProcessResultSuccess(&Result) ||
		(Result.StdoutSize < 4u) ||  /* "ping\r\n" 至少 4 */
		(Result.Stdout == NULL) ) {
```


### `xrtProcessResultUnit`

释放结果持有的输出并恢复为空结果。

```c
void xrtProcessResultUnit(xprocessresult* pResult)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pResult` | 输入/输出 | 非空 | 目标结果 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 已释放并清空 | — |

#### 错误

- 无 — 释放不失败

#### 范例

[capture](../../examples/process/capture/main.c) · 释放结果

```c
	xrtProcessResultUnit(&Result);
```


### `xrtProcessResultSuccess`

判断进程是否在未超时、未取消条件下以退出码零正常结束。

```c
bool xrtProcessResultSuccess(const xprocessresult* pResult)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pResult` | 输入 | 非空 | 目标结果 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 是正常零退出 | — |
| `false` | 不是正常零退出 | — |

#### 错误

- 无 — 纯判断，不设置错误

#### 范例

[capture](../../examples/process/capture/main.c) · 成功判断

```c
	bOk = xrtProcessResultSuccess(&Result);
```


### `xrtProcessRun`

启动、并发排空 stdout/stderr、写入输入、等待并收口结果；返回 `false` 只表示基础设施失败，非零退出码仍返回 `true`。

```c
bool xrtProcessRun(
	const xprocessconfig* pConfig,
	const xprocessrunoptions* pOptions,
	xprocessresult* pResult
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pConfig` | 输入 | 非空且通过校验 | 进程配置 |
| `pOptions` | 输入 | 允许空 | 空 = 默认选项 |
| `pResult` | 输出 | 非空 | 接收结果 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已收口结果（含非零退出码） | — |
| `false` | 基础设施失败 | `xrt.process` 域错误 |

#### 错误

- `xrt.process` 域错误 — 启动失败：`ARGUMENT`（参数）、`CONFIG`（`XERR_VALUE`，配置组合）、`COMMAND`（程序路径）、`ENVIRONMENT`（`XERR_VALUE`，环境块）、`PIPE`（管道创建）、`SPAWN`（平台创建）
- `xrt.process` / `XPROCESS_ERROR_WAIT`、`READ`、`WRITE` — 收口或排空失败

#### 范例

[tour](../../examples/process/tour/main.c) · 一次性运行

```c
		!xrtProcessRun(&Config, &RunOptions, &Result) ||
```


### `xrtProcessCapture`

直接执行程序并使用默认有界捕获策略。

```c
bool xrtProcessCapture(
	cstr sProgram,
	const cstr* pArgs,
	size_t iArgCount,
	xprocessresult* pResult
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `sProgram` | 输入 | 非空、零结尾 | 程序路径 |
| `pArgs` | 输入 | 允许空 | 参数数组 |
| `iArgCount` | 输入 | — | 参数数量 |
| `pResult` | 输出 | 非空 | 接收结果 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已收口结果（含非零退出码） | — |
| `false` | 基础设施失败 | `xrt.process` 域错误 |

#### 错误

- `xrt.process` 域错误 — 启动失败：`ARGUMENT`（参数）、`CONFIG`（`XERR_VALUE`，配置组合）、`COMMAND`（程序路径）、`ENVIRONMENT`（`XERR_VALUE`，环境块）、`PIPE`（管道创建）、`SPAWN`（平台创建）
- `xrt.process` / `XPROCESS_ERROR_WAIT`、`READ` — 收口失败

#### 范例

参见已注册的 [examples/process/tour/main.c](../../examples/process/tour/main.c)；下面调用摘自该完整程序，初始化、返回值处理和清理见原文件。

```c
xrtProcessCapture(EXAMPLE_SHELL, arrArgs, 2u, &Result)
```
### `xrtProcessShell`

通过系统 Shell 执行命令并使用默认有界捕获策略。

```c
bool xrtProcessShell(
	cstr sCommand,
	xprocessresult* pResult
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `sCommand` | 输入 | 非空、零结尾 | Shell 命令行 |
| `pResult` | 输出 | 非空 | 接收结果 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已收口结果（含非零退出码） | — |
| `false` | 基础设施失败 | `xrt.process` 域错误 |

#### 错误

- `xrt.process` 域错误 — 启动失败：`ARGUMENT`（参数）、`CONFIG`（`XERR_VALUE`，配置组合）、`COMMAND`（程序路径）、`ENVIRONMENT`（`XERR_VALUE`，环境块）、`PIPE`（管道创建）、`SPAWN`（平台创建）
- `xrt.process` / `XPROCESS_ERROR_WAIT`、`READ` — 收口失败

#### 范例

[capture](../../examples/process/capture/main.c) · Shell 捕获

```c
		bOk = xrtProcessShell("echo captured output", &Result);
```


### `xrtProcessPipelineOptionsInit`

初始化 Pipeline 的有界捕获、无限等待和 250 ms 停止宽限。

```c
bool xrtProcessPipelineOptionsInit(
	xprocesspipelineoptions* pOptions
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pOptions` | 输出 | 非空 | 接收选项 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已初始化 | — |
| `false` | 参数非法 | `XERR_ARGUMENT` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法

#### 范例

[tour](../../examples/process/tour/main.c) · Pipeline 选项

```c
	if ( !xrtProcessPipelineOptionsInit(&PipeOptions) ) {
```


### `xrtProcessPipelineResultUnit`

释放 Pipeline 结果持有的状态数组和输出。

```c
void xrtProcessPipelineResultUnit(xprocesspipelineresult* pResult)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pResult` | 输入/输出 | 非空 | 目标结果 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 无 | 已释放并清空 | — |

#### 错误

- 无 — 释放不失败

#### 范例

[pipeline](../../examples/process/pipeline/main.c) · 释放 Pipeline 结果

```c
	xrtProcessPipelineResultUnit(&Result);
```


### `xrtProcessPipelineSuccess`

判断全部阶段是否都以退出码零正常结束。

```c
bool xrtProcessPipelineSuccess(
	const xprocesspipelineresult* pResult
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pResult` | 输入 | 非空 | 目标结果 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 是全部零退出 | — |
| `false` | 不是全部零退出 | — |

#### 错误

- 无 — 纯判断，不设置错误

#### 范例

[pipeline](../../examples/process/pipeline/main.c) · Pipeline 成功判断

```c
	bOk = xrtProcessPipelineSuccess(&Result);
```


### `xrtProcessPipeline`

并发启动真实 OS 管道连接的全部阶段并按一个 Deadline 收口。

```c
bool xrtProcessPipeline(
	const xprocessconfig* pStages,
	size_t iStageCount,
	const xprocesspipelineoptions* pOptions,
	xprocesspipelineresult* pResult
)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pStages` | 输入 | 非空数组 | 各阶段配置 |
| `iStageCount` | 输入 | > 0 且非 SIZE_MAX | 阶段数量；单阶段允许 |
| `pOptions` | 输入 | 允许空 | 空 = 默认选项 |
| `pResult` | 输出 | 非空 | 接收结果 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 已收口结果（含非零退出码） | — |
| `false` | 基础设施失败 | `xrt.process` 域错误 |

#### 错误

- `xrt.process` 域错误 — 启动失败：`ARGUMENT`（参数）、`CONFIG`（`XERR_VALUE`，配置组合）、`COMMAND`（程序路径）、`ENVIRONMENT`（`XERR_VALUE`，环境块）、`PIPE`（管道创建）、`SPAWN`（平台创建）
- `xrt.process` / `XPROCESS_ERROR_PIPE` — 阶段间管道连接失败
- `xrt.process` / `XPROCESS_ERROR_WAIT`、`READ` — 收口失败

#### 范例

[pipeline](../../examples/process/pipeline/main.c) · 执行 Pipeline

```c
	bOk = xrtProcessPipeline(Stages, 2u, NULL, &Result);
```


### `xrtProcessWaitAsync`

返回以 Future 形式等待进程退出的对象；成功值是由 Future 自身拥有的只读 `xprocessstatus` 快照。

```c
xfuture* xrtProcessWaitAsync(xprocess* pProcess)
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `pProcess` | 输入 | 非空 | 目标进程 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | Future，失败时完成并携带错误 | — |
| `NULL` | 创建失败 | `XERR_ARGUMENT` / `XERR_MEMORY` |

#### 错误

- `XERR_ARGUMENT` — 指针为空或参数非法
- `XERR_MEMORY` — Future 分配失败

#### 范例

[future](../../examples/process/future/main.c) · Future 等待

```c
	pFuture = xrtProcessWaitAsync(pProcess);
```


## 公共类型索引

| 类型 | 用途 |
|---|---|
| `xprocesserror` | `xrt.process` 域内的稳定错误代码。 |
| `xprocesstarget` | 区分直接执行与显式 Shell 命令。 |
| `xprocessiomode` | 选择标准流继承、管道、空设备、借用句柄或合并。 |
| `xprocessstream` | 标识 stdin、stdout 或 stderr。 |
| `xprocessstate` | 表示进程仍在运行或已经进入终态。 |
| `xprocessexitkind` | 区分正常退出码、信号退出和等待状态丢失。 |
| `xprocessstop` | 记录 XRT 成功发出的最高停止强度。 |
| `xprocessio` | 保存一个标准流模式及可选借用原生句柄。 |
| `xprocessenv` | 描述一项环境覆盖或删除操作。 |
| `xprocessstatus` | 保存不可变退出种类、代码、信号和停止来源。 |
| `xprocessconfig` | 保存启动目标、参数、环境、目录、终端和标准流配置。 |
| `xprocess` | 引用计数管理的不透明进程对象。 |
| `xprocessoverflow` | 选择捕获超限时失败、保留开头或保留结尾。 |
| `xprocessoutputproc` | 接收 Run 产生的临时输出块。 |
| `xprocessrunoptions` | 保存输入、Deadline、取消、停止宽限和捕获策略。 |
| `xprocessresult` | 拥有单次运行的退出状态和两项有界输出。 |
| `xprocesspipelineoutputproc` | 接收带阶段索引的 Pipeline 输出块。 |
| `xprocesspipelineoptions` | 保存整条 Pipeline 的输入和收口策略。 |
| `xprocessstageresult` | 拥有一个 Pipeline 阶段的状态和 stderr。 |
| `xprocesspipelineresult` | 拥有全部阶段结果和末段 stdout。 |



## 状态与策略常量

`xprocessstate`：

| 常量 | 含义 |
|---|---|
| `XPROCESS_RUNNING` | 进程尚未发布退出状态。 |
| `XPROCESS_EXITED` | 退出状态已经发布并保持不变。 |

`xprocessexitkind`：

| 常量 | 含义 |
|---|---|
| `XPROCESS_EXIT_NONE` | 尚无退出结果。 |
| `XPROCESS_EXIT_CODE` | 正常退出，读取 `Code`。 |
| `XPROCESS_EXIT_SIGNAL` | POSIX 信号退出，读取 `Signal`。 |
| `XPROCESS_EXIT_LOST` | 平台等待失败，读取 Process 错误。 |

`xprocessstop`：

| 常量 | 含义 |
|---|---|
| `XPROCESS_STOP_NONE` | XRT 没有发出停止请求。 |
| `XPROCESS_STOP_INTERRUPT` | 已发出交互中断。 |
| `XPROCESS_STOP_TERMINATE` | 已发出温和终止。 |
| `XPROCESS_STOP_KILL` | 已强制结束根进程。 |
| `XPROCESS_STOP_KILL_TREE` | 已强制结束 XRT 创建的进程组。 |

`xprocessoverflow`：

| 常量 | 含义 |
|---|---|
| `XPROCESS_OVERFLOW_ERROR` | 捕获达到上限后以限制错误收口。 |
| `XPROCESS_OVERFLOW_KEEP_FIRST` | 继续排空，只保留输出开头。 |
| `XPROCESS_OVERFLOW_KEEP_LAST` | 继续排空，使用滑动窗口保留结尾。 |

`XPROCESS_CAPTURE_LIMIT_DEFAULT` 为 stdout 和 stderr 分别设置 16 MiB 默认捕获上限。`XPROCESS_STDOUT` 是 stdout 流标识；另外两项流标识 `XPROCESS_STDIN` 与 `XPROCESS_STDERR` 的读写限制见“标准流”。



## 错误代码索引

| 常量 | 失败范围 |
|---|---|
| `XPROCESS_ERROR_ARGUMENT` | 公共指针、枚举或长度参数无效。 |
| `XPROCESS_ERROR_CONFIG` | 启动选项组合或工作目录无效。 |
| `XPROCESS_ERROR_COMMAND` | 程序、参数或 Shell 命令无法表达。 |
| `XPROCESS_ERROR_ENVIRONMENT` | 环境读取、转换或覆盖失败。 |
| `XPROCESS_ERROR_PIPE` | 标准流、错误通道或 Pipeline 管道失败。 |
| `XPROCESS_ERROR_SPAWN` | 平台创建或子进程启动阶段失败。 |
| `XPROCESS_ERROR_OPEN` | 默认关联程序拒绝文件路径或 URI。 |
| `XPROCESS_ERROR_WAIT` | 等待或退出状态采集失败。 |
| `XPROCESS_ERROR_READ` | stdout、stderr 或终端读取失败。 |
| `XPROCESS_ERROR_WRITE` | stdin 或 Pipeline 输入写入失败。 |
| `XPROCESS_ERROR_CLOSE` | 父端管道关闭失败。 |
| `XPROCESS_ERROR_SIGNAL` | 中断、终止或强杀请求失败。 |
| `XPROCESS_ERROR_CALLBACK` | 输出观察回调拒绝继续执行。 |
| `XPROCESS_ERROR_TERMINAL` | ConPTY/PTY 能力、启动或尺寸操作失败。 |
| `XPROCESS_ERROR_THREAD` | 内部等待或并发排空线程失败。 |
| `XPROCESS_ERROR_LIMIT` | 命令、捕获或平台资源达到显式上限。 |



## 辅助函数索引

| 函数 | 契约 |
|---|---|
| `xrtProcessRef()` | 增加一个调用方引用；失败返回空。 |
| `xrtProcessState()` | 返回锁保护的运行/退出状态快照。 |
| `xrtProcessId()` | 返回跨平台无符号进程标识，失败返回零。 |
| `xrtProcessNative()` | 返回借用的 HANDLE 或 pid，不转移所有权。 |
| `xrtProcessInterrupt()` | 请求交互中断，不等待退出。 |
| `xrtProcessTerminate()` | 请求温和终止并关闭 stdin，不等待退出。 |
| `xrtProcessKill()` | 强制结束根进程，不等待退出。 |
| `xrtProcessKillTree()` | 强制结束创建时的 Job 或进程组，不扫描系统进程表。 |
| `xrtProcessRunOptionsInit()` | 初始化无限 Deadline、默认捕获上限和 250 ms 停止宽限。 |
| `xrtProcessShell()` | 使用默认有界策略执行明确的 Shell 命令。 |
| `xrtProcessPipelineOptionsInit()` | 初始化 Pipeline 的输入、等待和捕获策略。 |
| `xrtProcessPipelineSuccess()` | 仅在全部阶段均以退出码零正常结束时返回 true。 |

## 拥有图和分阶段退役

`xrtProcessOwnership()` 返回实际 Process 控制块的引用描述。
Count 包含用户端点、后台等待者及收集器 pin 的全部真实强引用。
Trace 访问 Error，以及启用 `process_future` 时的 WaitFuture 和
WaitPromise；共享目标的重复拥有槽不能合并为一条引用。

`xrtProcessOwnershipAdapterV1()` 只识别本实现的精确 Ops，查询必须在
ownership Freeze 内执行。它不授权任何子节点；Future 的状态快照
需要显式登记 `xrtProcessFuturePayloadPolicyV1Get()`，未知 payload、
producer 和观察者仍应拒绝。生命周期调用遵循 core ownership 协议。

adapter Hold 只增加控制块引用，不增加用户端点数。即使收集器保留
了 pin，最后一个 `xrtProcessDestroy()` 仍会关闭父端管道，交付 stdin
EOF，而不会强杀子进程。后台等待者继续以自己的真实引用完成回收。

Clear 只标记退役，拥有槽保留到 Finish；它不关闭管道、不等待线程、
不运行任意回调。Finish 在冻结区外拆除并释放实际拥有槽，重复调用
不会重复释放。终态发布和拥有槽转换参与 mutation，平台等待与 Future
通知回调不保留外层 mutation。EXITED 或 FutureDone 不能代替等待者
引用已释放的证据。

## 原生对象与异步协议补充参考

拥有图引用描述实际强引用边，不是额外 pin；适配器要求精确策略身份和静止条件，只在准入成功后使用准备、接管和释放协议。普通查询与非等待拒绝须按各接口契约区分。

### `xrtProcessFuturePayloadPolicyV1Get`

Exact policy for the immutable, owned xprocessstatus terminal snapshot.
This does not certify arbitrary Future payloads, observers or producers.

公开声明与相关策略见 [process.h](../../include/xrt/process.h)。

```c
const xfuturepayloadownershipv1* xrtProcessFuturePayloadPolicyV1Get(void);
```

#### 参数

无参数。


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

返回库内常驻只读策略，调用本身不分配动态内存。


#### 范例

[同模块资源的基础组合示例](../../examples/process/stream/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtProcessOwnership`

Physical process control block. Count includes ALL real references: user
endpoints, the native waiter's independent lifetime and collector pins.
Trace exposes the owned Error and (when selected) shared Future/Promise.
Queries require graph Freeze; all children need independent admission.
Clear retires slots without closing pipes; Finish releases them outside
Freeze. Holds are NOT user endpoints and never postpone last-user EOF.

公开声明与相关策略见 [process.h](../../include/xrt/process.h)。

```c
xrtownershipref xrtProcessOwnership(const xprocess* pProcess);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `pProcess` | 进程句柄；调用方须按相应生命周期契约保持目标有效。 |


#### 返回值

返回声明中的状态、身份或计数；枚举取值见本模块类型及稳定契约。


#### 范例

[同模块资源的基础组合示例](../../examples/process/stream/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。


### `xrtProcessOwnershipAdapterV1`

验证物理所有权描述、精确策略身份和静止条件，成功时返回接管适配器及相应准备协议。

公开声明与相关策略见 [process.h](../../include/xrt/process.h)。

```c
const xrtownershipadapterv1* xrtProcessOwnershipAdapterV1(xrtownershipref Reference);
```

#### 参数

| 参数 | 说明 |
|---|---|
| `Reference` | 借用的物理对象与精确 Count/Trace 操作表身份；不增加普通拥有引用。 |


#### 返回值

返回声明类型的指针；借用/拥有规则及空指针含义遵循上述契约，取得有效结果后才能继续访问。


#### 错误

空指针表示对象、精确策略或静止条件不满足；准入拒绝不等同于系统调用失败，不得对拒绝的对象继续执行接管协议。


#### 范例

[同模块资源的基础组合示例](../../examples/process/stream/main.c)。本接口的策略身份、回调及生命周期限制见上述契约。
