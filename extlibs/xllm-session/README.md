# xllm-session

`xllm-session` 是 xllm 之上的上下文治理层：轮次账本、输入预算、只追加窗口、压缩事务与持久化。它不执行模型调用——那是 `xllm` 核心的职责。

依赖：兄弟目录的 [`xllm`](../xllm)（核心调用层）与 XRT 核心公共 API（文件原子写、目录、JSON 读取、时间）。

## 当前能力

- GLM-5.1 的 200K context / 128K 单次输出上限默认配置，调用方可显式覆盖
- 独立的输出上限与输出预留；短上下文可使用完整输出上限，长上下文动态收缩本轮 `max_tokens`
- `context - output_reserve - safety_reserve` 输入预算
- 同一窗口内消息只追加，跨越压力阈值时保持工具结果原样。默认在 95% 申请整体压缩
- 在完整调用批次边界提交摘要，先写日志再切换窗口。摘要引用的文件清单随事务固定
- 会话只生成请求视图和压缩计划。调用者在 xllm 上执行请求，再向会话提交响应或摘要。工具和重试循环由 xwork 调度
- 未完成工具调用隔离，禁止压缩不完整轮次
- 原子 JSON 快照、进程重启加载及摘要连续性
- 格式 7 的快照和日志保留多模态 parts、二进制附件、native 数据、结果资产清单和任务交付身份。旧格式交给离线工具处理
- 先写后确认的增量 NDJSON 日志、快照检查点和快照后重放恢复
- 崩溃残尾自动截断、日志序号去重，以及完整损坏记录的显式拒绝
- 会话深分叉，保留摘要、序号与压缩检查点，并隔离父子分支的后续状态

独立静态库的[最小 C 消费者](tests/package/test_consumer.c)由下方打包命令编译、链接并执行。详细边界见 [docs/CONTEXT-GOVERNANCE.md](docs/CONTEXT-GOVERNANCE.md)。

## 构建

依赖闭包由 `config/modules.json` 声明，公共入口是 `include/xllm-session.h`，实现位于 `src/`，每个 `.c` 独立编译。构建、测试、单头生成与 CI 均使用仓库根目录的统一工具；目录规范见 [扩展库开发说明](../README.md)。

从仓库根目录执行（Windows 与 POSIX 使用同一入口）：

```sh
python tools/build.py --compiler gcc --manifest extlibs/xllm-session/config/modules.json --suite xllm_session --jobs 4
python tools/package.py --compiler gcc --manifest extlibs/xllm-session/config/modules.json --suite xllm_session --kind static --verify
python tools/amalgamate.py --manifest extlibs/xllm-session/config/modules.json
```

单头实现与声明分别生成到 `single/extlibs/xllm-session.h` 和 `single/extlibs/xllm-session_decl.h`，只包含本库代码。调用方先提供核心 XRT，再按依赖顺序提供扩展；见 [构建说明](../../docs/BUILD.md)。

## 模块边界

```text
xcode CLI
    -> xwork             Agent 循环、工具执行、审批、循环保护
        -> xllm-session  本库：上下文账本、预算、持久化、压缩
        -> xllm          一次模型调用、SSE、provider 适配
            -> xrt       核心 HTTP/1.1 wire、TLS、future、网络运行时
```

## 持久化与预算

公共 ABI 为 6，存储版本为 7。文件和内存入口都要求校验和、完整的消息结构和严格的数字类型。快照保留模型标识、窗口代次、已冻结的摘要资产及可用的服务端计数。上传内容和访问凭据由调用者隔离。快照、日志需要按会话私有数据保护。

有完整输入与输出计数时，按两者之和加新消息估算窗口占用。缓存读取已包含在输入中，缺失与零分别表示。助手和计数使用同一条日志记录。切换画像、插入置顶内容、整体压缩或回退后重新计数。只有仍然包含完整计数前缀的分支继承旧用量。
