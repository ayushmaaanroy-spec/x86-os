/*
 * isr.c what happens after the CPU takes an interrupt. Two very different
 * things arrive through the same door.
 */

#include "isr.h"
#include "pic.h"
#include "cpu.h"
#include "console.h"

static const char *const exception_names[32] = {
    "divide error",
    "debug",
    "non-maskable interrupt",
    "breakpoint",
    "overflow",
    "bound range exceeded",
    "invalid opcode",
    "device not available",
    "double fault",
    "coprocessor segment overrun",
    "invalid TSS",
    "segment not present",
    "stack-segment fault",
    "general protection fault",
    "page fault",
    "reserved",
    "x87 floating-point exception",
    "alignment check",
    "machine check",
    "SIMD floating-point exception",
    "virtualisation exception",
    "control protection exception",
    "reserved", "reserved", "reserved", "reserved",
    "reserved", "reserved", "reserved",
    "VMM communication exception",
    "security exception",
    "reserved",
};

static irq_handler_fn irq_handlers[16];
static page_fault_fn  page_fault_handler;

void isr_set_page_fault_handler(page_fault_fn handler)
{
    page_fault_handler = handler;
}

void irq_install_handler(uint8_t irq, irq_handler_fn handler)
{
    if (irq < 16)
        irq_handlers[irq] = handler;
}

/*
 * Report everything known about the fault and stop. This is the whole
 * payoff of having an IDT.
 */
static __attribute__((noreturn)) void panic(struct registers *r)
{
    const char *name = (r->vector < 32) ? exception_names[r->vector] : "unknown";

    kputs("\n");
    kputs("=== KERNEL PANIC ================================================\n");
    kprintf("  exception %u: %s\n", r->vector, name);

    /* For most exceptions the error code is a selector plus flags describing
     * which table the CPU was consulting; for a page fault it is a bitfield. */
    kprintf("  error code 0x%08x\n", r->err_code);

    if (r->vector == 14)
        kprintf("  faulting address (cr2) 0x%08x\n", read_cr2());

    kputs("\n");
    kprintf("  eip 0x%08x  cs 0x%04x  eflags 0x%08x\n",
            r->eip, (unsigned)(r->cs & 0xFFFF), r->eflags);
    kprintf("  eax 0x%08x  ebx 0x%08x  ecx 0x%08x  edx 0x%08x\n",
            r->eax, r->ebx, r->ecx, r->edx);
    kprintf("  esi 0x%08x  edi 0x%08x  ebp 0x%08x  esp 0x%08x\n",
            r->esi, r->edi, r->ebp, r->esp_at_pusha);
    kprintf("  ds  0x%04x      cr0 0x%08x\n",
            (unsigned)(r->ds & 0xFFFF), read_cr0());
    kputs("=================================================================\n");
    kputs("halted.\n");

    halt_forever();
}

void isr_dispatch(struct registers *r)
{
    if (r->vector < 32) {
        /* int3 is the one exception that is not an error, it is how a
         * debugger, or this kernel's own self-test, asks to be noticed.
         * Returning from it resumes the instruction after the trap. */
        if (r->vector == 3) {
            kprintf("[int ] vector 3 (breakpoint) dispatched from eip 0x%08x\n",
                    r->eip);
            return;
        }

        /* A page fault is the one exception that is routinely *recoverable*:
         * the address may simply not be backed yet. If the memory manager can
         * satisfy it, IRET retries the faulting instruction and the code that
         * triggered it never knows anything happened. */
        if (r->vector == 14 && page_fault_handler &&
            page_fault_handler(read_cr2(), r->err_code, r))
            return;

        panic(r);
    }

    uint8_t irq = (uint8_t)(r->vector - PIC_VECTOR_BASE);

    /* A spurious interrupt was never really asserted, so acknowledging it would
     * clear a bit that was never set and desynchronise the controller. */
    if (pic_is_spurious(irq)) {
        if (irq == 15)
            pic_eoi(2);     /* the master still needs releasing for the slave */
        return;
    }

    if (irq < 16 && irq_handlers[irq])
        irq_handlers[irq](r);

    pic_eoi(irq);
}
