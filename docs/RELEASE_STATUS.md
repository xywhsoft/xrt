# 发布支持

本页说明发布产物的验证边界。公开头文件、模块清单和自动化测试共同构成当前版本的可交付范围；示例能编译不等同于目标平台已经完成运行验证。

## 发布前检查

发布候选应从干净的输出目录完成：构建模块化库、生成并校验单头包、运行对应平台的测试，以及复核[第三方组件](THIRD_PARTY.md)的许可证。具体命令和产物位置见[构建与发布](BUILD.md)。

正式标签 `vMAJOR.MINOR.PATCH` 必须通过 `check_release_maturity.py --release` 并与公开头及解包后实际运行的库版本一致。手动演练只生成预览产物，不创建草稿。`tools/release_bundle.py` 在独立目录构建，归档只包含公开头、单头、静态/动态库及导入库、许可证和元数据，并从解包目录验证消费者；中间对象、缓存和测试程序不交付。预览示例：`python tools/release_bundle.py --suite core --output xrt-preview.tar.gz`。

跨编译只能证明声明、编译和链接闭包。涉及文件通知、网络后端、TLS、进程或高并发取消的改动，应在目标系统上执行真实收发、关闭和资源回收测试。

生成文件与历史归档的保留边界见[仓库资产策略](ARTIFACT_POLICY.md)。正式单头、声明头、特性头和参考文档必须与其输入保持一致；`archive/` 不属于发布门禁。

## 编译器兼容优先级

编译器兼容按 `GCC > TCC > Clang > VC` 分配门禁深度和回归修复优先级。Apple Clang 同时是 macOS/iOS 的平台条件；clang-cl 继续用于补充 Windows ABI 诊断，但不替代 cl 门禁。

| 层级 | 当前门禁 | 发布承诺 |
| --- | --- | --- |
| GCC | Linux/Windows 全模块、单头、裁剪和包验证；GCC 12 基线 | 一级兼容，合并前必须通过 |
| TCC | Linux 0.9.27 的 core、string、socket、单头、裁剪和静态包 | 二级兼容；稳定基础门禁必须通过，覆盖逐步扩展 |
| Clang | Linux Clang 18 的 core、string、socket、单头、裁剪和静态/动态包；macOS Apple Clang 全模块；nightly 全模块与 sanitizer/fuzz | 三级兼容；基础门禁必须通过，平台和诊断覆盖独立保留 |
| VC | cl/clang-cl x86/x64 包验证，cl x64 模块头与单头声明 smoke | 四级兼容；不降低已经稳定的包 ABI 证据 |

TCC 的 Windows shared 模式没有可移植 import library，当前只承诺静态包验证。Clang 的 Linux C 驱动、Apple Clang 和 Windows clang-cl 分属不同平台证据；其中 Linux Clang 18 是固定基础线，不能用 sanitizer、fuzz 或 clang-cl 的成功代替。

## 待验证模块

核心与 xhttp 清单当前没有 `developing` 节点。新增待验证节点时，须在本节逐项列出模块名。

## TLS 客户端证书认证

`tls_client_auth` 已完成核心模块功能验收。V1 保留 TLS 1.2/1.3 完整握手语义。
V2 可分别开启 TLS 1.3 的身份绑定恢复和握手后认证。仅在握手后发送身份证明的
连接不保留票据。详见[认证契约与验证范围](development/tls-client-auth.md)。

Linux CI 的 `Run Core TLS client authentication gates` 持续执行模块化测试、单头裁剪、
票据容量检查和独立 OpenSSL 对端回归。版本发布仍须按目标平台执行发布前检查。

## io_uring 门禁

GitHub 托管 Linux runner 可能因 seccomp 禁用 io_uring；在这类环境中，相关检查只保留编译与链接证据。需要 io_uring 的发布候选必须在支持该功能的真实 Linux 内核上运行网络、TLS、取消、超时和关闭测试。显式选择 io_uring 时不得把其他后端的结果当作等价运行证据。

核心与 xhttp 的模块清单当前没有 `developing` 状态的 io_uring 节点。若未来出现待验证节点，应在上方待验证模块一节以 `- \`模块名\`` 的形式列出，并在完成真实运行验证后更新清单和本页。

## 平台与后端选择

平台相关能力按模块和构建配置提供。应用在启用可选后端前，应先检查[特性选择](FEATURE_SELECTION.md)中的编译条件，并在实际部署平台上执行自己的集成测试。应用层 HTTP、WebSocket 等扩展能力由其各自发布包维护，不自动成为核心库的兼容性承诺。
