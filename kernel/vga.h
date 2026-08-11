#ifndef KERNEL_VGA_H
#define KERNEL_VGA_H

#include "types.h"

enum vga_color {
    VGA_BLACK = 0,  VGA_BLUE,        VGA_GREEN,      VGA_CYAN,
    VGA_RED,        VGA_MAGENTA,     VGA_BROWN,      VGA_LIGHT_GREY,
    VGA_DARK_GREY,  VGA_LIGHT_BLUE,  VGA_LIGHT_GREEN, VGA_LIGHT_CYAN,
    VGA_LIGHT_RED,  VGA_LIGHT_MAGENTA, VGA_YELLOW,   VGA_WHITE
};

void vga_init(void);
void vga_clear(void);
void vga_set_color(enum vga_color fg, enum vga_color bg);
void vga_putc(char c);
void vga_write(const char *s);

/*
 * Stop after each screenful and wait for a key, like `more`. Only worth
 * enabling when the screen is the *only* output.
 */
void vga_set_paging(bool enable);

#endif /* KERNEL_VGA_H */
