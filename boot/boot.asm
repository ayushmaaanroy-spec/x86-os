; boot.asm - the 512 byte boot sector.
;
; BIOS loads this to 0x7C00 and jumps here in 16 bit real mode with the drive
; number in DL. Nothing else is set up, no stack, no useful segments.
;
; Sets up a stack, reads the kernel off disk, grabs the memory map, enables
; A20, loads a flat GDT and switches to 32 bit protected mode.

[bits 16]
[org 0x7C00]

; The Makefile passes -DKERNEL_SECTORS so the loader and the build-time size
; check can never disagree about how much kernel actually gets read.
%ifndef KERNEL_SECTORS
%define KERNEL_SECTORS 64
%endif

KERNEL_PADDR   equ 0x00010000        ; physical load address of the kernel
KERNEL_SEG     equ 0x1000            ; ...as a real-mode segment (seg << 4)
KERNEL_OFF     equ 0x0000
KERNEL_LBA     equ 1                 ; kernel starts in the sector after us
PM_STACK_TOP   equ 0x00090000        ; protected-mode stack, below the EBDA

; Where the BIOS memory map is left for the kernel. Sits above the bootloader
; (which ends at 0x7E00) and below the kernel, so nothing overwrites it.
E820_COUNT     equ 0x00008000        ; dword: number of entries that follow
E820_ENTRIES   equ 0x00008004        ; 24 bytes each
E820_MAX       equ 24

; Entry point
start:
    cli
    xor ax, ax
    mov ds, ax                       ; a far jump would be more paranoid, but
    mov es, ax                       ; [org 0x7C00] already assumes CS:IP is
    mov ss, ax                       ; 0000:7C00 and every BIOS honours that
    mov sp, 0x7C00                   ; stack grows down from just below us
    sti

    mov [boot_drive], dl             ; the BIOS handed us the drive in DL

    mov si, msg_boot
    call print16

    call load_kernel
    call detect_memory
    call enable_a20
    jmp  enter_pm                    ; does not return

; detect_memory Ask the BIOS what memory actually exists, using INT
; 15h/E820. Has to happen here while we're still in real mode.
detect_memory:
    mov di, E820_ENTRIES
    xor ebx, ebx                     ; continuation value: 0 starts the walk
    xor bp, bp                       ; entries stored so far

.next:
    mov eax, 0x0000E820
    mov edx, 0x534D4150              ; 'SMAP', echoed back on success
    mov ecx, 24
    mov dword [di + 20], 1           ; ACPI 3.0 added a validity flag in the
                                     ; 24th byte; older BIOSes ignore this, so
                                     ; pre-setting it makes both behave alike
    int 0x15
    jc .done                         ; carry on the first call = unsupported
    cmp eax, 0x534D4150
    jne .done

    jcxz .skip                       ; zero-length reply: nothing to record
    inc bp
    add di, 24

.skip:
    test ebx, ebx                    ; zero continuation = that was the last
    jz .done
    cmp bp, E820_MAX
    jb .next

.done:
    mov [E820_COUNT], bp
    mov word [E820_COUNT + 2], 0     ; the kernel reads the count as 32 bits
    ret

; load_kernel Read KERNEL_SECTORS sectors from KERNEL_LBA into
; KERNEL_SEG:KERNEL_OFF. Using INT 13h AH=42h (the extended read) instead of
; the old AH=02h.
load_kernel:
    mov ah, 0x41                     ; "are INT 13h extensions present?"
    mov bx, 0x55AA
    mov dl, [boot_drive]
    int 0x13
    jc  .no_lba
    cmp bx, 0xAA55                   ; BIOS flips the magic on success
    jne .no_lba

    mov si, dap
    mov ah, 0x42                     ; extended read
    mov dl, [boot_drive]
    int 0x13
    jc  .read_failed
    ret

.no_lba:
    mov si, msg_err_lba
    jmp fatal
.read_failed:
    mov si, msg_err_read
    jmp fatal

; Disk Address Packet consumed by INT 13h AH=42h.
align 4
dap:
    db 0x10                          ; packet size
    db 0x00                          ; reserved
    dw KERNEL_SECTORS                ; sectors to transfer
    dw KERNEL_OFF                    ; destination offset
    dw KERNEL_SEG                    ; destination segment
    dq KERNEL_LBA                    ; starting LBA (64-bit)

; enable_a20 - the 8086 had 20 address lines, so address bit 20 was physically
; absent and 0x100000 wrapped to 0x00000. For compatibility that wrap survived
; as a gate that boots *closed*. The "fast A20" register on port 0x92 opens it.
enable_a20:
    in  al, 0x92
    test al, 0x02
    jnz .done                        ; already open, writing again is wasteful
    or  al, 0x02                     ; bit 1 = A20 enable
    and al, 0xFE                     ; bit 0 = fast reset, never set it
    out 0x92, al
.done:
    ret

; print16 - write the NUL-terminated string at DS:SI via BIOS teletype output.
; This is the last time we can lean on the BIOS: its interrupt vectors are
; real-mode code and become unreachable the moment we set CR0.PE.
print16:
    pusha
    mov ah, 0x0E
    xor bx, bx
.loop:
    lodsb
    test al, al
    jz .done
    int 0x10
    jmp .loop
.done:
    popa
    ret

fatal:
    call print16
    cli
.hang:
    hlt
    jmp .hang

; enter_pm - install the GDT and switch the CPU into 32-bit protected mode.
enter_pm:
    cli                              ; real-mode IVT is about to be meaningless
    lgdt [gdt_descriptor]

    mov eax, cr0
    or  eax, 0x1                     ; CR0.PE
    mov cr0, eax

    ; CS still holds a real-mode segment value and the prefetch queue is full
    ; of instructions decoded under 16-bit rules. Only a far jump fixes both:
    ; it reloads CS from the GDT and forces a refetch at the new width.
    jmp CODE_SEG:init_pm

[bits 32]
init_pm:
    mov ax, DATA_SEG                 ; every data segment needs a real selector
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    mov ebp, PM_STACK_TOP
    mov esp, ebp

    jmp KERNEL_PADDR                 ; into kernel/entry.asm

[bits 16]

; The Global Descriptor Table. Protected mode has no way to address memory
; without a segment descriptor, so even a kernel that wants flat addressing
; has to describe "flat" explicitly: two overlapping segments, base 0, limit
; 4 GiB, one executable and one writable.
gdt_start:

gdt_null:                            ; descriptor 0 must be null; a selector of
    dd 0x00000000                    ; 0 is the CPU's "no segment" encoding and
    dd 0x00000000                    ; loading it into DS/ES/etc. is legal

gdt_code:                            ; selector 0x08
    dw 0xFFFF                        ; limit  bits 0:15
    dw 0x0000                        ; base   bits 0:15
    db 0x00                          ; base   bits 16:23
    db 10011010b                     ; present, DPL 0, code, executable,
                                     ;   non-conforming, readable, not accessed
    db 11001111b                     ; granularity 4 KiB, 32-bit, limit 16:19
    db 0x00                          ; base   bits 24:31

gdt_data:                            ; selector 0x10
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 10010010b                     ; present, DPL 0, data, writable, grows up
    db 11001111b
    db 0x00

gdt_end:

; LGDT wants a 6-byte operand: limit (size - 1) then the 32-bit linear base.
gdt_descriptor:
    dw gdt_end - gdt_start - 1
    dd gdt_start

CODE_SEG equ gdt_code - gdt_start    ; 0x08
DATA_SEG equ gdt_data - gdt_start    ; 0x10

; Data. Kept short on purpose: everything here competes for the same 510 bytes.
boot_drive:   db 0
msg_boot:     db "boot: loading kernel", 13, 10, 0
msg_err_lba:  db "boot: no int13 ext", 13, 10, 0
msg_err_read: db "boot: disk read failed", 13, 10, 0

; Pad to a full sector and stamp the signature the BIOS looks for. If the code
; above ever outgrows 510 bytes, NASM fails here rather than silently producing
; an image that does not boot.
times 510 - ($ - $$) db 0
dw 0xAA55
