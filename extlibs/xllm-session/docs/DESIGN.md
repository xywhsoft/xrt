# xllm-session 4

本库依赖 xllm 消息类型与 XRT 存储能力。调用方独占会话写入权。模型、网络、工具、权限、重试和任务调度由调用方管理。公开声明见 [api.h](../include/xllm-session/api.h)。

## 一轮对话

1. 使用 `xllmSessionCreateForProfile` 或 `xllmSessionRecover`。恢复后用 `xllmSessionApplyProfile` 提交当前选择。可选的日志应在新会话首次写入前启用。
2. 以 `xllmSessionBeginTurn` 和 `xllmSessionAddText` 追加输入。通过 `xllmSessionGetStats` 检查容量与窗口代次。
3. 用 `xllmSessionBeginModelCall` 声明一次调用。以 `xllmSessionBuildRequestView` 构建借用视图。在释放请求前，宿主不得修改或销毁会话。跨线程读取使用 `xllmSessionSnapshotCreate` 创建的不可变快照。
4. 由调用方执行 `xllmClientComplete`。释放请求后，提交 `xllmSessionAddAssistantResponse` 或在失败时调用 `xllmSessionAbortModelCall`。含工具调用时先提交已定稿的所有配对结果，再继续调用。
5. 会话仅存放已定稿的模型消息。原始日志、工作区资源、可撤销的回读授权和执行收据由调用方另行管理。

## 整体压缩

`xllmSessionPrepareCompaction` 选择不切断工具配对的边界。调用者通过 `xllmCompactionBegin` 与 `xllmCompactionPrompt` 发起独立的摘要任务。用 `xllmCompactionSetUsage` 记录其独立用量。会话在 `xllmSessionCommitCompaction` 校验摘要和事务，冻结摘要附带的文件清单，先写日志，再发布新窗口。中止时调用 `xllmCompactionAbort`，最后用 `xllmCompactionDestroy` 释放事务。摘要请求不能更新主窗口的服务端用量。

## 故障边界

完整响应与其用量在同一条记录内写入。已知写入失败时回滚到原长度。落盘结果无法确认时停止写入，重新恢复后核对日志。检查点先原子替换快照，再清空已覆盖的日志。恢复按序号跳过已覆盖记录。格式 7 保留定稿结果引用、原件键与字节数、摘要校验值，以及与消息一起提交的任务发出或消费标记。交付语义由调用者解释。恢复拒绝其他版本。详见[预算和存储约束](CONTEXT-GOVERNANCE.md)。
