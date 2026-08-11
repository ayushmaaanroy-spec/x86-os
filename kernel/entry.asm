; entry.asm - the kernel's entry point. The bootloader jumps to a bare
; physical address (0x10000), so whatever the linker places first in the
; image *is* the entry point.

[bits 32]

global _start
extern kmain

; The linker hands us the .bss bounds so we can clear it. Nothing else will:
; .bss occupies no space in the flat binary, so at boot it holds whatever the
; BIOS happened to leave in RAM, and every zero-initialised global would start
; out as garbage.
extern __bss_start
extern __bss_end

section .text.entry progbits alloc exec nowrite align=16
_start:
    cli                             ; no IDT yet, an interrupt here triple faults

    ; Move off the bootloader's stack and onto our own, which lives in .bss and
    ; is therefore described by the linker script rather than a magic constant.
    mov esp, stack_top

    ; Zero .bss. Safe to do while running on a stack inside it: rep stosb
    ; touches no memory below ESP, and we make no calls until it finishes.
    cld
    xor eax, eax
    mov edi, __bss_start
    mov ecx, __bss_end
    sub ecx, edi
    rep stosb

    mov esp, stack_top              ; re-establish after wiping the region
    xor ebp, ebp                    ; terminate stack-trace walks cleanly

    push 0                          ; known EFLAGS: interrupts off, DF clear
    popfd

    call kmain

    ; kmain is not supposed to return. If it does, stop the CPU rather than
    ; executing whatever bytes follow.
.halt:
    cli
    hlt
    jmp .halt

section .bss
align 16
stack_bottom:
    resb 16384                      ; 16 KiB kernel stack
stack_top:
