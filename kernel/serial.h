#ifndef KERNEL_SERIAL_H
#define KERNEL_SERIAL_H

#include "types.h"

#define COM1_BASE 0x3F8
#define COM2_BASE 0x2F8

/* Configure COM1 for 38400 baud, 8 data bits, no parity, 1 stop bit.
 * Returns 0 on success, -1 if the presence probe found no UART. */
int  serial_init(void);

void serial_putc(char c);
void serial_write(const char *s);

/* COM1's line status register as the firmware left it, sampled before the
 * kernel wrote to the port. Bit 0 set means a byte was already waiting. */
uint8_t serial_inherited_lsr(void);

/* Move receive onto IRQ4. Call with interrupts still disabled, after the IDT
 * and the PIC are up. Transmit stays polled, output during a panic must not
 * depend on interrupt delivery still working. */
void serial_enable_interrupts(void);

/* True if a UART was actually found at COM1. Most modern laptops have none. */
bool serial_present(void);

bool serial_rx_ready(void);

/* Next buffered byte, or 0 if none. Does not block: the buffer is filled from
 * interrupt context, so spinning here with interrupts off would deadlock. */
char serial_getc(void);

#endif /* KERNEL_SERIAL_H */
