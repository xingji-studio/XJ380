#pragma once

#ifndef XJ380_CPUID_ABI_H
#define XJ380_CPUID_ABI_H

#include <stdint.h>

#define XAPI_CPUID             7522
#define XAPI_GET_CPU_FREQUENCY 7523
#define XCPUID_ABI_VERSION     1u
// Input widths, not a claim that all leaves are defined by the processor.
#define XCPUID_MAX_LEAF        0xffffffffu
#define XCPUID_MAX_SUBLEAF     0xffffffffu

typedef struct
{
    uint32_t eax, ebx, ecx, edx;
} XCPUIDRegs;

#ifdef __cplusplus
static_assert(sizeof(XCPUIDRegs) == 16, "CPUID register ABI");
#endif

typedef enum
{
    XCPUID_FEAT_MMX = 0,
    XCPUID_FEAT_SSE,
    XCPUID_FEAT_SSE2,
    XCPUID_FEAT_SSE3,
    XCPUID_FEAT_SSSE3,
    XCPUID_FEAT_SSE41,
    XCPUID_FEAT_SSE42,
    XCPUID_FEAT_AVX,
    XCPUID_FEAT_AVX2,
    XCPUID_FEAT_FMA,
    XCPUID_FEAT_F16C,
    XCPUID_FEAT_AES,
    XCPUID_FEAT_PCLMULQDQ,
    XCPUID_FEAT_SHA,
    XCPUID_FEAT_MOVBE,
    XCPUID_FEAT_POPCNT,
    XCPUID_FEAT_BMI1,
    XCPUID_FEAT_BMI2,
    XCPUID_FEAT_LZCNT,
    XCPUID_FEAT_SSE4A,
    XCPUID_FEAT_AVX512F,
    XCPUID_FEAT_AVX512BW,
    XCPUID_FEAT_AVX512DQ,
    XCPUID_FEAT_AVX512VL,
    XCPUID_FEAT_VMX,
    XCPUID_FEAT_SVM,
    XCPUID_FEAT_XSAVE,
    XCPUID_FEAT_OSXSAVE,
    XCPUID_FEAT_RDRAND,
    XCPUID_FEAT_RDSEED,
    XCPUID_FEAT_ADX,
    XCPUID_FEAT_CLFLUSHOPT,
    XCPUID_FEAT_CLWB,
    XCPUID_FEAT_FSGSBASE,
    XCPUID_FEAT_TSC,
    XCPUID_FEAT_APIC,
    XCPUID_FEAT_SVM_HYPERVISOR,
    XCPUID_FEAT_COUNT
} XCPUIDFeature;

// Keep the original enumerator for source and binary compatibility.
#define XCPUID_FEAT_HYPERVISOR XCPUID_FEAT_SVM_HYPERVISOR

#ifdef __cplusplus
extern "C" {
#endif
// Raw instruction: all 32-bit leaf/subleaf values are accepted. An undefined
// leaf can alias another leaf; use MaxLeaf before interpreting the result.
int64_t xapi_Cpuid(uint32_t leaf, uint32_t subleaf, XCPUIDRegs *out);
int64_t xapi_CpuidMaxLeaf(int extended, uint32_t *out);
int64_t xapi_CpuidVendor(char vendor[13]);
int64_t xapi_CpuidBrand(char brand[49]);
// CPUID flags, not permission to execute AVX/etc. Feature returns 1/0 or a
// negative errno. Features returns a mask indexed by XCPUIDFeature.
int64_t xapi_CpuidFeature(XCPUIDFeature feature);
int64_t xapi_CpuidFeatures(uint64_t *out_mask);
const char *xapi_CpuidFeatureName(XCPUIDFeature feature);
// Per-package CPUID estimates, not the OS online count. Negative if unknown.
int64_t xapi_CpuidLogicalProcessors(void);
int64_t xapi_CpuidPhysicalCores(void);
// Status + MHz. No instantaneous frequency is implied by any of these.
int64_t xapi_CpuidTscFrequencyMHz(uint32_t *out_mhz);
int64_t xapi_CpuidNominalBaseMHz(uint32_t *out_mhz);
int64_t xapi_CpuidMaxMHz(uint32_t *out_mhz);
// Convenience wrapper: returns nominal MHz directly, or zero if unknown.
uint64_t xapi_GetCpuFrequencyMHz(void);
#ifdef __cplusplus
}
#endif

#endif // XJ380_CPUID_ABI_H

#ifdef __cplusplus
uint64_t do_xapi_GetCpuFrequencyMHz();
#endif
