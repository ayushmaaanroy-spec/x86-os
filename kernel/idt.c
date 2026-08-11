/*
 * idt.c the interrupt descriptor table. The IDT is what turns a CPU fault
 * or a device IRQ into a call into our code.
 */

#include "idt.h"
#include "cpu.h"

/* Addresses of the 48 assembly stubs, exported by isr_stubs.asm. */
extern void *isr_stub_table[];

/* One IDT gate. Like a GDT descriptor, the handler address arrives split in
 * two, a layout inherited from the 80286, where it did not have to be. */
struct idt_entry {
    uint16_t offset_low;    /* handler address, bits 0:15                     */
    uint16_t selector;      /* code segment the handler runs under            */
    uint8_t  zero;
    uint8_t  type_attr;     /* P | DPL(2) | 0 | gate type(4)                  */
    uint16_t offset_high;   /* handler address, bits 16:31                    */
} __attribute__((packed));

/*
 * Present, ring 0, 32-bit interrupt gate. Interrupt gate rather than trap
 * gate: it clears IF on entry, so a handler is not immediately re-entered
 * by the next interrupt.
 */
#define GATE_INTERRUPT_32   0x8E

#define KERNEL_CODE_SELECTOR 0x08   /* gdt[1], set up by the bootloader */

static struct idt_entry idt[IDT_ENTRIES];
static struct dtr idtr;

static void idt_set_gate(uint8_t vector, uint32_t handler)
{
    idt[vector].offset_low  = (uint16_t)(handler & 0xFFFF);
    idt[vector].offset_high = (uint16_t)((handler >> 16) & 0xFFFF);
    idt[vector].selector    = KERNEL_CODE_SELECTOR;
    idt[vector].zero        = 0;
    idt[vector].type_attr   = GATE_INTERRUPT_32;
}

void idt_init(void)
{
    /* Vectors 48-255 are left as zeros, i.e. not present. Taking one of those
     * raises a general protection fault, which vector 13 reports properly,
     * strictly better than jumping to whatever address happened to be there. */
    for (size_t i = 0; i < IDT_ENTRIES; i++)
        idt_set_gate((uint8_t)i, 0);

    for (size_t i = 0; i < 48; i++)
        idt_set_gate((uint8_t)i, (uint32_t)(uintptr_t)isr_stub_table[i]);

    /* Re-mark the unused vectors as absent; the loop above made them present
     * with a null handler, which would jump to address 0 instead of faulting. */
    for (size_t i = 48; i < IDT_ENTRIES; i++)
        idt[i].type_attr = 0;

    idtr.limit = (uint16_t)(sizeof(idt) - 1);
    idtr.base  = (uint32_t)(uintptr_t)idt;

    __asm__ volatile ("lidt %0" : : "m"(idtr));
}
