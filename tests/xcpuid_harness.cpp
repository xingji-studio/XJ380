// Freestanding x86_64 test. Only the syscall boundary is adapted; no libc.
#include <xcpuid.h>
#include <xtuiapi.h>
#include <errno.h>

struct Row { uint32_t leaf, subleaf; XCPUIDRegs regs; };
static Row table[32];
static unsigned rows, calls, unknown;
static bool native, old_kernel, fault;
static void add(uint32_t leaf, XCPUIDRegs regs, uint32_t subleaf = 0)
{
    table[rows++] = {leaf, subleaf, regs};
}
static void reset()
{
    calls = unknown = rows = 0;
    native = old_kernel = fault = false;
}

static void asm_cpuid(uint32_t leaf, uint32_t subleaf, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
    ++calls;
    if (native)
    {
        asm volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "0"(leaf), "2"(subleaf));
        return;
    }
    for (unsigned i = 0; i < rows; ++i)
    {
        if (table[i].leaf != leaf || table[i].subleaf != subleaf) continue;
        const XCPUIDRegs &r = table[i].regs;
        *a = r.eax; *b = r.ebx; *c = r.ecx; *d = r.edx;
        return;
    }
    ++unknown;
    *a = *b = *c = *d = 0;
}
static int xapi_current_pagedir() { return 1; }
static bool copy_to_user_pagedir(int, void *out, const void *src, size_t size)
{
    if (fault || size != 16) return false;
    for (size_t i = 0; i < size; ++i) ((unsigned char *)out)[i] = ((const unsigned char *)src)[i];
    return true;
}
#include "frequency.inc"
extern "C" uint64_t enter_syscall(uint64_t nr, uint64_t leaf, uint64_t subleaf, uint64_t out,
                                  uint64_t, uint64_t, uint64_t)
{
    if (old_kernel) return (uint64_t)-ENOSYS;
    struct { uint64_t rax, rdi, rsi, rdx; } state = {nr, leaf, subleaf, out};
    auto *regs = &state;
    switch (nr)
    {
#include "dispatch.inc"
    default: return (uint64_t)-ENOSYS;
    }
    return regs->rax;
}
static bool equal(const char *s, const char *t)
{
    while (*s && *s == *t) { ++s; ++t; }
    return *s == *t;
}
#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (0)
static int check()
{
    static_assert(XAPI_GET_CPU_MODEL == 7434 && XAPI_GET_MEMORY_SIZE == 7435, "legacy ABI");
    static_assert(XAPI_CPUID == 7524 && XAPI_GET_CPU_FREQUENCY == 7525, "CPUID ABI");
    XCPUIDRegs r = {};
    add(0xffffffffu, {1, 2, 3, 4}, 0xffffffffu);
    CHECK(xapi_Cpuid(0xffffffffu, 0xffffffffu, &r) == 0);
    CHECK(r.eax == 1 && r.ebx == 2 && r.ecx == 3 && r.edx == 4);
    CHECK(xapi_Cpuid(0, 0, nullptr) == -EINVAL);
    CHECK((int64_t)enter_syscall(XAPI_CPUID, 1ull << 32, 0, (uint64_t)&r, 0, 0, 0) == -EINVAL);
    CHECK((int64_t)enter_syscall(XAPI_CPUID, 0, 1ull << 32, (uint64_t)&r, 0, 0, 0) == -EINVAL);
    struct alignas(8) { uint32_t prefix; XCPUIDRegs regs; } aligned = {};
    CHECK(xapi_Cpuid(0xffffffffu, 0xffffffffu, &aligned.regs) == 0 && aligned.regs.edx == 4);
    fault = true;
    CHECK(xapi_Cpuid(0, 0, &r) == -EFAULT);
    old_kernel = true;
    CHECK(xapi_Cpuid(0, 0, &r) == -ENOSYS && xapi_GetCpuFrequencyMHz() == 0);
    CHECK(xapi_CpuidFeature(XCPUID_FEAT_SSE) == -ENOSYS);
    reset();
    add(0, {0x1f, 0x756e6547, 0x6c65746e, 0x49656e69});
    add(1, {0, 16u << 16, 1u << 28, 1u << 26});
    add(7, {0, (1u << 31) | (1u << 5), 0, 0});
    add(0x80000000, {0x80000008, 0, 0, 0});
    add(0x80000001, {0, 0, 1u << 5, 0});
    add(0x80000002, {0x44434241, 0x48474645, 0x4c4b4a49, 0x504f4e4d});
    add(0x80000003, {0x54535251, 0x58575655, 0x62615a59, 0x66656463});
    add(0x80000004, {0x6a696867, 0x6e6d6c6b, 0x7271706f, 0x76757473});
    add(0x1f, {1, 2, 1u << 8, 3});
    add(0x1f, {3, 8, 2u << 8, 3}, 1);
    add(0x1f, {4, 16, 5u << 8, 3}, 2);
    add(0x1f, {}, 3);
    add(0x15, {2, 200, 24000000, 0});
    add(0x16, {0xffff0000u | 3200, 0x10000 | 4600, 100, 0});
    char vendor[13], brand[49];
    CHECK(!xapi_CpuidVendor(vendor) && equal(vendor, "GenuineIntel"));
    CHECK(!xapi_CpuidBrand(brand) && equal(brand, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuv"));
    uint64_t mask = 0;
    calls = 0;
    CHECK(!xapi_CpuidFeatures(&mask) && calls == 5);
    CHECK(mask == ((1ull << XCPUID_FEAT_AVX) | (1ull << XCPUID_FEAT_SSE2) | (1ull << XCPUID_FEAT_AVX2) |
                   (1ull << XCPUID_FEAT_AVX512VL) | (1ull << XCPUID_FEAT_LZCNT)));
    for (int i = 0; i < XCPUID_FEAT_COUNT; ++i)
    {
        CHECK(xapi_CpuidFeatureName((XCPUIDFeature)i));
        CHECK(xapi_CpuidFeature((XCPUIDFeature)i) == (int64_t)((mask >> i) & 1));
    }
    CHECK(xapi_CpuidFeature(XCPUID_FEAT_COUNT) == -EINVAL);
    CHECK(!xapi_CpuidFeatureName(XCPUID_FEAT_COUNT));
    CHECK(xapi_CpuidLogicalProcessors() == 16 && xapi_CpuidPhysicalCores() == 8);
    uint32_t mhz = 1;
    CHECK(!xapi_CpuidNominalBaseMHz(&mhz) && mhz == 3200 && xapi_GetCpuFrequencyMHz() == 3200);
    CHECK(!xapi_CpuidMaxMHz(&mhz) && mhz == 4600);
    CHECK(!xapi_CpuidTscFrequencyMHz(&mhz) && mhz == 2400 && !unknown);
    table[2].regs.edx = 1u << 15;
    CHECK(xapi_CpuidPhysicalCores() == -EOPNOTSUPP && xapi_CpuidLogicalProcessors() == 16);
    table[2].regs.edx = 0;
    table[9].regs.edx = 2;
    CHECK(xapi_CpuidLogicalProcessors() == -EAGAIN);
    reset();
    add(0, {0x1f, 0, 0, 0}); add(7, {}); add(0x1f, {});
    add(0xb, {1, 2, 256, 1}); add(0xb, {3, 8, 512, 1}, 1); add(0xb, {}, 2);
    CHECK(xapi_CpuidLogicalProcessors() == 8 && xapi_CpuidPhysicalCores() == 4 && !unknown);
    reset();
    add(0, {4, 0x756e6547, 0x6c65746e, 0x49656e69});
    add(1, {0, 8u << 16, 0, 1u << 28}); add(4, {(3u << 26) | 1u, 0, 0, 0});
    CHECK(xapi_CpuidLogicalProcessors() == 8 && xapi_CpuidPhysicalCores() == 4 && !unknown);
    reset();
    add(0, {0xd, 0x68747541, 0x444d4163, 0x69746e65});
    add(7, {}); add(0xb, {}); add(1, {0x800f00, 16u << 16, 0, 1u << 28});
    add(0x80000000, {0x80000022, 0, 0, 0}); add(0x80000001, {0, 0, 1u << 22, 0});
    add(0x80000008, {0, 0, 15, 0}); add(0x8000001e, {0, 1u << 8, 0, 0});
    CHECK(xapi_CpuidLogicalProcessors() == 16 && xapi_CpuidPhysicalCores() == 8);
    CHECK(xapi_CpuidTscFrequencyMHz(&mhz) == -EOPNOTSUPP && mhz == 2400);
    CHECK(xapi_CpuidNominalBaseMHz(&mhz) == -EOPNOTSUPP && xapi_GetCpuFrequencyMHz() == 0 && !unknown);
    reset();
    add(0, {0x16, 0, 0, 0}); add(0x15, {0, 2, 24000000, 0}); add(0x16, {});
    CHECK(xapi_CpuidTscFrequencyMHz(&mhz) == -EOPNOTSUPP);
    table[1].regs = {1, 120, 0, 0};
    CHECK(xapi_CpuidTscFrequencyMHz(&mhz) == -EOPNOTSUPP);
    CHECK(xapi_CpuidMaxMHz(&mhz) == -EOPNOTSUPP && !unknown);
    reset();
    add(0, {}); add(0x80000000, {});
    CHECK(!xapi_CpuidFeatures(&mask) && !mask && !unknown);
    CHECK(xapi_CpuidBrand(brand) == -EOPNOTSUPP && !brand[0]);
    // Exercise real CPUID in a native process or QEMU user mode.
    native = true;
    CHECK(!xapi_Cpuid(0, 0, &r) && r.eax >= 1);
    CHECK(!xapi_CpuidVendor(vendor) && vendor[0] && !vendor[12]);
    CHECK(!xapi_CpuidFeatures(&mask) && (mask & (1ull << XCPUID_FEAT_SSE2)));
    return 0;
}

extern "C" int test_entry() { return check(); }
asm(".global _start\n_start:\ncall test_entry\nmov %eax, %edi\nmov $60, %eax\nsyscall\n");
