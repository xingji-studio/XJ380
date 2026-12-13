#include "include/xcpuid.h"
#include "include/libsys.h"
#include "include/xposix/errno.h"

extern "C" int64_t xapi_Cpuid(uint32_t leaf, uint32_t subleaf, XCPUIDRegs *out)
{
    if (!out) return -EINVAL;
    return (int64_t)enter_syscall(XAPI_CPUID, leaf, subleaf, (uint64_t)out, 0, 0, 0);
}

extern "C" int64_t xapi_CpuidMaxLeaf(int extended, uint32_t *out)
{
    if (!out) return -EINVAL;
    XCPUIDRegs regs = {};
    int64_t result = xapi_Cpuid(extended ? 0x80000000u : 0u, 0, &regs);
    if (result) return result;
    // On some CPUs out-of-range leaf requests alias the last basic leaf.
    *out = extended && regs.eax < 0x80000000u ? 0u : regs.eax;
    return 0;
}

extern "C" int64_t xapi_CpuidVendor(char vendor[13])
{
    if (!vendor) return -EINVAL;
    XCPUIDRegs regs = {};
    int64_t result = xapi_Cpuid(0, 0, &regs);
    if (result) return result;
    uint32_t parts[3] = {regs.ebx, regs.edx, regs.ecx};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 4; ++j) vendor[i * 4 + j] = (char)((parts[i] >> (j * 8)) & 0xffu);
    vendor[12] = '\0';
    return 0;
}

extern "C" int64_t xapi_CpuidBrand(char brand[49])
{
    if (!brand) return -EINVAL;
    uint32_t max_extended = 0;
    int64_t result = xapi_CpuidMaxLeaf(1, &max_extended);
    if (result) return result;
    for (int i = 0; i < 49; ++i) brand[i] = '\0';
    if (max_extended < 0x80000004u) return -EOPNOTSUPP;
    for (uint32_t leaf = 0x80000002u; leaf <= 0x80000004u; ++leaf)
    {
        XCPUIDRegs regs = {};
        result = xapi_Cpuid(leaf, 0, &regs);
        if (result) return result;
        uint32_t parts[4] = {regs.eax, regs.ebx, regs.ecx, regs.edx};
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                brand[(leaf - 0x80000002u) * 16 + i * 4 + j] = (char)((parts[i] >> (j * 8)) & 0xffu);
    }
    brand[48] = '\0';
    return 0;
}

namespace
{
// Read only advertised leaves. Raw xapi_Cpuid itself never filters results.
int64_t checked_leaf(uint32_t leaf, XCPUIDRegs *regs)
{
    uint32_t limit;
    int64_t status = xapi_CpuidMaxLeaf(leaf >= 0x80000000u, &limit);
    if (status) return status;
    return limit >= leaf ? xapi_Cpuid(leaf, 0, regs) : -EOPNOTSUPP;
}

enum Word { Leaf1C, Leaf1D, Leaf7B, Ext1C, WordCount };
struct FeatureBit
{
    XCPUIDFeature id;
    const char *name;
    Word word;
    unsigned bit;
};

// These are reported CPUID bits. In particular, AVX hardware support is
// distinct from OSXSAVE and the OS's enabled XCR0 state.
constexpr FeatureBit features[] = {
    {XCPUID_FEAT_MMX,      "MMX",       Leaf1D, 23},
    {XCPUID_FEAT_SSE,      "SSE",       Leaf1D, 25},
    {XCPUID_FEAT_SSE2,     "SSE2",      Leaf1D, 26},
    {XCPUID_FEAT_SSE3,     "SSE3",      Leaf1C,  0},
    {XCPUID_FEAT_SSSE3,    "SSSE3",     Leaf1C,  9},
    {XCPUID_FEAT_SSE41,    "SSE4.1",    Leaf1C, 19},
    {XCPUID_FEAT_SSE42,    "SSE4.2",    Leaf1C, 20},
    {XCPUID_FEAT_AVX,      "AVX",       Leaf1C, 28},
    {XCPUID_FEAT_AVX2,     "AVX2",      Leaf7B,  5},
    {XCPUID_FEAT_FMA,      "FMA",       Leaf1C, 12},
    {XCPUID_FEAT_F16C,     "F16C",      Leaf1C, 29},
    {XCPUID_FEAT_AES,      "AES",       Leaf1C, 25},
    {XCPUID_FEAT_PCLMULQDQ,"PCLMULQDQ", Leaf1C,  1},
    {XCPUID_FEAT_SHA,      "SHA",       Leaf7B, 29},
    {XCPUID_FEAT_MOVBE,    "MOVBE",     Leaf1C, 22},
    {XCPUID_FEAT_POPCNT,   "POPCNT",    Leaf1C, 23},
    {XCPUID_FEAT_BMI1,     "BMI1",      Leaf7B,  3},
    {XCPUID_FEAT_BMI2,     "BMI2",      Leaf7B,  8},
    {XCPUID_FEAT_LZCNT,    "LZCNT",     Ext1C,   5},
    {XCPUID_FEAT_SSE4A,    "SSE4A",     Ext1C,   6},
    {XCPUID_FEAT_AVX512F,  "AVX512F",   Leaf7B, 16},
    {XCPUID_FEAT_AVX512BW, "AVX512BW",  Leaf7B, 30},
    {XCPUID_FEAT_AVX512DQ, "AVX512DQ",  Leaf7B, 17},
    {XCPUID_FEAT_AVX512VL, "AVX512VL",  Leaf7B, 31},
    {XCPUID_FEAT_VMX,      "VMX",       Leaf1C,  5},
    {XCPUID_FEAT_SVM,      "SVM",       Ext1C,   2},
    {XCPUID_FEAT_XSAVE,    "XSAVE",     Leaf1C, 26},
    {XCPUID_FEAT_OSXSAVE,  "OSXSAVE",   Leaf1C, 27},
    {XCPUID_FEAT_RDRAND,   "RDRAND",    Leaf1C, 30},
    {XCPUID_FEAT_RDSEED,   "RDSEED",    Leaf7B, 18},
    {XCPUID_FEAT_ADX,      "ADX",       Leaf7B, 19},
    {XCPUID_FEAT_CLFLUSHOPT,"CLFLUSHOPT",Leaf7B,23},
    {XCPUID_FEAT_CLWB,     "CLWB",      Leaf7B, 24},
    {XCPUID_FEAT_FSGSBASE, "FSGSBASE",  Leaf7B,  0},
    {XCPUID_FEAT_TSC,      "TSC",       Leaf1D,  4},
    {XCPUID_FEAT_APIC,     "APIC",      Leaf1D,  9},
    {XCPUID_FEAT_HYPERVISOR,"Hypervisor",Leaf1C,31},
};
static_assert(sizeof(features) / sizeof(features[0]) == XCPUID_FEAT_COUNT && XCPUID_FEAT_COUNT <= 64,
              "update the CPUID feature mask");

int64_t read_feature_words(uint32_t *words, unsigned requested)
{
    XCPUIDRegs r = {};
    uint32_t limit;
    if (requested & ((1u << Leaf1C) | (1u << Leaf1D) | (1u << Leaf7B)))
    {
        int64_t status = xapi_CpuidMaxLeaf(0, &limit);
        if (status) return status;
        if (limit >= 1 && (requested & ((1u << Leaf1C) | (1u << Leaf1D))))
        {
            status = xapi_Cpuid(1, 0, &r);
            if (status) return status;
            words[Leaf1C] = r.ecx;
            words[Leaf1D] = r.edx;
        }
        if (limit >= 7 && (requested & (1u << Leaf7B)))
        {
            status = xapi_Cpuid(7, 0, &r);
            if (status) return status;
            words[Leaf7B] = r.ebx;
        }
    }
    if (requested & (1u << Ext1C))
    {
        int64_t status = xapi_CpuidMaxLeaf(1, &limit);
        if (status) return status;
        if (limit >= 0x80000001u)
        {
            status = xapi_Cpuid(0x80000001u, 0, &r);
            if (status) return status;
            words[Ext1C] = r.ecx;
        }
    }
    return 0;
}
} // namespace

static int64_t cpuid_feature_bit(XCPUIDFeature feature, int *supported)
{
    if (!supported || (unsigned)feature >= XCPUID_FEAT_COUNT) return -EINVAL;
    const FeatureBit &bit = features[feature];
    uint32_t words[WordCount] = {};
    int64_t status = read_feature_words(words, 1u << bit.word);
    if (status) return status;
    *supported = (words[bit.word] >> bit.bit) & 1u;
    return 0;
}

extern "C" int64_t xapi_CpuidFeature(XCPUIDFeature feature)
{
    int supported = 0;
    int64_t status = cpuid_feature_bit(feature, &supported);
    return status ? status : supported;
}

extern "C" int64_t xapi_CpuidFeatures(uint64_t *out_mask)
{
    if (!out_mask) return -EINVAL;
    uint32_t words[WordCount] = {};
    int64_t status = read_feature_words(words, (1u << WordCount) - 1);
    if (status) return status;
    uint64_t mask = 0;
    for (const FeatureBit &bit : features)
        if (words[bit.word] & (1u << bit.bit)) mask |= 1ull << bit.id;
    *out_mask = mask;
    return 0;
}

extern "C" const char *xapi_CpuidFeatureName(XCPUIDFeature feature)
{
    return (unsigned)feature < XCPUID_FEAT_COUNT ? features[feature].name : nullptr;
}

namespace
{
struct Topology
{
    uint32_t logical, smt;
};

// The last valid level spans the package, including die/module levels on 1Fh.
int64_t topology_leaf(uint32_t leaf, Topology &out)
{
    uint32_t apic = 0;
    bool core_level = false;
    Topology t = {};
    for (uint32_t level = 0; level < 32; ++level)
    {
        XCPUIDRegs r;
        int64_t status = xapi_Cpuid(leaf, level, &r);
        if (status) return status;
        uint32_t type = (r.ecx >> 8) & 0xffu, count = r.ebx & 0xffffu;
        if (!type || !count)
        {
            if (core_level && t.logical) out = t;
            return 0;
        }
        if (level && apic != r.edx) return -EAGAIN; // migrated during enumeration
        apic = r.edx;
        if (count < t.logical) return -EOPNOTSUPP;
        if (type == 1) t.smt = count;
        if (type == 2) core_level = true;
        t.logical = count;
    }
    return -EOPNOTSUPP;
}

int64_t package_count(bool physical)
{
    XCPUIDRegs root, r;
    int64_t status = xapi_Cpuid(0, 0, &root);
    if (status) return status;
    const bool amd = root.ebx == 0x68747541u && root.edx == 0x69746e65u && root.ecx == 0x444d4163u;
    const bool intel = root.ebx == 0x756e6547u && root.edx == 0x49656e69u && root.ecx == 0x6c65746eu;
    if (physical && root.eax >= 7)
    {
        status = xapi_Cpuid(7, 0, &r);
        if (status) return status;
        // Hybrid packages can mix SMT and non-SMT cores. A single logical
        // processor's CPUID is insufficient for a physical inventory.
        if (r.edx & (1u << 15)) return -EOPNOTSUPP;
    }
    Topology t = {};
    if (root.eax >= 0x1fu)
    {
        status = topology_leaf(0x1fu, t);
        if (status) return status;
    }
    if (!t.logical && root.eax >= 0xbu)
    {
        status = topology_leaf(0xbu, t);
        if (status) return status;
    }
    if (t.logical && !physical) return t.logical;
    if (t.logical && t.smt)
    {
        if (t.logical % t.smt) return -EOPNOTSUPP;
        return t.logical / t.smt;
    }
    if (root.eax < 1) return -EOPNOTSUPP;
    XCPUIDRegs leaf1;
    status = xapi_Cpuid(1, 0, &leaf1);
    if (status) return status;
    if (amd)
    {
        uint32_t limit;
        status = xapi_CpuidMaxLeaf(1, &limit);
        if (status) return status;
        if (limit >= 0x80000008u)
        {
            status = xapi_Cpuid(0x80000008u, 0, &r);
            if (status) return status;
            uint32_t threads = (r.ecx & 0xffu) + 1;
            if (!physical) return threads;
            uint32_t family = (leaf1.eax >> 8) & 15u;
            if (family == 15) family += (leaf1.eax >> 20) & 0xffu;
            if (family < 0x17u) return threads; // Pre-Zen NC counts cores.
            if (limit < 0x8000001eu) return -EOPNOTSUPP;
            status = xapi_Cpuid(0x80000001u, 0, &r);
            if (status) return status;
            if (!(r.ecx & (1u << 22))) return -EOPNOTSUPP;
            status = xapi_Cpuid(0x8000001eu, 0, &r);
            if (status) return status;
            uint32_t smt = ((r.ebx >> 8) & 0xffu) + 1;
            if (threads % smt) return -EOPNOTSUPP;
            return threads / smt;
        }
    }
    // Legacy leaves report addressable counts, not OS-online CPUs.
    if (!(leaf1.edx & (1u << 28))) return 1;
    uint32_t logical = (leaf1.ebx >> 16) & 0xffu;
    if (!physical && logical) return logical;
    if (physical && intel && root.eax >= 4)
    {
        status = xapi_Cpuid(4, 0, &r);
        if (status) return status;
        if (r.eax & 31u) return ((r.eax >> 26) & 63u) + 1;
    }
    return -EOPNOTSUPP;
}

int64_t frequency16(bool maximum, uint32_t *out)
{
    if (!out) return -EINVAL;
    XCPUIDRegs r;
    int64_t status = checked_leaf(0x16u, &r);
    if (status) return status;
    uint32_t mhz = (maximum ? r.ebx : r.eax) & 0xffffu;
    if (!mhz) return -EOPNOTSUPP;
    *out = mhz;
    return 0;
}
} // namespace

extern "C" int64_t xapi_CpuidLogicalProcessors(void) { return package_count(false); }
extern "C" int64_t xapi_CpuidPhysicalCores(void) { return package_count(true); }

extern "C" int64_t xapi_CpuidTscFrequencyMHz(uint32_t *out_mhz)
{
    if (!out_mhz) return -EINVAL;
    XCPUIDRegs r;
    int64_t status = checked_leaf(0x15u, &r);
    if (status) return status;
    if (!r.eax || !r.ebx || !r.ecx) return -EOPNOTSUPP;
    // Hz = crystal Hz * numerator / denominator. Round only after division.
    uint64_t hz = (uint64_t)r.ecx * r.ebx / r.eax;
    uint64_t mhz = (hz + 500000ull) / 1000000ull;
    if (!mhz || mhz > 0xffffffffull) return -ERANGE;
    *out_mhz = (uint32_t)mhz;
    return 0;
}

extern "C" int64_t xapi_CpuidNominalBaseMHz(uint32_t *out_mhz) { return frequency16(false, out_mhz); }
extern "C" int64_t xapi_CpuidMaxMHz(uint32_t *out_mhz) { return frequency16(true, out_mhz); }
