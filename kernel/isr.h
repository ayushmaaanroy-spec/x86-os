#ifndef KERNEL_ISR_H
#define KERNEL_ISR_H

#include "types.h"

/*
 * The stack frame isr_common builds, in memory order. The layout is not a
 * design choice, it is dictated by the order things were pushed, which the
 * assembly and this struct have to agree on exactly.
 */
struct registers {
    uint32_t ds;                                        /* pushed by isr_common */
    uint32_t edi, esi, ebp, esp_at_pusha, ebx, edx, ecx, eax;  /* pusha        */
    uint32_t vector;                                    /* pushed by the stub   */
    uint32_t err_code;                                  /* stub, or the CPU     */
    uint32_t eip, cs, eflags;                           /* pushed by the CPU    */
};

typedef void (*irq_handler_fn)(struct registers *regs);

/* Page fault hook. Returns true if the fault was resolved and the faulting
 * instruction should be retried, false to let it panic. */
typedef bool (*page_fault_fn)(uint32_t cr2, uint32_t err_code,
                              struct registers *regs);

void isr_set_page_fault_handler(page_fault_fn handler);

/* Register a handler for a hardware IRQ (0-15). The dispatcher acknowledges
 * the interrupt controller afterwards, so handlers must not send an EOI. */
void irq_install_handler(uint8_t irq, irq_handler_fn handler);

/* Called from isr_common. Not for direct use. */
void isr_dispatch(struct registers *regs);

#endif /* KERNEL_ISR_H */
