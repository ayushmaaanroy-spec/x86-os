#ifndef KERNEL_FB_H
#define KERNEL_FB_H

#include "types.h"

/* Adopt the framebuffer the bootloader described, if there is one.
 * Returns true if a usable framebuffer console is now available. */
bool fb_init(void);

bool fb_available(void);

void fb_putc(char c);
void fb_write(const char *s);
void fb_clear(void);

/* Hold at each screenful and wait for a key, as vga.c does. Needed for the
 * same reason: a UEFI-only machine has no serial port to capture the report. */
void fb_set_paging(bool enable);

/*
 * Paint a small coloured square in the top-right corner. A progress marker
 * for a machine with no serial port: if the kernel dies before it can
 * print, the number of squares still says how far it got.
 */
void fb_marker(uint32_t index, uint32_t rgb);

#define FB_MARK_GREEN 0x0000FF00u
#define FB_MARK_AMBER 0x00FFC000u
#define FB_MARK_CYAN  0x0000FFFFu

uint32_t fb_width_chars(void);
uint32_t fb_height_chars(void);

#endif /* KERNEL_FB_H */
