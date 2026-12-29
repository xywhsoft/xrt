# 构建与发布

## 成熟度门禁

仓库结构检查由 `tools/check_release_maturity.py` 统一执行：

```text
python tools/check_release_maturity.py
python tools/check_release_maturity.py --release
```

普通模式检查模块状态、登记资产、生产代码清单、模块测试、单头测试、文档、性能配置和体积配置。测试与文档按依赖闭包计算，允许聚合节点验证底层实现，但不允许任何生产代码脱离清单。

`--release` 是正式发布门禁；除上述检查外，它还会拒绝 `developing` 模块和 `review` 体系。只有目标平台的真实运行证据齐全后，严格模式才应通过。

XRT 使用模块清单驱动测试、裁剪、单头生成和库产物，避免在不同平台脚本中重复维护
源码列表、依赖、链接库和测试名称。
核心构建、打包与单头生成工具支持 Python 3.8 及以上版本。专项互通和性能诊断按各自工作流中的工具版本运行。

## 局部验证

### Linux 单头实现的包含顺序

建议把实现放在独立的 C 翻译单元中，先选择模块，再包含实现头。所有系统头（包括间接包含的头）放在其后，确保 libc 首次读取特性宏时能看到完整的目标设置。

```c
#define XRT_MODULE_JSON
#define XRT_IMPLEMENTATION
#include "single/xrt.h"
```

如果预编译头或其他依赖已经包含了 `<stdio.h>` 等系统头，在编译实现文件时传入
`-D_GNU_SOURCE -D_FILE_OFFSET_BITS=64`，并让相关翻译单元使用一致的文件偏移类型。
完整的 `XRT_MODULE_JSON` 会引入文件相关依赖。在严格 C11 的 glibc 构建中，只设置
`_POSIX_C_SOURCE=200809L` 可能仍缺少所需声明。仅需内存读写时可以同时选择
`XRT_MODULE_JSON_READ` 和 `XRT_MODULE_JSON_WRITE`。其他翻译单元可包含
`single/xrt_decl.h` 获取声明，声明头不会为应用设置 `_GNU_SOURCE`。

### Windows 目标版本

Windows 实现依赖 SRWLock 和 FLS。使用 Windows SDK 或 MinGW 时，请在所有系统头之前
设置 `_WIN32_WINNT` 至少为 `0x0600`。建议在编译命令中传入 `-D_WIN32_WINNT=0x0601`
或项目需要的更高版本。这个要求针对核心同步声明，具体模块的系统要求可能更高。
Windows x86 构建脚本和独立 MinGW i686 单头实现在未指定目标时默认使用 `0x0601`。
如果先包含了系统头，请显式设置编译参数。声明头不改变使用方目标。

```sh
python tools/build.py --compiler i686-w64-mingw32-gcc --arch x86 --suite mutex,cond,sem,event,thread,spin --no-examples --jobs 4
```

Windows 内部线程存储退役及 DLL 卸载回归：

```powershell
pwsh -NoProfile -File tools/check_runtime_thread_storage_retirement.ps1 -Tcc <tcc.exe>
```

该门分别用 GCC 和 TinyCC 构建私有单头 DLL，覆盖 FLS/TLS 释放失败后的重试、
重入/并发拒绝、依赖顺序与幂等，并在真实卸载后检查仍存活线程/Fiber 的析构和
`MEM_FREE`。不重建 `release/`；JSON 及构建/运行日志写入 `out/runtime_thread_storage_retirement/`。

`tools/build.py` 编译并运行指定根模块的模块化测试、示例和单头测试：

```text
python tools/build.py --compiler gcc --suite core,string
python tools/build.py --compiler tcc --arch x86 --suite all
python tools/build.py --compiler clang --suite net --no-single
```

`--suite` 接受一个模块、逗号分隔的多个根模块或 `all`。构建器从
`config/modules.json` 计算完整依赖闭包，不维护第二份源码清单。`--test`、
`--start-test`、`--single-test` 和 `--start-single-test` 可以缩小或续接回归范围；
`--exclude-test` 与 `--exclude-single-test` 可重复使用 glob，透明排除目标机缺失的运行时
能力测试；排除项只能用于兼容性分层，不能作为对应能力的发布证据。`--no-examples` 可在
完整测试门禁中跳过示例，`--trim-only` 只执行裁剪依赖门禁。筛选后没有可执行目标时构建器会报错；`--no-run` 只提供编译证据。同名入口使用独立产物路径。

编译、测试和性能验证优先用 `XRT_BUILD_OUT` 将本轮产物放到独立临时目录。
`tools/build.py` 和 `tools/measure_performance.py` 都使用这个输出根目录，未设置时默认使用
`out`。性能报告可用 `--report` 单独指定保留位置。
每轮结束后立即清理本轮产生的 `build`、`out` 等临时目录和产物，失败或中止时也要清理。
清理前核实路径和归属，共用目录只删除本轮产物，保留源码、正式交付物及其他任务的文件。

交叉编译使用 `--target-platform` 覆盖宿主平台的依赖和测试资产选择，使用 `--runner`
把生成的测试交给外部执行器。runner 命令会收到本地可执行文件路径作为最后一个参数；
不指定这两个参数时，构建器保持原有的本机编译与执行行为。Android AArch64 的自包含
协程测试可直接使用 NDK Clang 和仓库提供的 adb runner：

```text
python tools/build.py \
  --compiler "$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android24-clang" \
  --target-platform android \
  --suite coroutine,coroutine_scheduler,coroutine_event,future_coroutine,task_coroutine,task_group_coroutine,channel_coroutine \
  --no-single \
  --runner python3 tools/run_adb.py
```

完整 Android 实机回归应同时覆盖模块化实现、单头实现和裁剪依赖闭包：

```text
export ANDROID_SERIAL=<设备序列号>
export XRT_ADB=<adb 路径>

python tools/build.py \
  --compiler "$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android24-clang" \
  --target-platform android --suite all --no-single --no-examples \
  --runner python3 tools/run_adb.py

python tools/build.py \
  --compiler "$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android24-clang" \
  --target-platform android --suite all --start-single-test test_single \
  --no-examples --runner python3 tools/run_adb.py --jobs 4

python tools/build.py \
  --compiler "$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android24-clang" \
  --target-platform android --suite all --trim-only --no-examples
```

AArch64 协程发布门禁还必须分别使用 `-mbranch-protection=standard`、
`-fsanitize=shadow-call-stack` 以及两者组合重建并实机执行
`test_coroutine_abi_aarch64`。该测试连续切换 4096 次，检查 AAPCS64 非易失整数寄存器、
SIMD 寄存器、栈对齐和宿主/协程 ShadowCallStack 隔离。

`tools/run_adb.py` 依次检查设备、上传测试、执行并传播远端退出码，默认在结束后删除远端
可执行文件。多设备环境使用 `ANDROID_SERIAL` 或 runner 的 `--serial`；adb 不在 PATH 时
使用 `XRT_ADB` 或 `--adb`。Android 明确采用 `epoll + select` 网络后端，不会因为同时
定义 `__linux__` 而误启用尚未建立 Android 契约的 io_uring 路径。
Android shell 的 SELinux 策略可能拒绝创建硬链接或 FIFO；测试必须验证库返回结构化
`XERR_PERMISSION`，不能把平台能力限制伪装成功，也不能因此跳过符号链接和普通文件语义。

扩展库的产品级测试聚合可声明 `collect_dependency_assets`，取值只能是 `tests`、
`single_tests` 和 `examples`。构建器只从该聚合的依赖闭包中收集相同模块宏前缀的资产，
不会把核心 XRT 或另一个扩展库的测试误纳入；未声明的资产类型仍只使用聚合节点自身
登记的路径。正式扩展清单还必须提供与 `product` 同名的根模块，并覆盖产品内全部公开
功能模块。

## 单头文件

浮点转换的私有幂表可用 `python tools/gen_number_float_table.py` 从整数公式生成。

```text
python tools/amalgamate.py
python tools/amalgamate.py --check
```

生成结果为 `single/xrt.h`。调用方定义需要的 `XRT_MODULE_*` 根宏；实现单元再定义
`XRT_IMPLEMENTATION`。完整宿主可以选择 `XRT_MODULE_ALL`；完整生产构建可同时定义
`XRT_EXCLUDE_MEMORY_DEBUG` 以裁掉内存调试核心和报告层。普通应用应只选择实际使用
的模块。生成器按清单和真实本地 include 图稳定排序、按来源文件去重，并拒绝任何会被
展开规则移除却没有登记进清单的本地头；生成物不含时间戳，相同输入必须逐字节一致。
`--check` 不写文件，并先验证特性头，避免两份同时过期的生成物彼此掩盖。

## 扩展单头与依赖顺序

扩展实现头与声明头统一生成到仓库根目录的 `single/extlibs/`。
每个扩展只包含自己的公共声明、内部头与源码；核心 XRT 和其他扩展由调用方提供。
核心仍位于 `single/xrt.h`、`single/xrt_decl.h`。WebSocket 连接入口为 XRT → xws，广播入口为 XRT → xws → xws-group；
客户端在 xhttp-client 和 xws 之后包含 xws-client，服务端在 xhttp-server 和 xws 之后包含 xws-server；SMTP、POP3、IMAP 使用邮件基座时为 XRT → xmail → 协议扩展。
声明模式同样按依赖顺序先包含核心和依赖产品的 `_decl.h`。

生成或校验全部 14 个扩展及核心：

```text
python tools/amalgamate.py --all
python tools/amalgamate.py --all --check
```

按清单生成一个产品时，也会生成其独立交付的依赖单头：

```text
python tools/amalgamate.py --manifest extlibs/xws/config/modules.json
```

HTTP 的独立库通过公开 API 组合。以最小 Client 为例，在实现翻译单元中先解析 features，再提供一次核心与各扩展实现；其他翻译单元使用相同模块配置并只包含声明。

```c
#define XHTTP_CLIENT_MODULE_HTTP_CLIENT
#include <xhttp-client/features.h>
#include <xhttp-policy/features.h>
#include <xhttp/features.h>
#define XRT_IMPLEMENTATION
#include "single/xrt.h"
#define XHTTP_IMPLEMENTATION
#include "single/extlibs/xhttp.h"
#define XHTTP_POLICY_IMPLEMENTATION
#include "single/extlibs/xhttp-policy.h"
#define XHTTP_CLIENT_IMPLEMENTATION
#include "single/extlibs/xhttp-client.h"
```

features 在核心声明/实现之前确定闭包，实现按依赖顺序排列。HTTP 可独立编译多个翻译单元，链接一份核心；各产品单头不复制核心和兄弟实现。静态/动态打包的 `packages.json` 记录所有权和链接顺序。详细迁移见 [HTTP 分层](../extlibs/xhttp/docs/design/http-layers.md)。

部分 xruntime 与邮件模块仍复用依赖内部快速路径，使用其原有同一翻译单元组合要求。

## 生成文档

示例索引和大型 API 家族的公共符号参考都由清单与源码生成：

```text
python tools/generate_example_index.py
python tools/generate_api_reference.py
```

发布和 CI 使用 `--check`，确保新增、删除或改名公共符号后文档不会静默过期。

## 静态库与动态库

`tools/package.py` 只生成库，不以打包成功代替测试：

```text
python tools/package.py --compiler gcc --arch x64 --suite all --kind static
python tools/package.py --compiler gcc --arch x64 --suite all --kind shared
python tools/package.py --compiler tcc --arch x86 --suite core,string --kind static
```

发布门禁应追加 `--verify`。它会从独立翻译单元包含公共头、链接刚生成的库并运行
`xrtVersion`，从而同时检查归档格式、导入库、动态符号和运行时装载路径。静态库还会
用 whole-archive 强制解析全部归档成员；TCC 缺少可移植 whole-archive 参数时改为直链
全部对象，因此最小消费者不能隐藏未解析依赖：

```text
python tools/package.py --compiler gcc --suite all --kind static --verify
python tools/package.py --compiler gcc --suite all --kind shared --verify
```

GNU、Clang 和 TCC 使用 GNU 风格对象与归档器；`--archiver` 可以显式指定 `ar` 或
`llvm-ar`。Windows 的 GCC/Clang 动态库同时生成 `libxrt.dll.a`，TCC 只承诺生成
DLL，因此其 Windows shared 模式不能使用 `--verify`；需要可链接发布物时应选择
静态库或带导入库的工具链。Linux 和 macOS 分别生成 `.so` 与 `.dylib`。
GNU 静态归档按有界命令长度分批追加对象，再统一生成索引，不要求归档器支持
`@response-file`，因此可以兼容旧版 binutils。

MSVC 或 clang-cl 必须从已经初始化目标架构的 Developer Command Prompt 运行：

```text
python tools/package.py --compiler cl --arch x64 --suite all --kind static
python tools/package.py --compiler cl --arch x64 --suite all --kind shared
```

MSVC 使用 `lib.exe`，clang-cl 可以使用 `llvm-lib`；也可通过 `--archiver` 明确选择。
若开发环境暴露 `VSCMD_ARG_TGT_ARCH`，构建器会拒绝与 `--arch` 不一致的目标。

发布前可先预览并清理工作树中的可再生输出：

```text
python tools/clean.py
python tools/clean.py --apply
```

默认模式只处理构建目录、工具缓存和已知测试输出。`--history` 会额外处理维护目录中的
可再生产物；它不会删除受版本控制保护的源码、测试、文档或脚本。

库按工具链、架构、模块组合和种类隔离到 `release/`；可用 `XRT_PACKAGE_OUT` 指定独立、干净的构建输出目录。模块化库只包含 `--suite`
闭包；使用方包含头文件时必须选择同一组或更窄的根模块，不能调用未编入库的符号。
Windows 动态库使用方还应定义 `XRT_USE_SHARED`，构建器本身会为动态库对象定义
`XRT_BUILD_SHARED`。静态库不需要这两个宏。

## 性能报告

`tools/measure_performance.py` 按 `config/performance_profiles.json` 编译当前裁剪单头，
串行执行预热与正式样本，并输出包含环境身份、原始样本、中位数和噪声统计的 JSON。
日常和 CI 只运行小规模 smoke：

```text
python tools/measure_performance.py --compiler gcc --arch x64 --smoke
```

发布候选在固定机器上与同环境基线比较：

```text
python tools/measure_performance.py --compiler E:/software/w64devkit/bin/gcc.exe --arch x64 --baseline dev/bench/performance/PERFORMANCE_BASELINE_WINDOWS_GCC16_X64.json --check
```

工具会拒绝 CPU、亲和范围、电源计划、编译器、参数、样本策略或 runner 指纹不同的
比较。共享 CI 主机不执行绝对性能比较，只负责严格编译、真实 smoke 和工具边界测试。

## 体积报告

`tools/measure_size.py` 对代表性裁剪组合生成可重复的发布体积报告。默认测量配置中的
全部 profile 和单头、静态库、动态库三类产物：

```text
python tools/measure_size.py --compiler gcc --arch x64
python tools/measure_size.py --compiler gcc --arch x64 --kind single
python tools/measure_size.py --compiler gcc --arch x64 --profiles network,http_websocket
python tools/measure_size.py --compiler gcc --arch x64 --profiles all
```

`--profiles *` 表示全部 profile；`--profiles all` 只表示完整库，二者没有重叠含义。
`--kind` 可以重复指定。单头实现以 `-O2 -Werror` 编译，静态库和动态库复用
`tools/package.py` 的发布闭包，因此体积门禁也会验证真实发布构建。

正式基线比较必须显式提供同环境报告：

```text
python tools/measure_size.py --compiler E:/software/w64devkit/bin/gcc.exe --arch x64 --baseline dev/bench/size/SIZE_BASELINE_WINDOWS_GCC16_X64.json --check
```

报告只允许比较相同的平台、机器架构、编译器家族和版本、`size` 工具版本、目标架构、
优化级别、strip 状态及 profile 模块闭包。路径不参与比较。默认增长阈值登记在
`config/size_profiles.json`；超过阈值必须定位原因，不能用不同工具链或直接覆盖基线
消除失败。

### 按最终应用选择小体积配置

对单头静态编入的程序，用实际调用的入口比较体积。下面的最小消费者检查版本、分配和释放，
加 `-DPROBE_JSON=1` 会再解析一个字段。可将代码保存为仓库根目录下的 `consumer.c`，也可替换为自己的主程序。

```c
#if PROBE_JSON
#define XRT_MODULE_JSON_READ
#endif
#define XRT_IMPLEMENTATION
#include "xrt.h"

int main(void)
{
    void* p = xrtMalloc(32);
    if (!p || !xrtVersion()[0]) return 1;
    xrtFree(p);
#if PROBE_JSON
    xvalue* obj = xrtJsonParse((xstrview){"{\"a\":1}", 7});
    if (!obj || xrtValueCount(obj) != 1) return 2;
    xrtValueRelease(obj);
#endif
    return 0;
}
```

Windows MinGW GCC 可先比较 `-O2` 与 `-Os`，在 PowerShell 中执行以下命令。

```powershell
gcc -std=c11 -O2 -Isingle -DPROBE_JSON=1 consumer.c -o normal.exe
gcc -std=c11 -Os -Isingle -DPROBE_JSON=1 consumer.c -o small.exe
.\normal.exe
.\small.exe
size normal.exe small.exe
```

Linux GCC 配合支持段回收的链接器，还可让链接器剔除未使用的函数和数据。

```sh
gcc -std=c11 -O2 -Isingle -DPROBE_JSON=1 consumer.c -pthread -lm -o normal
gcc -std=c11 -Os -ffunction-sections -fdata-sections -Wl,--gc-sections -Isingle -DPROBE_JSON=1 consumer.c -pthread -lm -o small
./normal && ./small && size normal small
```

去掉两条编译命令中的 `-DPROBE_JSON=1` 即可测量 Core。比较 `text`、`data`、`bss` 和交付文件大小，
并复测实际应用的吞吐和延迟。在本机 Windows GCC 上，额外启用段回收反而增大了部分程序的交付文件。
这些选项由应用自行选择，保留默认构建和发布体积基线。

## 发布顺序

一个发布候选至少按以下顺序验证：

1. 核心 XRT 对目标编译器运行 `tools/build.py --suite all`；扩展库运行其产品测试聚合，避免跨产品重复回归。
2. 运行 `--trim-only` 验证全部直接依赖守卫。
3. 运行 `tools/amalgamate.py` 并完成 `single_all_tests`。
4. 用 `tools/package.py --verify` 生成并验证需要发布的静态库和动态库。
5. 运行 `tools/measure_size.py --check` 比较同工具链发布体积。
6. 运行 `tools/measure_performance.py --check` 比较固定机器性能基线。
7. 执行协议、跨平台、sanitizer 和 fuzz 门禁。

新增模块应通过清单登记依赖、测试和发布条件，使构建与发布工具取得同一依赖闭包。
