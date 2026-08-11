/*
 * linker.ld - layout for a freestanding kernel image. There is no loader to
 * relocate us and no dynamic linker to fix anything up: the bootloader
 * copies raw bytes to 0x10000 and jumps there.
 */

ENTRY(_start)

/* Must match KERNEL_PADDR in boot/boot.asm. */
KERNEL_BASE = 0x00010000;

SECTIONS
{
    . = KERNEL_BASE;

    __kernel_start = .;

    .text ALIGN(4) :
    {
        __text_start = .;
        *(.text.entry)          /* entry.asm _start, must be at offset 0 */
        *(.text .text.*)
        __text_end = .;
    }

    .rodata ALIGN(4) :
    {
        __rodata_start = .;
        *(.rodata .rodata.*)
        __rodata_end = .;
    }

    .data ALIGN(4) :
    {
        __data_start = .;
        *(.data .data.*)
        __data_end = .;
    }

    /* .bss is NOBITS: it takes no space in the flat binary, which is why
     * entry.asm has to zero it by hand at runtime. */
    .bss ALIGN(4) :
    {
        __bss_start = .;
        *(COMMON)
        *(.bss .bss.*)
        __bss_end = .;
    }

    __kernel_end = .;

    /* Host-toolchain leftovers that would otherwise bloat the raw image or
     * confuse objcopy. None of it means anything without an OS to read it. */
    /DISCARD/ :
    {
        *(.eh_frame)
        *(.eh_frame_hdr)
        *(.comment)
        *(.note .note.*)
    }
}
