; isr_stubs.asm - the 48 entry points the CPU jumps to on an interrupt. An
; interrupt gate transfers control to a bare address with no argument: the
; handler is expected to already know which vector it belongs to.

[bits 32]

extern isr_dispatch

; exceptions without a CPU-pushed error code
%macro STUB_NOERR 1
stub_%1:
    push dword 0                    ; dummy, to match the frame shape
    push dword %1                   ; vector number
    jmp isr_common
%endmacro

; exceptions where the CPU already pushed an error code
%macro STUB_ERR 1
stub_%1:
    push dword %1
    jmp isr_common
%endmacro

section .text

STUB_NOERR  0       ; divide error
STUB_NOERR  1       ; debug
STUB_NOERR  2       ; NMI
STUB_NOERR  3       ; breakpoint (int3)
STUB_NOERR  4       ; overflow
STUB_NOERR  5       ; bound range exceeded
STUB_NOERR  6       ; invalid opcode
STUB_NOERR  7       ; device not available
STUB_ERR    8       ; double fault
STUB_NOERR  9       ; coprocessor segment overrun (386 only)
STUB_ERR   10       ; invalid TSS
STUB_ERR   11       ; segment not present
STUB_ERR   12       ; stack-segment fault
STUB_ERR   13       ; general protection fault
STUB_ERR   14       ; page fault
STUB_NOERR 15       ; reserved
STUB_NOERR 16       ; x87 floating point
STUB_ERR   17       ; alignment check
STUB_NOERR 18       ; machine check
STUB_NOERR 19       ; SIMD floating point
STUB_NOERR 20       ; virtualisation
STUB_ERR   21       ; control protection
STUB_NOERR 22
STUB_NOERR 23
STUB_NOERR 24
STUB_NOERR 25
STUB_NOERR 26
STUB_NOERR 27
STUB_NOERR 28
STUB_ERR   29       ; VMM communication
STUB_ERR   30       ; security exception
STUB_NOERR 31       ; reserved

; hardware IRQs, remapped by the 8259s to vectors 32..47
%assign vec 32
%rep 16
    STUB_NOERR vec
%assign vec vec+1
%endrep

; isr_common - save everything, call into C, restore, return.
;
; IRET is the only correct way back: it restores EIP, CS and EFLAGS as one
; atomic operation, which a plain RET cannot do.
isr_common:
    pusha                           ; edi esi ebp esp ebx edx ecx eax

    mov ax, ds
    push eax                        ; remember the interrupted data segment

    mov ax, 0x10                    ; kernel data selector, an interrupt can
    mov ds, ax                      ; arrive with anything loaded, so never
    mov es, ax                      ; assume DS is already ours
    mov fs, ax
    mov gs, ax

    push esp                        ; -> struct registers *
    call isr_dispatch
    add esp, 4

    pop eax                         ; restore the caller's segments
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax

    popa
    add esp, 8                      ; discard vector + error code
    iret

; A table of the stub addresses, so idt_init() can install all 48 gates in a
; loop instead of naming every stub in C.
section .rodata
global isr_stub_table
isr_stub_table:
%assign vec 0
%rep 48
    dd stub_%+vec
%assign vec vec+1
%endrep
