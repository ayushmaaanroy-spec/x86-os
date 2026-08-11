/*
 * pic.c the pair of 8259 interrupt controllers. Out of reset the master
 * 8259 delivers its IRQs on vectors 0x08-0x0F.
 */

#include "pic.h"
#include "io.h"

#define PIC1_CMD    0x20
#define PIC1_DATA   0x21
#define PIC2_CMD    0xA0
#define PIC2_DATA   0xA1

#define ICW1_INIT   0x10
#define ICW1_ICW4   0x01    /* an ICW4 will follow */
#define ICW4_8086   0x01    /* 8086 mode rather than MCS-80/85 */

#define OCW2_EOI    0x20    /* non-specific end of interrupt */
#define OCW3_READ_ISR 0x0B  /* next read of the command port returns the ISR */

void pic_remap(uint8_t offset1, uint8_t offset2)
{
    /* ICW1: begin initialisation. The chip then expects exactly three more
     * writes to its data port, in a fixed order. */
    outb(PIC1_CMD, ICW1_INIT | ICW1_ICW4);  io_wait();
    outb(PIC2_CMD, ICW1_INIT | ICW1_ICW4);  io_wait();

    outb(PIC1_DATA, offset1);               io_wait();  /* ICW2: vector base */
    outb(PIC2_DATA, offset2);               io_wait();

    outb(PIC1_DATA, 0x04);                  io_wait();  /* ICW3: slave on IRQ2 */
    outb(PIC2_DATA, 0x02);                  io_wait();  /* ICW3: I am that slave */

    outb(PIC1_DATA, ICW4_8086);             io_wait();
    outb(PIC2_DATA, ICW4_8086);             io_wait();

    /* Mask everything. Devices get unmasked as drivers claim them, so a device
     * nobody is driving cannot wedge the machine with an unhandled interrupt. */
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);
}

void pic_unmask(uint8_t irq)
{
    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    uint8_t bit = (uint8_t)(irq < 8 ? irq : irq - 8);

    outb(port, (uint8_t)(inb(port) & ~(1u << bit)));

    /* Anything on the slave reaches the CPU through the master's IRQ2 line, so
     * that has to be open too or the slave is deaf no matter what. */
    if (irq >= 8)
        outb(PIC1_DATA, (uint8_t)(inb(PIC1_DATA) & ~(1u << 2)));
}

void pic_mask(uint8_t irq)
{
    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    uint8_t bit = (uint8_t)(irq < 8 ? irq : irq - 8);

    outb(port, (uint8_t)(inb(port) | (1u << bit)));
}

uint16_t pic_get_mask(void)
{
    return (uint16_t)(inb(PIC1_DATA) | ((uint16_t)inb(PIC2_DATA) << 8));
}

void pic_eoi(uint8_t irq)
{
    /* The slave's acknowledgement has to go to both chips: the master is still
     * holding the cascade line for it. */
    if (irq >= 8)
        outb(PIC2_CMD, OCW2_EOI);

    outb(PIC1_CMD, OCW2_EOI);
}

static uint16_t pic_read_isr(void)
{
    outb(PIC1_CMD, OCW3_READ_ISR);
    outb(PIC2_CMD, OCW3_READ_ISR);
    return (uint16_t)(inb(PIC1_CMD) | ((uint16_t)inb(PIC2_CMD) << 8));
}

bool pic_is_spurious(uint8_t irq)
{
    /*
     * Electrical noise on an IRQ line that goes away before the CPU gets
     * round to acknowledging it still produces an interrupt, the 8259 has
     * already committed, so it reports the lowest-priority line on that
     * chip (7 or 15). The in-service register tells the two cases apart: a
     * real interrupt sets the corresponding bit, a spurious one does not.
     */
    if (irq != 7 && irq != 15)
        return false;

    return (pic_read_isr() & (1u << irq)) == 0;
}
