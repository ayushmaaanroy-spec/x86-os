# x86-os

A small 32 bit x86 kernel I wrote from scratch, plus two bootloaders to get it
running. No libc, no runtime, no host OS underneath. It boots on real hardware
and in QEMU.

There are two ways in and one kernel:

```
BIOS  ->  boot/boot.asm    (real mode, 512 byte MBR)     \
                                                          >  kernel/entry.asm  ->  kmain()
UEFI  ->  uefi/main.c      (long mode, PE32+ + trampoline)/
```

Nothing below `entry.asm` knows which bootloader ran. The UEFI one finishes by
dropping the CPU out of 64 bit long mode into the same state the BIOS path
leaves behind.

## What's in it

**BIOS bootloader** (`boot/boot.asm`). 512 bytes. Sets up segments and a stack,
reads the kernel off disk with INT 13h LBA reads, grabs the memory map with
INT 15h/E820, enables A20, loads a flat GDT and switches to protected mode.

**UEFI bootloader** (`uefi/main.c`). A PE32+ EFI application. Finds the
framebuffer through GOP, loads the kernel off the FAT32 EFI partition, converts
UEFI's memory map into the same E820 format the kernel already understands, then
exits boot services and drops the CPU from long mode to 32 bit protected mode.

**Kernel entry** (`kernel/entry.asm`). Basically what crt0 does for a normal
program: set up a stack, zero .bss, call `kmain`.

**Console.** `kprintf` with the usual format specifiers, going out to whichever
of these exist: the 16550 UART on COM1, VGA text mode at 0xB8000, or a linear
framebuffer with an 8x16 bitmap font (needed on UEFI machines, which usually
have neither of the other two).

**Interrupts.** 256 entry IDT, 48 assembly stubs, the two 8259 PICs remapped off
the CPU exception vectors, a PIT tick at 100 Hz, and a PS/2 keyboard on IRQ1.
CPU exceptions print a register dump instead of triple faulting.

**Memory.** Bitmap frame allocator over the E820 map, then two level paging with
an identity map, `CR0.WP`, demand paging on page faults, and PSE-36 for
framebuffers that live above 4 GB.

## Building

Needs `nasm`, a 32 bit capable gcc, GNU ld, make and QEMU. On Ubuntu or WSL:

```bash
sudo apt install -y build-essential gcc-multilib nasm qemu-system-x86 qemu-system-gui gdb mtools ovmf
```

For the UEFI side you also want `gcc-mingw-w64-x86-64`, which produces PE
executables directly so you don't need GNU-EFI.

```bash
make          # BIOS image
make uefi     # UEFI image for QEMU
make usb-uefi # bootable USB image with a GPT and an EFI partition
```

The build fails loudly if the boot sector isn't exactly 512 bytes, or if the
kernel grew past the number of sectors the bootloader actually reads. Both of
those otherwise just produce an image that silently doesn't boot.

If an `i686-elf` cross compiler is on your PATH the Makefile uses it. Otherwise
it falls back to host gcc with `-m32` and every hosted assumption turned off by
hand. `make info` tells you which one it picked. Both work.

## Running

```bash
make run-serial   # headless, kernel output on your terminal
make run          # QEMU window too
make run-uefi     # boot the UEFI path under OVMF
make test         # 9 automated checks
make debug        # QEMU stopped, waiting for gdb on :1234
make gdb          # attach with symbols loaded
```

`make run-serial` is the one I use most. Output looks like this:

```
[boot] stage-1 handed control to the kernel at 0x00010000
[uart] COM1 @ 0x3f8  38400 8N1  presence probe: PASS
[idt ] idtr   = base 0x00016640  limit 0x07ff  (256 vectors)
[pic ] 8259 remapped: irq 0-15 -> vectors 32-47
[pit ] channel 0 at 100 Hz  (10 ms per tick)
[int ] vector 3 (breakpoint) dispatched from eip 0x00010fe0
[pit ] slept 250 ms -> 25 ticks (expected 25): OK
[gdt ]   [1] 0x0008  base 0x00000000  limit 0xffffffff  code  dpl 0
[pmm ] 8160 frames of 4 KiB (31 MiB usable), 256 used, 7904 free
[pg  ] identity map built from 8 page tables, cr3 = 0x00100000
[pg  ] demand-paged 0xc0000000 on first touch (1 fault): OK
```

It ends in a shell that reads from the keyboard and the serial port.

## Tests

`make test` runs 9 checks. They're all things that fail *silently* otherwise,
which is the point:

1. Reached 32 bit protected mode with a working UART
2. The E820 map survived the jump out of real mode
3. Paging is on and the identity map really is the identity (a map built with
   the wrong shift still boots, it just points everywhere except where it says)
4. A page fault gets serviced and the faulting instruction retried
5. Serial input fed at t=0 comes back byte for byte
6. It boots with no serial port at all instead of hanging
7. A screen only boot pauses at each page instead of scrolling away
8. The IDT dispatches (int3 is handled and returns)
9. Injected keystrokes decode, including shift and caps lock

Number 9 expects `AB1` and not `AB!`, because caps lock has to invert letters
only. Number 6 exists because that config used to hang the kernel dead.

## Booting on real hardware

Works on a Lenovo IdeaPad 82JW with Insyde firmware, UEFI only with no CSM.
1920x1080 framebuffer at physical `0xFB00000000`.

`make usb-uefi` builds `build/uefi-usb.img`. On Windows there's
`tools/flash-usb.ps1` to write it (run as admin), and `tools/dump-esp.ps1` to
read the EFI partition back afterwards.

The loader writes a log to `\xoslog.txt` on the stick before it exits boot
services. That was the thing that finally made hardware debugging possible: the
laptop has no serial port, so the only console is the screen, and if the kernel
faults the firmware resets and repaints it before you can read anything. A file
on the stick survives the reset.

## Notes on some of the fiddly bits

**Why LBA reads and not CHS.** The old INT 13h AH=02h wants cylinder, head and
sector, which means guessing the geometry the BIOS invented for a raw image.
AH=42h takes a flat sector number instead.

**Why the kernel loads at 0x10000.** The obvious choice, 0x1000, only leaves you
27 KB before you run into the bootloader at 0x7C00 and its stack, and the
collision is silent.

**Why a far jump after setting CR0.PE.** CS still holds a real mode segment
value and the prefetch queue is full of instructions decoded as 16 bit. A far
jump fixes both at once.

**Why .bss gets zeroed in assembly.** .bss is NOBITS, so it takes up no space in
the image and holds whatever the BIOS left in RAM. On a normal system the C
runtime clears it. Here that's fourteen lines in `entry.asm`, so `kmain` checks
it rather than trusting it.

**Why the serial driver never writes FCR.** Turning the FIFO on resets it, and
that reset races with bytes arriving during init. Reading the pending byte first
doesn't help, it just moves the loss along by one. Leaving FCR alone means the
enable bit never changes and nothing gets dropped. I measured both orderings
losing exactly one byte before working this out.

**Why status polls are bounded.** If a device isn't there the bus floats and
reads come back as 0xFF, so every status bit looks set forever. A plain
`while (LSR & DATA_READY)` never exits on a machine with no serial port, which
is most laptops. That hung the kernel dead at `[pic ] 8259 remapped` with no
output to say why.

**Why the trampoline exists.** UEFI starts you in long mode with paging on. You
can't turn paging off while long mode is active, and you can't leave long mode
while paging is on. The way out is compatibility mode: load CS with a descriptor
whose L bit is clear and you're running 32 bit code, then clear CR0.PG and
you're out of long mode entirely. The trampoline has to be identity mapped,
because the instruction after the one that disables paging needs to still be
where EIP is pointing.

**Why PSE-36.** Firmware puts the framebuffer wherever the GPU's BAR lands, and
on real hardware that's often above 4 GB. A 32 bit page table entry can't name
an address like that. PAE or going 64 bit would both work but are a lot of
change. With 4 MB pages the directory entry keeps physical bits 31:22 where they
belong and stores bits 39:32 in bits 20:13, which are otherwise unused. That's a
40 bit reach from an ordinary 32 bit kernel.

**Why memory setup runs before the console.** It's backwards from what you'd
expect, but on a machine whose framebuffer is above 4 GB no address reaches it
until the page tables exist. There's nowhere to print to until paging is up, so
the memory manager runs first and silently and the whole boot report comes
after.

## Layout

```
boot/boot.asm         BIOS bootloader
uefi/main.c           UEFI bootloader
uefi/trampoline.asm   long mode -> protected mode switch
uefi/efi.h            the bits of the UEFI spec I needed
kernel/entry.asm      stack, .bss zeroing, call into C
kernel/kmain.c        boot report and the shell loop
kernel/idt.c          interrupt descriptor table
kernel/isr_stubs.asm  48 interrupt entry points
kernel/isr.c          exception panics and IRQ dispatch
kernel/pic.c          8259 remap, masking, EOI
kernel/pit.c          8253 timer on IRQ0
kernel/keyboard.c     PS/2 keyboard, scancode set 1
kernel/serial.c       16550 UART on COM1
kernel/vga.c          80x25 text console
kernel/fb.c           framebuffer console with a bitmap font
kernel/console.c      kprintf
kernel/e820.c         the BIOS memory map
kernel/pmm.c          physical frame allocator
kernel/paging.c       page tables, demand paging, PSE-36
kernel/string.c       memset, memcpy and friends
tools/                flashing and test helpers
```

## What's not there

No ring 3, no processes, no scheduler, no heap, no filesystem. The disk gets
read once by the bootloader and never touched again. No PAE, so RAM above 4 GB
shows up in the memory map but isn't usable. Still legacy 8259 rather than
APIC, and single CPU only.
