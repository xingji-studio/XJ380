# XAPI CPU 信息（x86_64）

`#include <xcpuid.h>` 可单独用于 C/C++；`xapi.h` 和 `x3api.h` 也包含这些声明。
现有 `xapi_GetCpuModel`、`xapi_GetSystemStats` 和 `xapi_GetMemorySize` 不变。

```cpp
#include <xcpuid.h>

void inspect_cpu()
{
    XCPUIDRegs regs = {};
    if (xapi_Cpuid(0, 0, &regs) != 0) return;
    if (regs.eax >= 7 && xapi_Cpuid(7, 0, &regs) == 0) {
        // regs.eax / ebx / ecx / edx 为本次查询的原始结果。
    }
    char vendor[13], brand[49];
    if (xapi_CpuidVendor(vendor) != 0) vendor[0] = 0;
    if (xapi_CpuidBrand(brand) != 0) brand[0] = 0;
    uint64_t mask = 0;
    if (xapi_CpuidFeatures(&mask) == 0) {
        for (int i = 0; i < XCPUID_FEAT_COUNT; ++i) {
            if (!(mask & (1ULL << i))) continue;
            const char *name = xapi_CpuidFeatureName((XCPUIDFeature)i);
            // 将 name 加到“关于本机”的 CPU 特性列表。
            (void)name;
        }
    }
}
```

## 结果和边界

- `xapi_Cpuid(leaf, subleaf, &regs)` 对应 7522。传入两个 32 位选择器，成功返回 0，输出 16 字节，按 EAX、EBX、ECX、EDX 排列。未定义的叶可能返回别的叶的值。解读前用 `xapi_CpuidMaxLeaf(0, &max)` 或 `xapi_CpuidMaxLeaf(1, &max)` 检查基本或扩展范围；各子叶按其各自的枚举规则处理。
- `xapi_CpuidFeature(XCPUID_FEAT_AVX2)` 返回 1、0 或负错误码；判断支持时只比较 `== 1`。`xapi_CpuidFeatures` 一次生成已定义特性的位图，枚举值即位号。报告的是 CPUID 位，不是 OS 提供的指令执行许可。例如 AVX 还要求 OSXSAVE 和合适的 XCR0 状态。虚拟机只会看到虚拟 CPU 公开的特性。
- `xapi_CpuidPhysicalCores()` 和 `xapi_CpuidLogicalProcessors()` 返回当前处理器封装的核数和逻辑处理器数估计，优先解析 `1Fh`、`0Bh`，再走厂商回退。旧处理器可能只报告可寻址上限。已检测到的混合架构不按同一 SMT 比例推算物理核心。系统实际 CPU 数用 `xapi_GetSystemStats` 的 `cpu_count`；它不是物理核心数。
- `xapi_CpuidNominalBaseMHz` / `xapi_CpuidMaxMHz` 从 `16h` 读取标称基础/最高 MHz；`xapi_CpuidTscFrequencyMHz` 从 `15h` 的晶振与倍率计算时间戳计数器频率，四舍五入到 MHz。三者都接收 `uint32_t *`，仅在返回 0 时读取输出。`xapi_GetCpuFrequencyMHz()` 对应 7523，直接返回基础 MHz，未知时返回 0。以上都不是瞬时主频。
- 负错误码示例：`-ENOSYS` 旧内核缺少调用、`-EOPNOTSUPP` 缺少可用信息、`-EAGAIN` 拓扑枚举中处理器变化。不要把错误码当成核数或频率。

## 测试

`python3 -B tests/test_xcpuid.py -v` 使用 Clang/LLD 生成独立 x86_64 测试程序，非 x86_64 Linux 主机还需要 `qemu-x86_64`。测试使用实际 XAPI 查询代码与产品分派片段，替代内核入口及用户内存复制，不代替完整系统启动测试。
