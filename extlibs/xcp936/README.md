# xcp936

可选的 XRT 单字符编解码扩展。包含 xcp936.h 即可使用，不分配内存，不依赖系统区域设置。支持 GBK 双字节映射、ASCII 和 Windows CP936 的单字节欧元符号 0x80。未分配的码位、私有映射、GB18030 四字节序列及不可表示的字符返回 0。调用者负责跨块保留未完成的字节，不能把 0 当成替换字符。

```c
#include "xcp936.h"
int main(void) {
    unsigned char input[] = {0xd6, 0xd0}, output[2];
    uint32_t scalar;
    return xcp936Decode(input, 2, &scalar) == 2 &&
           xcp936Encode(scalar, output, sizeof(output)) == 2 ? 0 : 1;
}
```

在本目录运行 `python generate.py --check` 校验 Python 内置 gbk 映射生成的表，运行 `cc -std=c99 test.c -o test && ./test` 做全量双字节和边界回归。更新映射时先运行 `python generate.py`，再提交生成文件。每个用到该头的翻译单元可能产生独立的只读表，建议只在一个实现文件包含。
