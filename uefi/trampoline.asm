; trampoline.asm - drop out of 64 bit long mode into the 32 bit kernel.
;
; This is circular at first glance: you can't disable paging while long mode is
; on, and you can't leave long mode while paging is on. The way out is
; compatibility mode. Load CS with a descriptor whose L bit is clear and you're
; running 32 bit code but still technically in long mode, and from there
; clearing CR0.PG drops you out of it for real.
;
; Has to be identity mapped, because the instruction after the one that turns
; paging off still needs to be where EIP is pointing.

[bits 64]
org TRAMPOLINE_ADDR

KERNEL_ENTRY equ 0x00010000
PM_STACK_TOP equ 0x00090000

start:
    cli

    ; The firmware's GDT describes long mode only. Install one that also has
    ; 32-bit descriptors before trying to use them.
    lgdt [gdt_descriptor]

    ; Far jump into a code segment with L=0 -> compatibility mode. In 64-bit
    ; mode the only far jump available is the indirect m16:32 form.
    jmp far dword [far_pointer]

[bits 32]
protected_entry:
    ; Data segments must be reloaded from the new GDT before they are used.
    mov eax, DATA_SEG
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Clearing PG drops long mode: with paging off the CPU clears EFER.LMA
    ; itself, because long mode without paging is not a state that exists.
    mov eax, cr0
    and eax, 0x7FFFFFFF
    mov cr0, eax

    ; Now tidy up what long mode left behind. Neither of these is strictly
    ; required to run 32-bit code, but leaving LME set means the machine is one
    ; stray CR0 write away from re-entering long mode by accident.
    mov ecx, 0xC0000080             ; IA32_EFER
    rdmsr
    and eax, ~(1 << 8)              ; clear LME
    wrmsr

    mov eax, cr4
    and eax, ~(1 << 5)              ; clear PAE
    mov cr4, eax

    ; A stack the kernel can rely on until it switches to its own.
    mov esp, PM_STACK_TOP
    mov ebp, esp

    xor eax, eax
    xor ebx, ebx
    xor ecx, ecx
    xor edx, edx
    xor esi, esi
    xor edi, edi

    jmp KERNEL_ENTRY

; The far pointer consumed by the jump above: 32-bit offset, then selector.
align 8
far_pointer:
    dd protected_entry
    dw CODE_SEG

; A flat GDT, matching the one boot/boot.asm installs so the kernel sees the
; same selectors whichever way it was booted.
align 8
gdt_start:
    dq 0x0000000000000000           ; null

gdt_code:                           ; 0x08 - 32-bit code, L=0, D=1
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 10011010b
    db 11001111b
    db 0x00

gdt_data:                           ; 0x10 - 32-bit data
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 10010010b
    db 11001111b
    db 0x00
gdt_end:

gdt_descriptor:
    dw gdt_end - gdt_start - 1
    dd gdt_start
    dd 0                            ; LGDT in 64-bit mode reads a 64-bit base

CODE_SEG equ gdt_code - gdt_start
DATA_SEG equ gdt_data - gdt_start
