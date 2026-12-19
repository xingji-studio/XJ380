# SPDX-License-Identifier: Apache-2.0
"""Execute the production common entry with only privileged transitions mocked.

This is a host check of nested stack ownership, C call alignment and full legacy
FPU preservation. Native QEMU probes must additionally cover the actual #PF,
syscall and timer transitions.
"""
import platform
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

struct alignas(64) Context { unsigned char bytes[832]; };
extern "C" { unsigned fpu_xsave_mask = 0; }
extern "C" void save_fpu_context(Context *);
extern "C" void restore_fpu_context(const Context *);
extern "C" void host_invoke(const Context *, Context *, void (*)(void *, uint64_t));
extern "C" void host_sse_clobber(void *, uint64_t);
static Context inner_before, inner_after;

static Context pattern(unsigned char seed)
{
    Context saved = {}, result = {};
    uint32_t mxcsr = 0x3f80; // Valid non-default rounding control.
    asm volatile("fxsave64 %0\n\tfninit\n\tfld1\n\tfldpi\n\tfldln2\n\t"
                 "ldmxcsr %2\n\tfxsave64 %1\n\tfxrstor64 %0"
                 : "+m"(saved), "+m"(result) : "m"(mxcsr) : "memory");
    for (unsigned i = 160; i < 416; ++i) result.bytes[i] = seed + i * 7;
    if (fpu_xsave_mask)
        *reinterpret_cast<uint64_t *>(result.bytes + 512) = fpu_xsave_mask;
    for (unsigned i = 576; i < 832; ++i) result.bytes[i] = seed + i * 11;
    return result;
}

static void check(const Context &before, const Context &after)
{
    assert(memcmp(before.bytes, after.bytes, 5) == 0); // x87 control/status/tag.
    assert(memcmp(before.bytes + 24, after.bytes + 24, 4) == 0); // MXCSR.
    for (unsigned i = 0; i < 8; ++i)
        assert(memcmp(before.bytes + 32 + i * 16, after.bytes + 32 + i * 16, 10) == 0);
    assert(memcmp(before.bytes + 160, after.bytes + 160, 256) == 0); // XMM0-15.
    if (fpu_xsave_mask & 4) assert(memcmp(before.bytes + 576, after.bytes + 576, 256) == 0);
}

extern "C" void nested_handler(void *, uint64_t)
{
    host_invoke(&inner_before, &inner_after, host_sse_clobber);
    check(inner_before, inner_after);
    host_sse_clobber(nullptr, 0);
}

int main(int argc, char **)
{
    if (argc == 2) fpu_xsave_mask = 3;
    if (argc == 3) fpu_xsave_mask = 7;
    Context before = pattern(0x31), after = {};
    inner_before = pattern(0x79);
    for (unsigned i = 0; i < 100; ++i)
    {
        host_invoke(&before, &after, host_sse_clobber);
        check(before, after);
        host_invoke(&before, &after, nested_handler);
        check(before, after);
    }
    puts("Production exception entry preserves XMM0-15/x87/MXCSR across nested C handlers");
}
"""

DRIVER = r"""
.text
.global host_entry
host_entry:
    // A synthetic long-mode CPU frame, followed by the stub's error/function.
    subq $40, %rsp
    pushq $0
    pushq %rdi
    jmp Err_Code

.global host_invoke
host_invoke:
    pushq %rbp
    movq %rsp, %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    movq %rdx, %r14
    subq $832, %rsp
    andq $-64, %rsp
    movq %rsp, %rdi
    call save_fpu_context
    movq %r12, %rdi
    call restore_fpu_context
    movq %r14, %rdi
    call host_entry
    movq %r13, %rdi
    call save_fpu_context
    movq %rsp, %rdi
    call restore_fpu_context
    leaq -32(%rbp), %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    retq

.global host_sse_clobber
host_sse_clobber:
    movq %rsp, %rax
    andq $15, %rax
    cmpq $8, %rax
    jne bad_alignment
    testl $4, fpu_xsave_mask(%rip)
    jz 2f
    vzeroall
2:  fninit
    ldmxcsr clean_mxcsr(%rip)
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
        pxor %xmm\n, %xmm\n
    .endr
    retq
bad_alignment:
    ud2
.section .rodata
.align 4
clean_mxcsr:
    .long 0x1f80
.section .note.GNU-stack,"",@progbits
"""


@unittest.skipUnless(platform.machine() in ("x86_64", "AMD64"), "x86_64 entry assembly")
class FpuEntryTests(unittest.TestCase):
    def test_nested_common_entry_preserves_live_fpu_state(self):
        source = (ROOT / "OpenXJ380/kernel/intr/handler.S").read_text()
        common = source[:source.index("// 0 #DE")]
        common = common.replace('#include "handler.h"',
                                '#include "' + str(ROOT / "OpenXJ380/kernel/intr/handler.h") + '"')
        common = common.replace('../../include/cpu/fpu_layout.h',
                                str(ROOT / 'OpenXJ380/include/cpu/fpu_layout.h'))
        common = common.replace('../../include/apic/irq.h',
                                str(ROOT / 'OpenXJ380/include/apic/irq.h'))
        # Keep the save/call/restore body intact; only emulate privilege changes
        # and consume the synthetic hardware frame in place of IRET.
        common = re.sub(r"(?m)^\s*cli\s*$", "    nop", common)
        common = re.sub(r"(?m)^\s*movq\s+%(?:rax|rdi),\s*%(?:ds|es)\s*$", "    nop", common)
        common = common.replace("    iretq", "    addq $40, %rsp\n    retq")
        with tempfile.TemporaryDirectory(prefix="xj380-fpu-entry-") as directory:
            work = Path(directory)
            (work / "entry.S").write_text(common + DRIVER)
            (work / "harness.cpp").write_text(HARNESS)
            binary = work / "entry"
            compile_with_ninja(work, ["clang++", "-std=c++17", "-O2", "-g", "-mno-red-zone",
                            "-Wall", "-Wextra", "-Werror", "-iquote", str(ROOT / "OpenXJ380/kernel/intr"),
                            str(work / "harness.cpp"),
                            str(work / "entry.S"), str(ROOT / "OpenXJ380/kernel/cpu/fpu_state.S"), "-o", str(binary)])
            subprocess.run([str(binary)], check=True, timeout=15)
            flags = Path('/proc/cpuinfo').read_text()
            if 'xsave' in flags: subprocess.run([str(binary), 'xsave'], check=True, timeout=15)
            if ' avx ' in flags: subprocess.run([str(binary), 'xsave', 'avx'], check=True, timeout=15)


if __name__ == "__main__":
    unittest.main()
