/*
 * vga.c text-mode console on the VGA framebuffer. The BIOS leaves the
 * adapter in 80x25 colour text mode with its framebuffer mapped at physical
 * 0xB8000.
 */

#include "vga.h"
#include "keyboard.h"
#include "io.h"

#define VGA_WIDTH   80
#define VGA_HEIGHT  25
#define VGA_MEMORY  ((volatile uint16_t *)0x000B8000)

/* CRT controller: write a register index to the address port, then read or
 * write its value through the data port. */
#define CRTC_ADDR   0x3D4
#define CRTC_DATA   0x3D5
#define CRTC_CURSOR_HI 0x0E
#define CRTC_CURSOR_LO 0x0F

static uint8_t attribute = 0x07;    /* light grey on black */
static size_t  cursor_row;
static size_t  cursor_col;

static bool   paging_enabled;
static size_t lines_since_pause;
static bool   in_pause;             /* guards against re-entering the pager */

static inline uint16_t cell(char c, uint8_t attr)
{
    return (uint16_t)((uint8_t)c) | ((uint16_t)attr << 8);
}

/* The blinking hardware cursor is separate from where we happen to be writing;
 * it has to be moved explicitly or it stays where the BIOS left it. */
static void update_hw_cursor(void)
{
    uint16_t pos = (uint16_t)(cursor_row * VGA_WIDTH + cursor_col);

    outb(CRTC_ADDR, CRTC_CURSOR_LO);
    outb(CRTC_DATA, (uint8_t)(pos & 0xFF));
    outb(CRTC_ADDR, CRTC_CURSOR_HI);
    outb(CRTC_DATA, (uint8_t)((pos >> 8) & 0xFF));
}

void vga_set_color(enum vga_color fg, enum vga_color bg)
{
    attribute = (uint8_t)(((uint8_t)bg << 4) | ((uint8_t)fg & 0x0F));
}

void vga_clear(void)
{
    for (size_t i = 0; i < VGA_WIDTH * VGA_HEIGHT; i++)
        VGA_MEMORY[i] = cell(' ', attribute);

    cursor_row = 0;
    cursor_col = 0;
    update_hw_cursor();
}

void vga_init(void)
{
    vga_set_color(VGA_LIGHT_GREY, VGA_BLACK);
    vga_clear();
}

/* Copy every row up one and blank the last. There is no hardware scroll to
 * lean on in text mode without reprogramming the CRTC start address. */
static void scroll(void)
{
    for (size_t row = 1; row < VGA_HEIGHT; row++)
        for (size_t col = 0; col < VGA_WIDTH; col++)
            VGA_MEMORY[(row - 1) * VGA_WIDTH + col] = VGA_MEMORY[row * VGA_WIDTH + col];

    for (size_t col = 0; col < VGA_WIDTH; col++)
        VGA_MEMORY[(VGA_HEIGHT - 1) * VGA_WIDTH + col] = cell(' ', attribute);

    cursor_row = VGA_HEIGHT - 1;
}

void vga_set_paging(bool enable)
{
    paging_enabled = enable;
    lines_since_pause = 0;
}

/* Hold the screen at the bottom of a page until a key is pressed, then wipe
 * the prompt so the finished report reads as if it were never there. */
static void pause_for_key(void)
{
    in_pause = true;

    vga_write("-- more --");

    keyboard_wait_any();

    for (size_t col = 0; col < VGA_WIDTH; col++)
        VGA_MEMORY[cursor_row * VGA_WIDTH + col] = cell(' ', attribute);

    cursor_col = 0;
    update_hw_cursor();

    lines_since_pause = 0;
    in_pause = false;
}

static void newline(void)
{
    cursor_col = 0;
    if (++cursor_row >= VGA_HEIGHT)
        scroll();

    /* Pause one line short of a full screen, so the prompt itself does not
     * push the top line off before it has been read. */
    if (paging_enabled && !in_pause && ++lines_since_pause >= VGA_HEIGHT - 1)
        pause_for_key();
}

void vga_putc(char c)
{
    switch (c) {
    case '\n':
        newline();
        break;

    case '\r':
        cursor_col = 0;
        break;

    case '\t':
        do {
            vga_putc(' ');
        } while (cursor_col % 8 != 0);
        break;

    case '\b':
        if (cursor_col > 0) {
            cursor_col--;
            VGA_MEMORY[cursor_row * VGA_WIDTH + cursor_col] = cell(' ', attribute);
        }
        break;

    default:
        VGA_MEMORY[cursor_row * VGA_WIDTH + cursor_col] = cell(c, attribute);
        if (++cursor_col >= VGA_WIDTH)
            newline();
        break;
    }

    update_hw_cursor();
}

void vga_write(const char *s)
{
    while (*s)
        vga_putc(*s++);
}
