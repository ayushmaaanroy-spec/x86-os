#  x86-os build
#
#  Produces a raw disk image: a 512-byte boot sector followed by a flat kernel
#  binary. Nothing here links against a C library or a host runtime.
#
#  Targets:
#    make            build build/os-image.bin
#    make run        boot it in QEMU with a VGA window, serial on stdout
#    make run-serial boot it headless, serial only (good for piping/grepping)
#    make debug      boot it stopped, waiting for gdb on :1234
#    make gdb        attach gdb with kernel symbols loaded
#    make test       boot headless with a timeout and check the output
#    make clean

# The bootloader reads exactly this many sectors. Kept in one place so the
# loader and the build-time size check cannot drift apart.
KERNEL_SECTORS := 64

# Padded image size. Any value comfortably larger than the kernel works; the
# BIOS only ever reads the sectors the loader asks for.
IMAGE_SECTORS  := 2880          # 1.44 MiB

BUILD := build

# Toolchain. An i686-elf cross compiler is the correct tool, it cannot be
# tricked into emitting host-specific code or linking host libraries. If one is
# not installed, fall back to the system GCC in 32-bit mode, which works fine
# provided every hosted assumption is switched off explicitly (below).
ifneq ($(shell command -v i686-elf-gcc 2>/dev/null),)
  CC        := i686-elf-gcc
  LD        := i686-elf-ld
  OBJCOPY   := i686-elf-objcopy
  OBJDUMP   := i686-elf-objdump
  ARCHFLAGS :=
  LDARCH    :=
  TOOLCHAIN := i686-elf cross toolchain
else
  CC        := gcc
  LD        := ld
  OBJCOPY   := objcopy
  OBJDUMP   := objdump
  ARCHFLAGS := -m32
  LDARCH    := -m elf_i386
  TOOLCHAIN := host gcc -m32 (install gcc-multilib if this fails)
endif

ASM   := nasm
QEMU  := qemu-system-i386

# -ffreestanding          no hosted C library, no assumptions about main()
# -fno-builtin            do not rewrite calls into libc functions we lack
# -fno-stack-protector    the guard would call __stack_chk_fail, which is libc
# -fno-pic/-fno-pie       no GOT, no relocations: the image loads at a fixed VA
# -mno-sse/-mmx/-80387    no FPU or vector state is ever initialised, so the
#                         compiler must not use those registers for anything
# -fno-asynchronous-unwind-tables   drops .eh_frame, which is dead weight here
# -MMD -MP emit a .d file per object listing the headers it actually included,
# which is pulled back in below. Without it, editing a header rebuilds nothing
# and the resulting image silently disagrees with the source.
CFLAGS := $(ARCHFLAGS) \
          -MMD -MP \
          -std=gnu11 \
          -ffreestanding -fno-builtin -fno-stack-protector \
          -fno-pic -fno-pie \
          -mno-sse -mno-sse2 -mno-mmx -mno-3dnow -mno-80387 \
          -fno-asynchronous-unwind-tables \
          -Wall -Wextra -Wno-unused-parameter \
          -O2 -g \
          -I kernel

# --no-warn-rwx-segments: this kernel is one flat segment with paging disabled,
# so there is no W^X boundary to enforce and nothing to warn about yet.
LDFLAGS := $(LDARCH) -T linker.ld -nostdlib --build-id=none -z noexecstack \
           $(shell $(LD) --help 2>/dev/null | grep -q 'no-warn-rwx-segments' \
                   && echo --no-warn-rwx-segments)

C_SOURCES   := $(wildcard kernel/*.c)
C_OBJECTS   := $(patsubst kernel/%.c,$(BUILD)/%.o,$(C_SOURCES))

# entry.o must come first: the bootloader jumps to the image's first byte, and
# linker.ld relies on .text.entry being the first input section.
ASM_SOURCES := kernel/entry.asm kernel/isr_stubs.asm
ASM_OBJECTS := $(patsubst kernel/%.asm,$(BUILD)/%.o,$(ASM_SOURCES))

OBJECTS := $(ASM_OBJECTS) $(C_OBJECTS)

IMAGE := $(BUILD)/os-image.bin

QEMUFLAGS := -drive file=$(IMAGE),format=raw,if=ide,index=0,media=disk \
             -m 32 -no-reboot

# Kept off the build dir on purpose: under WSL that lives on a Windows mount,
# which cannot host a unix domain socket.
QMP_SOCK := /tmp/x86os-qmp.sock

.PHONY: all run run-serial debug gdb test clean info disasm-boot disasm-kernel

all: $(IMAGE)

info:
	@echo "toolchain : $(TOOLCHAIN)"
	@echo "cc        : $(CC)"
	@echo "sources   : $(C_SOURCES)"

# Stage 1: assembled straight to a flat binary. No linker involved, the BIOS
# loads raw bytes and jumps to offset 0, so there is nothing to relocate.
$(BUILD)/boot.bin: boot/boot.asm | $(BUILD)
	$(ASM) -f bin -DKERNEL_SECTORS=$(KERNEL_SECTORS) -o $@ $<
	@size=$$(wc -c < $@); \
	 if [ "$$size" -ne 512 ]; then \
	   echo "error: boot sector is $$size bytes, must be exactly 512"; \
	   exit 1; \
	 fi
	@echo "  boot sector : 512 bytes"

# Kernel: compiled to ELF objects, linked with the custom script, then stripped
# down to a flat binary. The ELF is kept because it carries the symbols and
# DWARF that gdb needs, the raw image has neither.
$(BUILD)/%.o: kernel/%.asm | $(BUILD)
	$(ASM) -f elf32 -g -F dwarf -o $@ $<

$(BUILD)/%.o: kernel/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/kernel.elf: $(OBJECTS) linker.ld
	$(LD) $(LDFLAGS) -o $@ $(OBJECTS)

$(BUILD)/kernel.bin: $(BUILD)/kernel.elf
	$(OBJCOPY) -O binary $< $@
	@size=$$(wc -c < $@); \
	 max=$$(( 512 * $(KERNEL_SECTORS) )); \
	 if [ "$$size" -gt "$$max" ]; then \
	   echo "error: kernel.bin is $$size bytes but the bootloader only reads $$max"; \
	   echo "       raise KERNEL_SECTORS in the Makefile"; \
	   exit 1; \
	 fi; \
	 echo "  kernel      : $$size / $$max bytes"

# Disk image: boot sector, then the kernel starting at LBA 1, zero-padded so
# the BIOS never reads past the end of the file.
$(IMAGE): $(BUILD)/boot.bin $(BUILD)/kernel.bin
	cat $(BUILD)/boot.bin $(BUILD)/kernel.bin > $@
	truncate -s $$(( 512 * $(IMAGE_SECTORS) )) $@
	@echo "  image       : $@"

$(BUILD):
	mkdir -p $(BUILD)

# Running and debugging

# VGA window plus serial mirrored to the terminal.
run: $(IMAGE)
	$(QEMU) $(QEMUFLAGS) -serial stdio

# Headless. This is the one worth using day to day: the kernel's entire output
# is ordinary text on stdout, so it can be piped, diffed, or saved.
run-serial: $(IMAGE)
	$(QEMU) $(QEMUFLAGS) -serial stdio -display none

# Start halted with a gdb stub on :1234. Run `make gdb` in another terminal.
debug: $(IMAGE)
	$(QEMU) $(QEMUFLAGS) -serial stdio -display none -s -S

gdb:
	gdb -q \
	    -ex 'set architecture i386' \
	    -ex 'target remote localhost:1234' \
	    -ex 'symbol-file $(BUILD)/kernel.elf' \
	    -ex 'break kmain' \
	    -ex 'echo \n--- stopped before the bootloader runs.\n' \
	    -ex 'echo --- `continue` to reach kmain, or `b *0x7c00` to catch stage 1.\n\n'

# Non-interactive smoke test: boot, capture serial, look for the markers that
# only appear if the whole path worked.
test: $(IMAGE)
	@echo "booting for 5s and checking serial output..."
	@rm -f $(BUILD)/serial.log
	@timeout 5 $(QEMU) $(QEMUFLAGS) -display none \
	    -serial file:$(BUILD)/serial.log < /dev/null > /dev/null 2>&1 || true
	@echo "--- serial.log ---"
	@cat $(BUILD)/serial.log
	@echo "------------------"
	@grep -q "PE=1" $(BUILD)/serial.log \
	  && grep -q "presence probe: PASS" $(BUILD)/serial.log \
	  && grep -q "zeroed by the entry stub: OK" $(BUILD)/serial.log \
	  && echo "PASS: reached 32-bit protected mode with a working UART" \
	  || { echo "FAIL: expected markers missing"; exit 1; }
	@echo
	@echo "checking physical memory and paging..."
	@grep -q "regions reported by the firmware" $(BUILD)/serial.log \
	  && echo "PASS: E820 map survived the jump out of real mode" \
	  || { echo "FAIL: no memory map"; exit 1; }
	@# A map built with a wrong shift still boots, it just points everywhere
	@# except where it claims to, so the identity is checked, not just PG.
	@grep -q "PG=1 WP=1" $(BUILD)/serial.log \
	  && grep -q "identity OK" $(BUILD)/serial.log \
	  && echo "PASS: paging enabled and the identity map really is the identity" \
	  || { echo "FAIL: paging"; exit 1; }
	@grep -q "demand-paged .*(1 fault).*: OK" $(BUILD)/serial.log \
	  && echo "PASS: page fault serviced and the instruction retried" \
	  || { echo "FAIL: demand paging"; exit 1; }
	@echo
	@echo "checking the COM1 receive path..."
	@rm -f $(BUILD)/echo.log
	@printf 'serial-rx-ok' | timeout 5 $(QEMU) $(QEMUFLAGS) -display none \
	    -serial stdio > $(BUILD)/echo.log 2>&1 || true
	@# Fed at t=0, before the kernel has initialised the port. Any write to
	@# FCR would reset the receiver and silently eat a byte here, which is
	@# why serial.c never touches it, this would read "erial-rx-ok".
	@grep -aq "kernel> serial-rx-ok" $(BUILD)/echo.log \
	  && echo "PASS: all input echoed, including the byte that arrived pre-init" \
	  || { echo "FAIL: input dropped, see $(BUILD)/echo.log"; exit 1; }
	@echo
	@echo "checking the no-serial path (screen-only machine)..."
	@rm -f $(BUILD)/vga.txt $(QMP_SOCK)
	@# -nodefaults removes the serial device entirely, so reads from 0x3F8
	@# float high and every status bit reads as set. Any loop polling one of
	@# them without a bound spins forever, which is exactly how this
	@# configuration used to hang, with no output to say so.
	@timeout 25 $(QEMU) -nodefaults \
	    -drive file=$(IMAGE),format=raw,if=ide,index=0,media=disk \
	    -device VGA -m 32 -no-reboot -display none \
	    -qmp unix:$(QMP_SOCK),server=on,wait=off \
	    < /dev/null > /dev/null 2>&1 & \
	 python3 tools/qmp_vgadump.py $(QMP_SOCK) --delay 3 \
	    --raw $(BUILD)/vga.bin --out $(BUILD)/vga.txt --quit; \
	 wait
	@grep -q "no UART present" $(BUILD)/vga.txt \
	  && echo "PASS: boots with no serial port instead of hanging" \
	  || { echo "FAIL: no VGA output, see $(BUILD)/vga.txt"; exit 1; }
	@grep -q -e "-- more --" $(BUILD)/vga.txt \
	  && echo "PASS: screen-only boot holds each page instead of scrolling away" \
	  || { echo "FAIL: pager did not engage"; cat $(BUILD)/vga.txt; exit 1; }
	@echo
	@echo "checking interrupts and the PS/2 keyboard..."
	@rm -f $(BUILD)/kbd.log $(QMP_SOCK)
	@# The guest is shut down over QMP rather than with pkill: any pattern
	@# broad enough to match qemu also matches this recipe's own shell, whose
	@# command line contains the expanded qemu invocation verbatim.
	@timeout 20 $(QEMU) $(QEMUFLAGS) -display none \
	    -serial file:$(BUILD)/kbd.log \
	    -qmp unix:$(QMP_SOCK),server=on,wait=off \
	    < /dev/null > /dev/null 2>&1 & \
	 python3 tools/qmp_keys.py $(QMP_SOCK) --ready-file $(BUILD)/kbd.log --quit; \
	 wait
	@grep -q "vector 3 (breakpoint) dispatched" $(BUILD)/kbd.log \
	  && echo "PASS: IDT dispatches, int3 handled and returned" \
	  || { echo "FAIL: int3 was not dispatched"; exit 1; }
	@# "AB1" not "AB!": caps lock must invert letters only.
	@grep -aq "kernel> Typed on PS2 AB1" $(BUILD)/kbd.log \
	  && echo "PASS: IRQ1 keyboard decodes shift, caps lock and digits" \
	  || { echo "FAIL: keyboard output wrong, see $(BUILD)/kbd.log"; \
	       grep -a "kernel>" $(BUILD)/kbd.log; exit 1; }

# Disassemble the boot sector as 16-bit code, useful when it faults before
# any output exists.
disasm-boot: $(BUILD)/boot.bin
	ndisasm -b 16 -o 0x7c00 $<

disasm-kernel: $(BUILD)/kernel.elf
	$(OBJDUMP) -d -M intel $<

#  UEFI boot path
#
#  A second bootloader for machines with no BIOS left. Same kernel: the loader
#  ends by dropping the CPU out of long mode into the 32-bit protected mode the
#  kernel already expects, so nothing below entry.asm knows which way it came.

EFI_CC          := x86_64-w64-mingw32-gcc
EFI_TRAMP_ADDR  := 0x70000
UEFI_BUILD      := $(BUILD)/uefi
ESP             := $(UEFI_BUILD)/esp.img
USB_IMAGE       := $(BUILD)/uefi-usb.img
OVMF_CODE       := /usr/share/OVMF/OVMF_CODE_4M.fd
OVMF_VARS_SRC   := /usr/share/OVMF/OVMF_VARS_4M.fd

# -fshort-wchar : L"..." must be CHAR16, as UEFI expects, not 32-bit wchar_t
# -mno-red-zone : firmware may interrupt us; the red zone would be clobbered
# --subsystem,10: PE subsystem 10 = EFI application
EFI_CFLAGS := -ffreestanding -fno-stack-protector -fno-stack-check \
              -fshort-wchar -mno-red-zone -maccumulate-outgoing-args \
              -Wall -Wextra -O2 -I kernel -I $(UEFI_BUILD)

.PHONY: uefi usb-uefi run-uefi

uefi: $(ESP)

$(UEFI_BUILD):
	mkdir -p $(UEFI_BUILD)

$(UEFI_BUILD)/trampoline.h: uefi/trampoline.asm | $(UEFI_BUILD)
	$(ASM) -f bin -DTRAMPOLINE_ADDR=$(EFI_TRAMP_ADDR) \
	    -o $(UEFI_BUILD)/trampoline.bin $<
	python3 tools/bin2c.py $(UEFI_BUILD)/trampoline.bin $@ trampoline_bin

$(UEFI_BUILD)/BOOTX64.EFI: uefi/main.c uefi/efi.h kernel/bootinfo.h $(UEFI_BUILD)/trampoline.h
	$(EFI_CC) $(EFI_CFLAGS) -c uefi/main.c -o $(UEFI_BUILD)/main.o
	$(EFI_CC) -nostdlib -Wl,--subsystem,10 -Wl,-e,efi_main \
	    -o $@ $(UEFI_BUILD)/main.o
	@echo "  BOOTX64.EFI : $$(wc -c < $@) bytes"

# A bare FAT volume, which OVMF boots directly. Enough for testing in QEMU.
$(ESP): $(UEFI_BUILD)/BOOTX64.EFI $(BUILD)/kernel.bin
	rm -f $@
	dd if=/dev/zero of=$@ bs=1M count=48 status=none
	mformat -i $@ -F ::
	mmd -i $@ ::/EFI
	mmd -i $@ ::/EFI/BOOT
	mcopy -i $@ $(UEFI_BUILD)/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i $@ $(BUILD)/kernel.bin ::/kernel.bin
	@echo "  esp.img     : built"

# A real USB image: GPT with an EFI System Partition, which is what actual
# firmware looks for. The bare FAT volume above works in QEMU but is not what
# a laptop will accept.
usb-uefi: $(USB_IMAGE)

$(USB_IMAGE): $(UEFI_BUILD)/BOOTX64.EFI $(BUILD)/kernel.bin
	rm -f $@
	dd if=/dev/zero of=$@ bs=1M count=64 status=none
	printf 'label: gpt\nstart=2048, size=126976, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name="EFI System"\n' \
	    | sfdisk --quiet $@
	mformat -i $@@@1048576 -F ::
	mmd -i $@@@1048576 ::/EFI
	mmd -i $@@@1048576 ::/EFI/BOOT
	mcopy -i $@@@1048576 $(UEFI_BUILD)/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i $@@@1048576 $(BUILD)/kernel.bin ::/kernel.bin
	@echo "  $@ : $$(wc -c < $@) bytes, GPT + EFI System Partition"

# A diagnostic image: GRUB as the default loader, ours alongside it.
#
# When firmware lists a stick, tries it, and silently boots something else, the
# question is whether it dislikes the *stick* or the *loader*, and no amount
# of inspecting our PE answers that. Booting a known-good loader from the same
# stick does. If GRUB comes up, the stick and firmware are fine and the problem
# is our binary; if it does not, the problem was never our binary.
.PHONY: usb-uefi-grub
usb-uefi-grub: $(UEFI_BUILD)/BOOTX64.EFI $(BUILD)/kernel.bin
	@printf 'set timeout=20\nset default=0\n\n' > $(UEFI_BUILD)/grub.cfg
	@printf 'menuentry "1. Chainload x86-os loader (XOSLDR.EFI)" {\n' >> $(UEFI_BUILD)/grub.cfg
	@printf '    search --no-floppy --file --set=root /EFI/BOOT/XOSLDR.EFI\n' >> $(UEFI_BUILD)/grub.cfg
	@printf '    chainloader /EFI/BOOT/XOSLDR.EFI\n}\n\n' >> $(UEFI_BUILD)/grub.cfg
	@printf 'menuentry "2. Diagnostic: confirm GRUB itself booted" {\n' >> $(UEFI_BUILD)/grub.cfg
	@printf '    echo "GRUB booted from this stick."\n' >> $(UEFI_BUILD)/grub.cfg
	@printf '    echo "So the firmware and the USB are fine, and the problem"\n' >> $(UEFI_BUILD)/grub.cfg
	@printf '    echo "is specifically our BOOTX64.EFI."\n' >> $(UEFI_BUILD)/grub.cfg
	@printf '    sleep --interruptible 60\n}\n' >> $(UEFI_BUILD)/grub.cfg
	grub-mkstandalone -O x86_64-efi -o $(UEFI_BUILD)/GRUBX64.EFI \
	    --modules="part_gpt fat chain search echo sleep configfile normal" \
	    "boot/grub/grub.cfg=$(UEFI_BUILD)/grub.cfg"
	rm -f $(BUILD)/uefi-grub.img
	dd if=/dev/zero of=$(BUILD)/uefi-grub.img bs=1M count=64 status=none
	printf 'label: gpt\nstart=2048, size=126976, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name="EFI System"\n' \
	    | sfdisk --quiet $(BUILD)/uefi-grub.img
	mformat -i $(BUILD)/uefi-grub.img@@1048576 -F ::
	mmd -i $(BUILD)/uefi-grub.img@@1048576 ::/EFI
	mmd -i $(BUILD)/uefi-grub.img@@1048576 ::/EFI/BOOT
	mcopy -i $(BUILD)/uefi-grub.img@@1048576 $(UEFI_BUILD)/GRUBX64.EFI ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i $(BUILD)/uefi-grub.img@@1048576 $(UEFI_BUILD)/BOOTX64.EFI ::/EFI/BOOT/XOSLDR.EFI
	mcopy -i $(BUILD)/uefi-grub.img@@1048576 $(BUILD)/kernel.bin ::/kernel.bin
	@echo "  $(BUILD)/uefi-grub.img : GRUB as BOOTX64.EFI, ours as XOSLDR.EFI"

run-uefi: $(ESP)
	cp $(OVMF_VARS_SRC) $(UEFI_BUILD)/OVMF_VARS.fd
	$(QEMU_X64) \
	    -drive if=pflash,format=raw,unit=0,readonly=on,file=$(OVMF_CODE) \
	    -drive if=pflash,format=raw,unit=1,file=$(UEFI_BUILD)/OVMF_VARS.fd \
	    -drive file=$(ESP),format=raw,if=ide \
	    -m 256 -net none -serial stdio

QEMU_X64 := qemu-system-x86_64

clean:
	rm -rf $(BUILD)

# Header dependencies discovered by the compiler on the previous build. The
# leading dash keeps the first build, when none of these exist yet, quiet.
-include $(C_OBJECTS:.o=.d)
