; XJ380 BIOS disk bootstrap. The installer owns bytes 0..439 only.
; The same code starts an El Torito no-emulation image (2048 byte blocks).
bits 16
org 0x7c00
    jmp short start
    db 'XJBIOS01'
block_size: dw 512
stage_lba:  dq 0
esp_lba:    dq 0
esp_blocks: dd 0
; ISO-only extents (2048-byte LBA, exact bytes, CRC32), followed by media ID.
files: times 3*12 db 0
media_id: times 16 db 0
sum: dw 0
start:
    cli
    xor ax, ax
    mov ss, ax
    mov sp, 0x7c00
    mov ds, ax
    mov es, ax
    cld
    sti
    mov [drive], dl
    mov ax, [block_size]
    cmp ax, 2048
    je .optical
    cmp ax, 512
    jne fail
    mov bx, 0x55aa
    mov ah, 0x41
    int 0x13
    jc fail
    cmp bx, 0xaa55
    jne fail
    test cl, 1
    jz fail
    jmp .read
.optical:
    mov word [packet+2], 16
.read:
    mov si, stage_lba
    mov di, packet+8
    mov cx, 4
    rep movsw
    mov si, packet
    mov dl, [drive]
    mov ah, 0x42
    int 0x13
    jc fail
    mov si, 0x8000
    mov cx, 16384
    xor bx, bx
.check:
    lodsw
    add bx, ax
    loop .check
    cmp bx, [sum]
    jne fail
    mov dl, [drive]
    jmp 0:0x8000
fail:
    mov si, message
.print:
    lodsb
    test al, al
    jz .stop
    mov ah, 0x0e
    mov bx, 7
    int 0x10
    jmp .print
.stop:
    cli
    hlt
    jmp .stop
align 4
packet:
    db 0x10, 0
    dw 64, 0x8000, 0
    dq 0
drive: db 0
message: db 'XJ380: BIOS disk read/check failed', 0
times 440-($-$$) db 0
