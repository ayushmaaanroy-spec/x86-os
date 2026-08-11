#ifndef KERNEL_IDT_H
#define KERNEL_IDT_H

#include "types.h"

#define IDT_ENTRIES 256

/* Build the interrupt descriptor table and load it with LIDT. Interrupts stay
 * disabled afterwards, the caller decides when it is safe to sti(). */
void idt_init(void);

#endif /* KERNEL_IDT_H */
