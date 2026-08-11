#ifndef KERNEL_KEYBOARD_H
#define KERNEL_KEYBOARD_H

#include "types.h"

/* Drain the controller, hook IRQ1 and unmask it. Requires idt_init() and
 * pic_remap() to have run already. */
void keyboard_init(void);

bool keyboard_available(void);

/* Next decoded character, or 0 if the buffer is empty. Does not block,
 * the buffer is filled from interrupt context, so a spin here would deadlock
 * if interrupts were ever disabled by the caller. */
char keyboard_getc(void);

/* Number of scancodes seen since boot, including ones that decoded to nothing
 * (modifiers, key releases). Useful for telling "no keys pressed" apart from
 * "keys pressed but decoding is broken". */
uint32_t keyboard_scancode_count(void);

/* Block until a key goes down, then return. Works both before interrupts are
 * running (by polling the 8042 directly) and after (by waiting on the buffer
 * the IRQ handler fills). Gives up after a timeout rather than hanging a
 * machine whose keyboard never reports. */
void keyboard_wait_any(void);

#endif /* KERNEL_KEYBOARD_H */
