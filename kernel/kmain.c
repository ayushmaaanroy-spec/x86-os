/*
 * kmain.c First C code that runs. Both bootloaders end up here.
 */

#include "types.h"
#include "cpu.h"
#include "console.h"
#include "serial.h"
#include "vga.h"
#include "idt.h"
#include "isr.h"
#include "pic.h"
#include "keyboard.h"
#include "pit.h"
#include "e820.h"
#include "pmm.h"
#include "paging.h"
#include "fb.h"
#include "bootinfo.h"

/* Section bounds emitted by linker.ld. Only their addresses are meaningful,
 * the objects themselves have no contents, which is why they are declared as
 * arrays and always used with & or as a decayed pointer. */
extern uint8_t __kernel_start[];
extern uint8_t __text_start[],   __text_end[];
extern uint8_t __rodata_start[], __rodata_end[];
extern uint8_t __data_start[],   __data_end[];
extern uint8_t __bss_start[],    __bss_end[];
extern uint8_t __kernel_end[];

/* Called from kernel/entry.asm. Declared here so the definition is checked
 * against a prototype, and so the diagnostics below can take its address. */
void kmain(void);

#define CR0_PE  (1u << 0)   /* protection enable  */
#define CR0_WP  (1u << 16)  /* write protect      */
#define CR0_PG  (1u << 31)  /* paging enable      */

static void print_banner(void)
{
    kputs("\n");
    kputs("================================================================\n");
    kputs("  x86-os : 32-bit protected mode kernel\n");
    kputs("  freestanding binary, no libc, no runtime, no host OS\n");
    kputs("================================================================\n\n");
}

static void report_cpu_state(void)
{
    uint32_t cr0 = read_cr0();

    kprintf("[cpu ] cr0    = 0x%08x  PE=%u WP=%u PG=%u\n",
            cr0,
            (cr0 & CR0_PE) ? 1u : 0u,
            (cr0 & CR0_WP) ? 1u : 0u,
            (cr0 & CR0_PG) ? 1u : 0u);

    kprintf("[cpu ] eflags = 0x%08x  IF=%u\n",
            read_eflags(),
            (read_eflags() & (1u << 9)) ? 1u : 0u);

    /* The low two bits of a selector are the requested privilege level and
     * bit 2 selects GDT vs LDT, so 0x08 is "GDT entry 1, ring 0". */
    kprintf("[cpu ] cs     = 0x%04x  (gdt[%u], ring %u)\n",
            (unsigned)read_cs(), (unsigned)read_cs() >> 3, (unsigned)read_cs() & 3);
    kprintf("[cpu ] ds     = 0x%04x  ss = 0x%04x\n",
            (unsigned)read_ds(), (unsigned)read_ss());

    if (!(cr0 & CR0_PE)) {
        /* Unreachable: 32-bit code cannot execute with PE clear. Printing it
         * anyway means a broken assumption shows up as output, not a hang. */
        kputs("[cpu ] !! PE is clear, protected mode was never entered\n");
    }
}

static void dump_gdt(void)
{
    struct dtr gdtr;
    read_gdtr(&gdtr);

    /* The limit is size - 1, so entry count is (limit + 1) / 8. */
    unsigned count = (unsigned)(gdtr.limit + 1) / sizeof(struct gdt_entry);

    kprintf("[gdt ] gdtr   = base 0x%08x  limit 0x%04x  (%u descriptors)\n",
            gdtr.base, (unsigned)gdtr.limit, count);

    const struct gdt_entry *table = (const struct gdt_entry *)(uintptr_t)gdtr.base;

    for (unsigned i = 0; i < count; i++) {
        const struct gdt_entry *e = &table[i];

        if (e->access == 0 && e->granularity == 0) {
            kprintf("[gdt ]   [%u] 0x%04x  null descriptor\n", i, i * 8);
            continue;
        }

        bool executable = (e->access & 0x08) != 0;

        kprintf("[gdt ]   [%u] 0x%04x  base 0x%08x  limit 0x%08x  %s  dpl %u\n",
                i,
                i * 8,
                gdt_entry_base(e),
                gdt_entry_limit(e),
                executable ? "code" : "data",
                (unsigned)((e->access >> 5) & 3));
    }
}

static void report_memory_layout(void)
{
    kprintf("[mem ] .text   %p .. %p  (%u bytes)\n",
            (void *)__text_start, (void *)__text_end,
            (uint32_t)(__text_end - __text_start));
    kprintf("[mem ] .rodata %p .. %p  (%u bytes)\n",
            (void *)__rodata_start, (void *)__rodata_end,
            (uint32_t)(__rodata_end - __rodata_start));
    kprintf("[mem ] .data   %p .. %p  (%u bytes)\n",
            (void *)__data_start, (void *)__data_end,
            (uint32_t)(__data_end - __data_start));
    kprintf("[mem ] .bss    %p .. %p  (%u bytes)\n",
            (void *)__bss_start, (void *)__bss_end,
            (uint32_t)(__bss_end - __bss_start));
    kprintf("[mem ] image   %p .. %p  (%u bytes resident)\n",
            (void *)__kernel_start, (void *)__kernel_end,
            (uint32_t)(__kernel_end - __kernel_start));
}

/* Confirm entry.asm actually cleared .bss. A zero-initialised global is a
 * language guarantee everywhere else; here it is a claim made by fourteen
 * lines of assembly, and it is worth checking. */
static uint8_t bss_probe[64];

static void verify_bss_cleared(void)
{
    for (size_t i = 0; i < sizeof(bss_probe); i++) {
        if (bss_probe[i] != 0) {
            kprintf("[bss ] FAIL: byte %u of the probe is 0x%02x, not zero\n",
                    (uint32_t)i, (unsigned)bss_probe[i]);
            return;
        }
    }
    kputs("[bss ] zeroed by the entry stub: OK\n");
}

/* A small self-test of the formatter, so a bug in kprintf shows up here rather
 * than corrupting some later diagnostic that is being trusted. */
static void exercise_printf(void)
{
    kputs("\n[test] kprintf conversions\n");
    kprintf("       %%d   signed    : %d %d %d\n", 0, -42, 2147483647);
    kprintf("       %%u   unsigned  : %u\n", 4294967295u);
    kprintf("       %%x   hex       : %x  %08x  %X\n", 0xdead, 0xbeef, 0xcafe);
    kprintf("       %%s   string    : [%s] [%10s] [%-10s]\n", "abc", "right", "left");
    kprintf("       %%c   char      : %c%c%c\n", 'o', 'k', '!');
    kprintf("       %%p   pointer   : %p\n", (void *)kmain);
}

static void setup_interrupts(void)
{
    idt_init();

    struct dtr idtr;
    read_idtr(&idtr);
    kprintf("[idt ] idtr   = base 0x%08x  limit 0x%04x  (%u vectors)\n",
            idtr.base, (unsigned)idtr.limit,
            (unsigned)((idtr.limit + 1) / 8));

    /* Out of reset the master 8259 delivers IRQs on vectors 8-15, which are
     * CPU exception vectors, a timer tick would be indistinguishable from a
     * double fault. Move them somewhere unclaimed before enabling anything. */
    pic_remap(PIC_VECTOR_BASE, PIC_VECTOR_BASE + 8);
    kprintf("[pic ] 8259 remapped: irq 0-15 -> vectors %u-%u\n",
            (unsigned)PIC_VECTOR_BASE, (unsigned)PIC_VECTOR_BASE + 15);

    keyboard_init();                /* irq 1 */
    serial_enable_interrupts();     /* irq 4, receive only; transmit stays polled */
    pit_init(100);                  /* irq 0 */

    kprintf("[pic ] irq mask = 0x%04x  (bit clear = enabled: 0 timer, 1 kbd, 4 com1)\n",
            (unsigned)pic_get_mask());
    kprintf("[pit ] channel 0 at %u Hz  (%u ms per tick)\n",
            pit_hz(), pit_ms_per_tick());

    sti();
    kprintf("[cpu ] interrupts enabled, eflags IF=%u\n",
            (unsigned)((read_eflags() >> 9) & 1));

    /* Prove the table actually dispatches, using the one vector that is not an
     * error: int3 returns to the instruction after it. If the IDT were wrong
     * this would triple fault instead, and the reboot would say nothing. */
    __asm__ volatile ("int3");

    /* Check the timer is not just firing, but firing at the rate it was told
     * to. A wrong divisor still produces ticks, just the wrong number of
     * them, which is invisible until something depends on the rate. */
    uint32_t expected = 250 / pit_ms_per_tick();
    uint32_t before = pit_ticks();
    pit_sleep_ms(250);
    uint32_t elapsed = pit_ticks() - before;

    kprintf("[pit ] slept 250 ms -> %u ticks (expected %u): %s\n",
            elapsed, expected,
            (elapsed >= expected && elapsed <= expected + 2) ? "OK" : "OFF RATE");
}

/* Address used to demonstrate the fault path. Deliberately nowhere near real
 * RAM: 3 GiB up, with no page table behind it, so the first touch must fault. */
#define DEMAND_TEST_ADDR 0xC0000000u
#define FOUR_MIB_STEP    0x00400000u

static void report_memory_map(void)
{
    uint32_t count = e820_count();
    const struct e820_entry *e = e820_entries();

    kprintf("[e820] %u regions reported by the firmware\n", count);

    for (uint32_t i = 0; i < count; i++) {
        uint64_t end = e[i].base + e[i].length;

        /* Printed as full 64-bit values. Truncating to 32 bits made a machine
         * with 16 GiB of RAM report regions that appeared to end before they
         * began, the allocator ignores memory above 4 GiB, but the map
         * should still describe it honestly. */
        kprintf("[e820]   0x%08x%08x..0x%08x%08x  %-12s %u KiB\n",
                (uint32_t)(e[i].base >> 32), (uint32_t)e[i].base,
                (uint32_t)((end - 1) >> 32), (uint32_t)(end - 1),
                e820_type_name(e[i].type),
                (uint32_t)(e[i].length >> 10));
    }
}

/* Report what pmm_init() and paging_init() already did. Split from the setup
 * itself because on a UEFI machine the console does not exist until after
 * paging has run, so the doing and the describing cannot be the same step. */
static void report_memory(void)
{
    report_memory_map();

    kprintf("[pmm ] %u frames of %u KiB (%u MiB usable), %u used, %u free\n",
            pmm_total_frames(), PAGE_SIZE / 1024,
            (pmm_total_frames() * (PAGE_SIZE / 1024)) / 1024,
            pmm_used_frames(), pmm_free_frames());

    kprintf("[pg  ] identity map built from %u page tables, cr3 = 0x%08x\n",
            paging_page_tables_used(), paging_cr3());

    uint32_t cr0 = read_cr0();
    kprintf("[pg  ] cr0 = 0x%08x  PG=%u WP=%u\n",
            cr0, (cr0 >> 31) & 1, (cr0 >> 16) & 1);

    const struct bootinfo *bi = (const struct bootinfo *)(uintptr_t)BOOTINFO_ADDR;
    if (bi->magic == BOOTINFO_MAGIC && (bi->flags & BOOTINFO_FLAG_FRAMEBUFFER)) {
        kprintf("[fb  ] %ux%u pitch %u  physical 0x%08x%08x\n",
                bi->fb_width, bi->fb_height, bi->fb_pitch,
                (uint32_t)(bi->fb_base >> 32), (uint32_t)bi->fb_base);
        kprintf("[fb  ] reachable at 0x%08x  (%s, pse36 %s)\n",
                paging_framebuffer_window(),
                bi->fb_base >= 0x100000000ULL ? "PSE-36 window" : "identity",
                paging_pse36_supported() ? "supported" : "ABSENT");
    }

    /* Confirm the identity map really is the identity, rather than merely
     * being present, a table built with the wrong shift still boots, it just
     * points everywhere except where it claims to. */
    uint32_t probe = (uint32_t)(uintptr_t)__kernel_start;
    kprintf("[pg  ] resolve(0x%08x) -> 0x%08x : %s\n",
            probe, paging_resolve(probe),
            paging_resolve(probe) == probe ? "identity OK" : "WRONG");

    /*
     * PSE-36 self-test. The framebuffer on real hardware sits above 4 GiB,
     * which a 32-bit page table entry cannot express, so the console
     * depends on a mechanism that QEMU's own framebuffer, sitting at
     * 0x80000000, never exercises.
     */
    const struct e820_entry *regions = e820_entries();
    uint64_t high_phys = 0;

    for (uint32_t i = 0; i < e820_count(); i++) {
        if (regions[i].type == E820_USABLE &&
            regions[i].base >= 0x100000000ULL &&
            regions[i].length >= 8 * 1024 * 1024) {
            high_phys = regions[i].base;
            break;
        }
    }

    if (high_phys == 0) {
        kprintf("[pse36] no RAM above 4 GiB here; mapping untested (pse36 %s)\n",
                paging_pse36_supported() ? "supported" : "ABSENT");
    } else {
        uint32_t virt = paging_map_high(high_phys, 4 * 1024 * 1024);

        if (virt == 0) {
            kprintf("[pse36] FAILED to map 0x%08x%08x\n",
                    (uint32_t)(high_phys >> 32), (uint32_t)high_phys);
        } else {
            volatile uint32_t *probe = (volatile uint32_t *)(uintptr_t)virt;
            probe[0] = 0x5E36C0DE;
            probe[1] = 0xA5A5A5A5;

            bool ok = (probe[0] == 0x5E36C0DE) && (probe[1] == 0xA5A5A5A5);

            kprintf("[pse36] phys 0x%08x%08x -> virt 0x%08x, read/write: %s\n",
                    (uint32_t)(high_phys >> 32), (uint32_t)high_phys, virt,
                    ok ? "OK" : "FAILED");
        }
    }

    /* Demand paging. The write below has no page behind it, so it faults; the
     * handler allocates a frame, maps it, and IRET retries the instruction.
     * From C's point of view the store simply worked. */
    /* Pick an address nothing else claimed rather than trusting a constant.
     * A fixed 0xC0000000 collided with the framebuffer on a machine with
     * enough RAM to push it there, and a "demand paging" test that quietly
     * writes over the console instead of faulting proves nothing. */
    uint32_t demand_addr = 0;
    for (uint32_t a = DEMAND_TEST_ADDR; a >= DEMAND_TEST_ADDR && a < 0xF0000000u;
         a += FOUR_MIB_STEP) {
        if (paging_resolve(a) == 0) {
            demand_addr = a;
            break;
        }
    }

    if (demand_addr == 0) {
        kputs("[pg  ] no unmapped address free for the demand-paging test\n");
    } else {
        paging_set_demand_region(demand_addr, PAGE_SIZE);

        volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)demand_addr;
        *p = 0xDEADBEEF;

        kprintf("[pg  ] demand-paged 0x%08x on first touch (%u fault), reads 0x%08x: %s\n",
                demand_addr, paging_faults_handled(), *p,
                (*p == 0xDEADBEEF && paging_faults_handled() == 1) ? "OK" : "FAILED");
    }
}

/* Idle without spinning. Checking then hlt'ing has a race: an interrupt in
 * between leaves the machine asleep with work already waiting. cli around the
 * check closes it, and "sti; hlt" closes the other end, since sti doesn't take
 * effect until after the instruction following it. That one instruction delay
 * exists for exactly this. */
static void idle(void)
{
    __asm__ volatile ("cli");

    if (keyboard_available() || serial_rx_ready()) {
        __asm__ volatile ("sti");
        return;
    }

    __asm__ volatile ("sti; hlt");
}

static void console_loop(void)
{
    /* Describe the machine actually in front of the user. This used to name
     * QEMU unconditionally, which read as nonsense on real hardware, where
     * there is usually no serial port and never a "QEMU window". */
    kputs("\n[main] input: PS/2 keyboard");
    if (serial_present())
        kputs(" or COM1 (serial console)");
    kputs("\n       enter shows uptime\n");
    kputs("kernel> ");

    for (;;) {
        char c;

        /* Both sources are interrupt-driven now, so there is nothing to poll
         * and the CPU can be left halted between keystrokes. */
        if (keyboard_available())
            c = keyboard_getc();
        else if (serial_rx_ready())
            c = serial_getc();
        else {
            idle();
            continue;
        }

        if (c == '\r' || c == '\n') {
            uint32_t ms = pit_uptime_ms();
            kprintf("\n[up   ] %u.%03u s\n", ms / 1000, ms % 1000);
            kputs("kernel> ");
        } else if (c == 0x7F || c == '\b') {
            kputs("\b \b");
        } else {
            kputc(c);
        }
    }
}

void kmain(void)
{
    /*
     * Memory management comes before the console, which is the opposite of
     * the obvious order and is forced by real hardware: this laptop's
     * framebuffer is at 0xFB00000000, a thousand gigabytes up, and no
     * 32-bit address reaches it until paging has built a PSE-36 window.
     * There is literally nowhere to print to until the page tables exist.
     */
    pmm_init();
    paging_init();

    /*
     * Which consoles exist depends entirely on how we were booted. A UEFI
     * machine hands over a framebuffer and typically has neither VGA text
     * mode nor a serial port; a BIOS machine has VGA text and usually a
     * UART, and left no framebuffer behind.
     */
    bool have_fb = fb_init();
    fb_marker(0, FB_MARK_GREEN);        /* framebuffer alive */

    if (!have_fb)
        vga_init();

    /* Bring the UART up early; where it exists it is the primary channel,
     * because unlike a screen its output can be captured and grepped. */
    int uart_status = serial_init();

    console_init(!have_fb, uart_status == 0, have_fb);

    /* With a working UART the whole report is captured on the host and the
     * 25-line screen does not matter. Without one the screen is all there is,
     * and 59 lines of boot report would scroll 34 of them away unread, so
     * hold the display at each page instead. */
    if (have_fb)
        fb_set_paging(uart_status != 0);
    else
        vga_set_paging(uart_status != 0);

    print_banner();

    kprintf("[boot] stage-1 handed control to the kernel at %p\n",
            (void *)__kernel_start);
    kprintf("[uart] COM1 @ 0x%03x  38400 8N1  presence probe: %s\n",
            (unsigned)COM1_BASE, uart_status == 0 ? "PASS" : "FAIL (no UART present)");

    /* State the port was in when the kernel first looked at it. Bit 0 tells us
     * whether the firmware left a received byte sitting in the register,
     * which is the difference between "the kernel dropped your input" and
     * "it never got that far". */
    uint8_t lsr = serial_inherited_lsr();
    kprintf("[uart] inherited lsr = 0x%02x  (rx-pending=%u overrun=%u)\n",
            (unsigned)lsr,
            (unsigned)(lsr & 0x01),
            (unsigned)((lsr >> 1) & 1));
    kputs("\n");

    /*
     * Interrupts first, before the long report rather than after it. The
     * report is 59 lines and the screen holds 25, so on a machine with no
     * serial port the pager has to hold each page, and it can only wait for
     * a keypress properly once IRQ1 and the timer are running.
     */
    fb_marker(1, FB_MARK_GREEN);        /* console up, banner printed */

    setup_interrupts();
    fb_marker(2, FB_MARK_GREEN);        /* IDT, PIC, timer, keyboard */
    kputs("\n");

    report_cpu_state();
    kputs("\n");

    dump_gdt();
    kputs("\n");

    report_memory_layout();
    verify_bss_cleared();
    kputs("\n");

    report_memory();
    fb_marker(3, FB_MARK_GREEN);        /* pmm + paging survived */

    exercise_printf();
    fb_marker(4, FB_MARK_CYAN);         /* fully booted */

    console_loop();             /* does not return */
}
