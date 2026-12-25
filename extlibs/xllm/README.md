# xllm v4.0

`xllm` 是纯 C 的单次模型调用层。它负责把统一请求转换为提供方请求，通过 xrt HTTP/1.1 客户端传输，增量解析 SSE，并将文本、推理内容、多工具调用和 token usage 归一化。

它不执行工具、不维护会话、不压缩上下文，也不运行 Agent 循环。这些职责分别属于 `xwork` 与 `xllm-session`。

[最小 C 消费者](tests/package/test_consumer.c)可通过仓库根目录的 `python tools/package.py --compiler gcc --manifest extlibs/xllm/config/modules.json --suite xllm --kind static --verify` 单独编译、链接和执行。

## v4 调用契约

更新所有消费者并一起重编。请求、用量、包含它们的事件和回调参数布局已变化。

- 空推理档位继承客户端配置。客户端初始值为空。`default` 始终交给供应商选择，`none` 显式关闭思考。发现型模型可以设置 `bAllowOptionalControls`，缺少能力时允许省略中性档位和关闭并行。显式正档位仍要求相应能力。
- `bStrict` 表示希望工具启用严格模式。编码器直接检查原始参数 schema，遇到可选字段等不支持的结构时降为尽力匹配。若要求严格匹配，设置 `bRequireStrictTools`，无法表达时发送前报错。Responses 的非严格工具始终发出显式 false。
- `iMaxRequestBodyBytes` 按序列化后的正文字节数执行。超限返回本地 `XLLM_ERROR_LIMIT` 和 `request_too_large`，HTTP 状态保持为空。
- `xllm_usage.uReported` 标记供应商明确返回的字段。读取计数前检查对应的 `XLLM_USAGE_*` 位。输入含缓存读写，输出含推理，不能重复相加。两个总量都已知时可以推算合计，推算不会设置上游报告位。

## 当前能力（v4）

- 三方言一套 API：Chat Completions（含 GLM 子方言）、OpenAI Responses、Anthropic Messages
- 多模态内容部件：文本 / 图像（字节或 URL）/ 音频 / 文件 / provider 原生块
- 响应为有序内容块（文本/思考/工具调用按到达顺序交错）+ 便利字段
- 流式 HTTP/SSE，支持任意网络分片；`event:` 类型化事件（Anthropic）与 typed events（Responses）
- provider 边界严格校验 JSON，拒绝宽松解析器可接受的畸形 SSE/非流式响应
- 文本与推理内容增量事件；Anthropic thinking 签名与对应推理、回答文本的完整回放
- 多个工具调用交错返回及 arguments 增量拼接；工具结果关联回放
- 采样面：temperature / top_p / stop / JSON 模式 / 推理力度与预算 / 非流式开关
- 逐请求逃生舱：额外传输头 + 原始 JSON 体浅合并
- 归一化终止原因（含 refusal 安全拒答浮出）；usage 含缓存读写与推理 token
- 速度与链路统计：首 token 时间、输出 tokens/s、字节数、尝试数、连接复用
- 模型画像能力位治理（新一代模型参数名与 developer 角色按画像启用）
- HTTP、认证、限流、超时、取消、协议和解析错误归一化；方言级重试分类（Anthropic overloaded）
- 空闲连接池（默认 4、上限 8）；零每调用线程——传输是引擎 worker 上的 watch 链状态机，Start 立即提交、`xllmCallFuture` 可直接集成宿主事件循环；截止有引擎定时器看门狗、取消经 token 贯通每个 IO 步；流式回调在引擎 worker 上触发（须线程安全、勿阻塞）
- 可替换分配器（测试用故障注入，按分配序号穷举 OOM）
- 借用式 `xcancel` 与绝对单调 deadline，贯通取消和可中断重试退避
- 仅在尚未交付模型事件时执行的有界瞬态重试，并支持 `Retry-After`
- SSE 只有收到协议终止事件才完成；Chat Completions 也接受明确的 `finish_reason`。HTTP 正常 EOF 不会把部分文本或未完成工具调用当作成功。

`xllm-session` 当前还提供：

- GLM-5.1 的 200K context / 128K 单次输出上限默认配置，调用方仍可显式覆盖
- 独立的输出上限与输出预留；短上下文可使用完整输出上限，长上下文动态收缩本轮 `max_tokens`
- `context - output_reserve - safety_reserve` 输入预算
- 75% 软裁剪、95% 压缩的默认压力策略
- 保留工具调用/工具结果关联的旧工具输出裁剪
- 只在完整 Agent 轮次边界推进的压缩事务
- 未完成工具调用隔离，禁止压缩不完整轮次
- 原子 JSON 快照、进程重启加载及摘要连续性
- 先写后确认的增量 NDJSON 日志、快照检查点和快照后重放恢复
- 崩溃残尾自动截断、日志序号去重，以及完整损坏记录的显式拒绝
- 会话深分叉，保留摘要、序号与压缩检查点，并隔离父子分支的后续状态

长期记忆不再作为独立库：`xllm-memory` 已移除，防注入的不可信参考框架由 `xllmSessionAddReference` 提供（归档 tag `pre-xllm-memory-removal`）。

## 模块边界

`xllm` 是纯核心调用层。上下文治理已拆分为独立扩展库（兄弟目录）：

```text
xcode CLI
    -> xwork             Agent 循环、工具执行、审批、循环保护（../xwork）
        -> xllm-session  上下文账本、预算、裁剪、持久化、压缩（../xllm-session）
        -> xllm          本库：一次模型调用、SSE、三方言 provider 适配
            -> xrt       核心 HTTP/1.1 wire、TLS、future、网络运行时
```

## 最小调用

```c
#include "xllm.h"

xllm_client_config config;
xllm_request request;
xllm_response* response = NULL;
xllm_error error;
xllm_client* client;

xllmClientConfigInit(&config);
config.sBaseUrl = getenv("XLLM_BASE_URL");
config.sApiKey = getenv("XLLM_API_KEY");
config.sModel = getenv("XLLM_MODEL");
config.eProvider = XLLM_PROVIDER_GLM;
config.uMaxOutputTokens = 131072u;
config.uMaxAttempts = 3u;

client = xllmClientCreate(&config, &error);
xllmRequestInit(&request);
xllmRequestAddTextMessage(&request, XLLM_ROLE_USER, "分析当前项目");

if ( xllmClientComplete(client, &request, NULL, &response, &error) == XLLM_RESULT_OK ) {
    printf("%s\n", response->sContent);
}

xllmResponseDestroy(response);
xllmRequestUnit(&request);
xllmClientDestroy(client);
```

API key 只从调用方配置传入；库不会把 key 写入请求 JSON、日志或错误对象。

## 生命周期

- `xllmRequestAddMessage()`、`xllmRequestAddTool()` 会复制输入数据。
- `xllmClientStart()` 会复制并序列化请求；返回后调用方可以释放请求。
- `xllmCallWait()` 只能调用一次，成功时把 `xllm_response*` 所有权交给调用方。
- `xllmCallCancel()` 可由控制线程触发；主线程仍应调用 `xllmCallWait()`，之后再销毁 call。
- `xllmClientStart()` / `xllmCallWait()` 保持单次尝试；同步便捷入口 `xllmClientComplete()` 才执行配置的瞬态重试。
- `xllm_client` 必须比其创建的全部 call 存活更久。
- XRT2 不需要进程级初始化；每个 `xllm_client` 持有自己的网络引擎、解析器、TLS verifier 与一条空闲连接。

## 构建与测试

依赖闭包由 `config/modules.json` 声明，公共入口是 `include/xllm.h`，实现位于 `src/`，每个 `.c` 独立编译。构建、测试、单头生成与 CI 均使用仓库根目录的统一工具；目录规范见 [扩展库开发说明](../README.md)。

从仓库根目录执行（Windows 与 POSIX 使用同一入口）：

```sh
python tools/build.py --compiler gcc --manifest extlibs/xllm/config/modules.json --suite xllm --jobs 4
python tools/package.py --compiler gcc --manifest extlibs/xllm/config/modules.json --suite xllm --kind static --verify
python tools/amalgamate.py --manifest extlibs/xllm/config/modules.json
```

单头实现与声明分别生成到 `single/extlibs/xllm.h` 和 `single/extlibs/xllm_decl.h`，只包含本库代码。调用方先提供核心 XRT，再按依赖顺序提供扩展；见 [构建说明](../../docs/BUILD.md)。

真实端点测试与 `complete_stats` 示例使用 `--suite xllm_live --no-run --no-single` 构建，再显式提供运行时密钥与端点。

## 诊断与重试

调用方可通过 `xllmRequestSetCancel()` 与 `xllmRequestSetTimeout()` 为一次完整调用（包括重试退避）绑定借用式取消令牌和`int64` 相对毫秒总预算。取消令牌必须存活到 `xllmClientComplete()` 返回，或异步 call 完成并销毁。取消返回 `XLLM_RESULT_CANCELLED`；deadline 返回 `XLLM_RESULT_TIMEOUT`，不会继续自动重试。

```c
xcancel* operation = xrtCancelCreate();
xllmRequestSetCancel(&request, operation);
xllmRequestSetTimeout(&request, INT64_C(120000));
result = xllmClientComplete(client, &request, NULL, &response, &error);
xrtCancelDestroy(operation);
```

成功响应和错误对象尾部都包含 `xllm_diagnostics`。其中保留尝试次数、是否耗尽重试、xrt 传输错误与阶段、系统错误、HTTP 是否已开始、是否已交付模型事件、连接复用、单调时钟里程碑、耗时和字节数。provider request id 仍分别通过 `xllm_response.sRequestId` 与 `xllm_error.sRequestId` 暴露。

`xllmClientComplete()` 默认最多尝试 3 次，使用有上限的指数退避，并识别 HTTP 408/409/425/429/500/502/503/504、限流和瞬态网络错误。只要已经解析并交付任一模型 SSE 事件，就不会自动重试，从而避免重复文本或工具调用。`uMaxAttempts = 1` 可关闭重试；超时仍按每次 HTTP 尝试计算。

## 当前边界

流式响应必须收到模型终止标记才算完成。输出上限中断工具调用时，返回
`XLLM_ERROR_OUTPUT_LIMIT`，不交付可执行工具，也不调用工具修改钩子；纯文本
达到上限仍保留 `XLLM_FINISH_LENGTH`，由应用决定如何继续。Responses 的
`max_output_tokens`、Chat Completions 的 `length` 和 Anthropic 的 `max_tokens`
采用相同判定。网络恢复及调整任务大小由宿主处理，库不会提高用户的输出限制。

- 当前输入内容为文本；图片、文件等多模态输入后续扩展。
- 全局限流、跨任务退避和配额策略仍由 xwork/宿主负责；xllm 只处理单次 provider 调用内的短暂失败。
- 目前以 chat-completions 兼容协议为首个闭环，后续 provider adapter 不改变上层请求/响应模型。

## v3.2 integration and ABI

This mainline includes the v3.1 hardened value/provider/transport contracts and
preserves the native-mainline `xllmRequestSetTimeout` entry point. Its signed
relative-millisecond budget begins once at call submission and spans retries.
`xllmRequestSetDeadline` accepts an absolute monotonic-microsecond deadline.
The last setter selects the budget form. The public request layout includes
both forms; rebuild native libraries, hosts and SDK consumers together.

Signed assistant text and per-block reasoning survive provider replay. Client
configuration is snapshotted before publication; transport errors retain their
structured primary cause. Tests include allocator failure sweeps, provider
wire fixtures, TLS, cancellation and deadline propagation. No live provider
credential is required for the bounded native suite.
