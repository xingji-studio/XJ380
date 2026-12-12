// SPDX-License-Identifier: Apache-2.0
// Raw Linux ELF: no libc/compiler SIMD between the register load and checks.
.text
.global _start
_start:
    movl $1, %eax
    cpuid
    andl $0x1c000000, %ecx       // XSAVE, OSXSAVE, AVX.
    cmpl $0x1c000000, %ecx
    jne unavailable
    xorl %ecx, %ecx
    xgetbv
    andl $7, %eax
    cmpl $7, %eax
    jne failure

    // Detect state leakage into a new executable before setting a pattern.
    .set regindex, 0
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
        vmovdqu %ymm\n, observed + regindex * 32(%rip)
        .set regindex, regindex + 1
    .endr
    leaq observed(%rip), %rsi
    movl $64, %ecx
1:  lodsq
    testq %rax, %rax
    jne failure
    loop 1b

    movl $13, %eax              // rt_sigaction(SIGSEGV, ...)
    movl $11, %edi
    leaq action(%rip), %rsi
    xorl %edx, %edx
    movl $8, %r10d
    syscall
    testq %rax, %rax
    jne failure
    movl $2, stage(%rip)
    call load_state
    movl $39, %eax
    std                         // Entry's string stores must clear user DF.
    syscall
    cld
    call check_state

    movl $3, stage(%rip)
    movl $12, %eax              // New lazy brk page: real #PF while YMM live.
    xorl %edi, %edi
    syscall
    addq $4095, %rax
    andq $-4096, %rax
    movq %rax, %r14
    leaq 65536(%rax), %rdi
    movq %rdi, %r13
    movl $12, %eax
    syscall
    cmpq %r13, %rax
    jne failure
    movl $16, %r12d
2:  movq $1, (%r14)
    call check_state
    addq $4096, %r14
    decl %r12d
    jnz 2b

    movl $4, stage(%rip)
    movl $100, %r12d
3:  movl $35, %eax              // nanosleep: blocking scheduler handoff.
    leaq delay(%rip), %rdi
    xorl %esi, %esi
    syscall
    testq %rax, %rax
    jne failure
    call check_state
    decl %r12d
    jnz 3b

    movl $5, stage(%rip)
    movl $20000000, %ecx        // Timer IRQ preemption of live user YMM.
4:  decl %ecx
    jnz 4b
    call check_state

    movl $6, stage(%rip)
    xorl %eax, %eax
fault_instruction:
    movq (%rax), %rax
resume_instruction:
    call check_state
    cmpl $1, handled(%rip)
    jne failure

    movl $7, stage(%rip)
    movl $57, %eax              // fork inherits the live syscall entry image.
    syscall
    testq %rax, %rax
    js failure
    jz fork_child
    movq %rax, %r14
    call check_state
    movq %r14, %rdi
    leaq status(%rip), %rsi
    xorl %edx, %edx
    xorl %r10d, %r10d
    movl $61, %eax
    syscall
    cmpq %r14, %rax
    jne failure
    cmpl $0, status(%rip)
    jne failure
    call check_state

    movl $8, stage(%rip)
    movl $56, %eax              // CLONE_VM|FS|FILES|SIGHAND|THREAD.
    movl $0x10f00, %edi
    leaq child_stack_end(%rip), %rsi
    xorl %edx, %edx
    xorl %r10d, %r10d
    xorl %r8d, %r8d
    syscall
    testq %rax, %rax
    js failure
    jz thread_child
    movl $2000, %r12d
5:  call check_state
    cmpl $1, child_done(%rip)
    je success
    movl $35, %eax
    leaq delay(%rip), %rdi
    xorl %esi, %esi
    syscall
    decl %r12d
    jnz 5b
    jmp failure

fork_child:
    call check_state
    vzeroall
    xorl %edi, %edi
    movl $60, %eax
    syscall
    ud2

thread_child:
    call check_state
    vzeroall                    // Parent must retain its distinct YMM state.
    movl $1, child_done(%rip)
    xorl %edi, %edi
    movl $60, %eax
    syscall
    ud2

load_state:
    fninit
    fld1
    fldcw control(%rip)
    ldmxcsr mxcsr(%rip)
    .set regindex, 0
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
        vmovdqu pattern + regindex * 32(%rip), %ymm\n
        .set regindex, regindex + 1
    .endr
    ret

check_state:
    .set regindex, 0
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
        vmovdqu %ymm\n, observed + regindex * 32(%rip)
        .set regindex, regindex + 1
    .endr
    leaq observed(%rip), %rdi
    leaq pattern(%rip), %rsi
    movl $64, %ecx
    repe cmpsq
    jne failure
    fnstcw observed_control(%rip)
    cmpw $0x077f, observed_control(%rip)
    jne failure
    stmxcsr observed_mxcsr(%rip)
    cmpl $0x3f80, observed_mxcsr(%rip)
    jne failure
    ret

signal_handler:
    movq 224(%rdx), %rax        // ucontext mcontext.fpregs.
    cmpq $0, %rax
    je failure
    cmpl $0x46505853, 464(%rax)
    jne failure
    movl 468(%rax), %ecx
    cmpl $836, %ecx
    jb failure
    cmpl $0x46505845, -4(%rax,%rcx)
    jne failure
    testb $4, 512(%rax)
    jz failure
    // Verify a high YMM register in the actual Linux signal extension.
    movq pattern + 15 * 32 + 16(%rip), %rcx
    cmpq %rcx, 576 + 15 * 16(%rax)
    jne failure
    leaq resume_instruction(%rip), %rax
    movq %rax, 168(%rdx)
    vzeroall
    fninit
    ldmxcsr clean_mxcsr(%rip)
    movl $1, handled(%rip)
    ret
signal_restorer:
    movl $15, %eax
    syscall
    ud2

success:
    leaq success_text(%rip), %rsi
    movl $success_size, %edx
    xorl %r12d, %r12d
    jmp report
unavailable:
    leaq unavailable_text(%rip), %rsi
    movl $unavailable_size, %edx
    xorl %r12d, %r12d
    jmp report
failure:
    cld
    movl stage(%rip), %eax
    addb $'0', %al
    movb %al, failure_stage(%rip)
    leaq failure_text(%rip), %rsi
    movl $failure_size, %edx
    movl $1, %r12d
report:
    movl $1, %eax
    movl $1, %edi
    syscall
    movl %r12d, %edi
    movl $231, %eax             // exit_group also terminates a failed child.
    syscall
    ud2

.section .rodata
.balign 8
action: .quad signal_handler, 0x04000004, signal_restorer, 0
delay: .quad 0, 1000000
control: .word 0x077f
.balign 4
mxcsr: .long 0x3f80
clean_mxcsr: .long 0x1f80
.balign 32
pattern:
    .set p, 0
    .rept 64
        .quad 0x123456789abcdef0 + p * 0x0101010101010101
        .set p, p + 1
    .endr
success_text: .ascii "{\"result\":\"PASS\",\"registers\":\"YMM0-15/x87/MXCSR\",\"cases\":[\"clean_exec\",\"syscall_DF\",\"page_fault\",\"sleep\",\"timer\",\"signal\",\"fork\",\"clone\"]}\n"
.set success_size, . - success_text
unavailable_text: .ascii "{\"result\":\"SKIP\",\"reason\":\"AVX unavailable\"}\n"
.set unavailable_size, . - unavailable_text
.data
stage: .long 1
failure_text: .ascii "{\"result\":\"FAIL\",\"stage\":\""
failure_stage: .ascii "0\"}\n"
.set failure_size, . - failure_text
.bss
.balign 64
observed: .skip 512
observed_control: .skip 2
.balign 4
observed_mxcsr: .skip 4
handled: .skip 4
status: .skip 4
child_done: .skip 4
.balign 16
child_stack: .skip 65536
child_stack_end:
.section .note.GNU-stack,"",@progbits
