# XRT 扩展库

`extlibs/` 中的扩展建立在 XRT 公共 API 之上。每个扩展必须先获得所需核心模块；扩展单头只包含自身代码。正式实现不使用核心 `src/internal/`。

## 开发范式

全部扩展使用相同目录和仓库根目录工具：

```text
extlibs/<product>/
├── config/                    模块依赖、性能与体积配置
│   └── modules.json           源码、头文件、测试、示例、文档的唯一清单
├── include/<product>.h        公共聚合入口
├── include/<product>/         公共 API 与生成的 features.h
├── src/<system>/              独立编译的实现文件
├── src/internal/              本库私有声明与结构
├── tests/                     模块化测试、single/ 与 package/ 消费测试
├── examples/                  使用公共 API 的示例
├── bench/                     性能基准
└── docs/api/reference.md      按公共头生成的 API 参考
```

`modules.json` 的 `depends` 声明核心及其他扩展模块；跨扩展依赖用 `dependency_manifests` 引入。需要内存诊断等额外能力的测试使用测试套件模块声明，不加入产品依赖。核心公开 API 使用 `XRT_API`；独立交付的 HTTP 与 WebSocket 产品使用各自导出宏，归档只拥有本库源码。

所有 CI 位于根目录 `.github/workflows/`。各扩展使用 `tools/build.py`、`tools/package.py`、`tools/generate_extension_features.py`、`tools/amalgamate.py`、`tools/generate_api_reference.py`、`tools/measure_performance.py` 和 `tools/measure_size.py`。构建与测量的临时产物进入根目录 `out/`，统一打包的交付产物进入根目录 `release/`。

认证故障注入与覆盖率测试中的 `tests/support/implementation.c` 是测试专用源码包含入口，供替换调用与故障注入使用；生产构建按清单独立编译 `src/` 中的文件。

例如，从仓库根目录执行：

```sh
python tools/build.py --compiler gcc --manifest extlibs/xllm/config/modules.json --suite xllm --jobs 4
python tools/package.py --compiler gcc --manifest extlibs/xllm/config/modules.json --suite xllm --kind static --verify
python tools/generate_extension_features.py --check extlibs/xllm/config/modules.json
python tools/check_release_maturity.py --release --manifest extlibs/xllm/config/modules.json
python tools/measure_performance.py --config extlibs/xllm/config/performance_profiles.json --smoke
python tools/measure_size.py --config extlibs/xllm/config/size_profiles.json --kind single
```

## 当前扩展

| 产品（目录名） | 已实现的主要能力（含可选模块） |
| --- | --- |
| [xruntime](xruntime/README.md) | 类型化运行时、动态值与语言运行时支撑 |
| [xhttp](xhttp/README.md) | HTTP 消息与字段编解码，无 I/O |
| [xhttp-client](xhttp-client/README.md) | HTTP 客户端、可选 TLS/Future/连接池 |
| [xhttp-server](xhttp-server/README.md) | HTTP 服务器、可选路由/文件服务 |
| [xhttp-policy](xhttp-policy/README.md) | CookieJar、缓存、认证会话、重试/重定向策略 |
| [xws](xws/README.md) | WebSocket 已建立连接运行时 |
| [xws-client](xws-client/README.md) | WebSocket 客户端握手 |
| [xws-server](xws-server/README.md) | WebSocket 服务端 Upgrade 与可选路由 |
| [xws-group](xws-group/README.md) | WebSocket 连接集合与广播 |
| [xmail](xmail/README.md) | MIME 内容层与邮件传输基座 |
| [xsmtp](xsmtp/README.md) | SMTP 客户端 |
| [xpop3](xpop3/README.md) | POP3 客户端 |
| [ximap](ximap/README.md) | IMAP 客户端 |
| [xssh](xssh/README.md) | 分层 SSH 协议 |
| [xrudp](xrudp/README.md) | 可靠 UDP 会话、重传与拥塞控制 |
| [xacme](xacme/README.md) | ACME 证书申请与管理 |
| [xjwt](xjwt/README.md) | JWT/JWS 签发、验证与 JWKS |
| [xoauth2](xoauth2/README.md) | OAuth2 客户端与 OIDC 应用组合支持 |
| [xllm](xllm/README.md) | 单次模型调用、流式响应与提供方适配 |
| [xllm-session](xllm-session/README.md) | 会话账本、预算、压缩与持久化 |
| [xwork](xwork/README.md) | Agent 循环、工具执行与审批 |
| [xredis](xredis/README.md) | 二进制命令编码、RESP2/3 增量解析、异步 TCP/TLS 客户端与共享连接池，可选 Sentinel 发现与 Cluster 拓扑刷新、路由 |
| [xcron](xcron/README.md) | 五字段/含秒六字段表达式编译、日历匹配与搜索，可选由应用轮询或等待驱动的 UTC 作业调度 |
| [xrpc](xrpc/README.md) | JSON-RPC 2.0 编解码、ID 匹配与分发；应用驱动的无 I/O 双工端点，支持 Future、通知、批量、本地截止和取消 |
| [xmqtt](xmqtt/README.md) | MQTT 5.0（可选 3.1.1）客户端与独立可选的 broker；支持 QoS 0/1/2、订阅路由、保留消息和会话恢复 |
| [xtp](xtp/README.md) | XTP 3.0 二进制消息协议（Codec、无 I/O Session、可选恢复投递及 TCP/TLS/WS/xrudp 适配） |

### 生产验收

上表只列已实现能力，不代表正式发布资格。`xcron`、`xredis`、`xrpc`、`xmqtt` 和 `xtp` 的清单仍含 `developing` 模块；以产品清单及 `tools/check_release_maturity.py --release --manifest <清单>` 为准。MQTT 另见[能力与负载验收计划](../docs/development/service-extensions-plan.md#mqtt-server-delivery)，XTP 另见[生产验收手册](xtp/docs/production-acceptance.md)。

目录名与清单 `product` 标识不混用：带连字符的产品目录对应带下划线的清单标识，例如 `xllm-session` 对应 `xllm_session`；目录和公共头仍为 `xllm-session`。依赖链为 `xwork → xllm-session → xllm → xrt`。`xoauth2` 与 `xjwt` 各自依赖核心，OIDC 示例与测试在应用层组合两者。

## 单头发布布局

根目录 `single/extlibs/<product>.h` 和 `<product>_decl.h` 分别提供实现与声明，均只展开所属产品代码。先选择最外层扩展的 `*_MODULE_*`，按依赖顺序处理 features，提供核心头后再提供依赖扩展和本扩展。具体组合示例见 [构建说明](../docs/BUILD.md)。

```sh
python tools/amalgamate.py --all
python tools/amalgamate.py --all --check
```
