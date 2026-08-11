#ifndef KERNEL_PIC_H
#define KERNEL_PIC_H

#include "types.h"

#define PIC_VECTOR_BASE 0x20    /* IRQ 0 lands on vector 32 */

/* Reprogram the two 8259s so their IRQs arrive on vectors offset1..offset1+7
 * and offset2..offset2+7. All IRQs are left masked. */
void pic_remap(uint8_t offset1, uint8_t offset2);

void pic_unmask(uint8_t irq);
void pic_mask(uint8_t irq);
void pic_eoi(uint8_t irq);

/* True if the controller is not actually asserting this IRQ, i.e. it is a
 * spurious interrupt that must not be acknowledged. */
bool pic_is_spurious(uint8_t irq);

uint16_t pic_get_mask(void);

#endif /* KERNEL_PIC_H */
