default abs
; Stage two is entirely below 64 KiB. Keep the AP trampoline (0x10000)
; free. EDD transfers use a 64 KiB-aligned bounce buffer at 0x20000.
bits 16
section .entry progbits alloc exec nowrite align=16
global start, bios_read, enter_kernel
extern loader_main
start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7000
    mov [drive], dl
    cld
    sti
    int 0x12
    cmp ax, 512
    jb bad
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb bad
    mov eax, 0x80000001
    cpuid
    bt edx, 29
    jnc bad
    mov ax, 0x2401
    int 0x15
    in al, 0x92
    or al, 2
    and al, 0xfe
    out 0x92, al

    ; Save up to 128 E820 descriptors including the ACPI valid bit.
    xor ebx, ebx
    mov di, 0x1000
.next:
    mov eax, 0xe820
    mov ecx, 24
    mov edx, 0x534d4150
    mov dword [di+20], 1
    int 0x15
    jc .endmap
    cmp eax, 0x534d4150
    jne bad
    cmp ecx, 20
    jb bad
    cmp ecx, 24
    jb .save
    test byte [di+20], 1
    jz .more
.save:
    add di, 24
.more:
    test ebx, ebx
    jz .endmap
    cmp di, 0x1c00
    jb .next
    jmp bad
.endmap:
    mov [0x1c00], di
    ; Choose a linear, direct-colour 32 bpp mode. Copy the list before
    ; querying modes because firmware may return a pointer into its buffer.
    mov di, 0x2000
    mov dword [di], 'VBE2'
    mov ax, 0x4f00
    int 0x10
    cmp ax, 0x4f
    jne bad
    lds si, [0x200e]
    mov di, 0x2400
    mov cx, 256
.copy:
    lodsw
    stosw
    cmp ax, 0xffff
    loopne .copy
    xor ax, ax
    mov ds, ax
    mov word [0x2600], 0xffff
    mov bp, modes
.try:
    mov si, 0x2400
.query:
    lodsw
    cmp ax, 0xffff
    je .smaller
    mov cx, ax
    mov di, 0x2200
    push bp
    push si
    push cx
    mov ax, 0x4f01
    int 0x10
    pop cx
    pop si
    pop bp
    cmp ax, 0x4f
    jne .query
    mov ax, [0x2200]
    and ax, 0x91
    cmp ax, 0x91
    jne .query
    cmp byte [0x2219], 32
    jne .query
    cmp byte [0x221b], 6
    jne .query
    mov eax, [bp]
    cmp eax, [0x2212]
    jne .query
    mov bx, cx
    or bx, 0x4000
    mov ax, 0x4f02
    int 0x10
    cmp ax, 0x4f
    je prepare
    jmp bad
.smaller:
    add bp, 4
    cmp word [bp], 0
    jne .try
bad:
    mov si, error
.loop:
    lodsb
    test al, al
    jz .halt
    mov ah, 14
    mov bx, 7
    int 0x10
    jmp .loop
.halt:
    cli
    hlt
    jmp .halt
modes: dw 1280, 720, 1024, 768, 800, 600, 0
error: db 'XJ380 needs x86-64, E820 and 32-bit linear VBE', 0

prepare:
    cli
    cld
    ; CR3 and the initial supervisor-only identity/HHDM mappings.
    mov ax, 0x3000
    mov es, ax
    xor di, di
    xor eax, eax
    mov cx, 0x2000
    rep stosd
    mov dword [es:0], 0x31003
    mov dword [es:256*8], 0x31003
    mov dword [es:511*8], 0x32003
    mov dword [es:0x2000+510*8], 0x33003
    mov di, 0x3000
    mov eax, 0x200083
    mov cx, 32
.kernel:
    stosd
    add di, 4
    add eax, 0x200000
    loop .kernel
    ; Initially map 4 GiB. C extends this to cover usable high RAM.
    mov di, 0x1000
    mov eax, 0x34003
    mov cx, 4
.pdp:
    stosd
    add di, 4
    add eax, 4096
    loop .pdp
    mov di, 0x4000
    mov eax, 0x83
    mov cx, 2048
.pd:
    stosd
    add di, 4
    xor edx, edx
    mov [es:di-4], edx
    add eax, 0x200000
    loop .pd
    xor ax, ax
    mov es, ax
    jmp long_mode

align 8
gdt:
    dq 0, 0x00af9a000000ffff, 0x00cf92000000ffff
    dq 0x00cf9a000000ffff, 0x00009a000000ffff, 0x000092000000ffff
gdtr:
    dw gdtr-gdt-1
    dd gdt
drive: db 0
status: db 0
align 8
saved_sp: dq 0
packet: db 0x10, 0
    dw 0, 0, 0x2000
    dq 0

; BIOS thunk. Real-mode IVT stays installed with interrupts masked in long
; mode. Restore the same bootstrap page tables after each transfer.
bits 64
bios_read:
    push rbx
    push rbp
    push r12
    push r13
    push r14
    push r15
    mov [saved_sp], rsp
    mov [packet+8], rdi
    mov [packet+2], si
    push qword 0x18
    push qword compat
    retfq
bits 32
compat:
    mov eax, cr0
    and eax, 0x7fffffff
    mov cr0, eax
    mov ecx, 0xc0000080
    rdmsr
    and eax, ~0x100
    wrmsr
    jmp 0x20:pm16
bits 16
pm16:
    mov ax, 0x28
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov eax, cr0
    and eax, ~1
    mov cr0, eax
    jmp 0:real
real:
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7000
    mov dl, [drive]
    mov si, packet
    mov ah, 0x42
    sti
    int 0x13
    cli
    setc [status]
    cld
long_mode:
    lgdt [gdtr]
    mov eax, cr4
    or eax, 0x620
    mov cr4, eax
    mov eax, 0x30000
    mov cr3, eax
    mov ecx, 0xc0000080
    rdmsr
    or eax, 0x100
    wrmsr
    mov eax, cr0
    and eax, ~0xc
    or eax, 0x80000003
    mov cr0, eax
    jmp 0x08:lm
bits 64
lm:
    mov ax, 0x10
    mov ss, ax
    mov ds, ax
    mov es, ax
    mov rsp, [saved_sp]
    test rsp, rsp
    jnz .resume
    mov rsp, 0x80000
    call loader_main
    ud2
.resume:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbp
    pop rbx
    movzx eax, byte [status]
    ret

enter_kernel:
    mov rsp, r8
    call rcx
    ud2
