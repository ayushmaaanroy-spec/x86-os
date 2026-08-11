#ifndef KERNEL_PIT_H
#define KERNEL_PIT_H

#include "types.h"

/* Programme channel 0 of the 8253/8254 to fire IRQ0 at roughly `hz` and start
 * counting. Requires an IDT and a remapped PIC. */
void pit_init(uint32_t hz);

uint32_t pit_ticks(void);
uint32_t pit_hz(void);
uint32_t pit_ms_per_tick(void);
uint32_t pit_uptime_ms(void);

/* Block for at least `ms`, halting between ticks rather than spinning.
 * Deadlocks if interrupts are disabled, there would be nothing to wake it. */
void pit_sleep_ms(uint32_t ms);

#endif /* KERNEL_PIT_H */
