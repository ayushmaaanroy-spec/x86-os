/*
 * fb.c text console on a linear framebuffer. UEFI-only machines have no VGA
 * text mode.
 */

#include "fb.h"
#include "bootinfo.h"
#include "paging.h"
#include "font8x16.h"
#include "keyboard.h"

#define FG_COLOUR 0x00C8C8C8u   /* light grey */
#define BG_COLOUR 0x00000000u

static volatile uint32_t *framebuffer;
static uint32_t fb_pitch;       /* pixels per scanline, not bytes, not width */
static uint32_t fb_w, fb_h;
static bool     swap_rb;        /* true when the firmware reports RGBX       */

static uint32_t cols, rows;
static uint32_t cur_col, cur_row;
static bool     ready;

static bool     paged;
static uint32_t lines_since_pause;
static bool     in_pause;

static void repaint_markers(void);   /* defined below; scroll() needs it */

static inline uint32_t encode(uint32_t rgb)
{
    if (!swap_rb)
        return rgb;

    /* The framebuffer is BGRX or RGBX depending on the firmware; storing the
     * wrong one produces a readable but wrongly-coloured console, which is a
     * uniquely annoying bug to notice. */
    return ((rgb & 0x00FF0000u) >> 16) | (rgb & 0x0000FF00u) | ((rgb & 0x000000FFu) << 16);
}

bool fb_init(void)
{
    const struct bootinfo *bi = (const struct bootinfo *)(uintptr_t)BOOTINFO_ADDR;

    /* No bootloader left anything here, the BIOS path, where VGA text works
     * and this console is not wanted. */
    if (bi->magic != BOOTINFO_MAGIC)
        return false;
    if (!(bi->flags & BOOTINFO_FLAG_FRAMEBUFFER))
        return false;
    if (bi->fb_base == 0 || bi->fb_width == 0 || bi->fb_height == 0)
        return false;

    /*
     * The address to write is whatever paging made the framebuffer
     * reachable at, identical to the physical address when it is below 4
     * GiB, and a PSE-36 window when it is not. This is why fb_init() now
     * runs *after* paging_init(): on a machine whose framebuffer sits above
     * 4 GiB there is no address that works before the mapping exists.
     */
    uint32_t window = paging_framebuffer_window();
    if (window == 0)
        return false;

    framebuffer = (volatile uint32_t *)(uintptr_t)window;
    fb_pitch = bi->fb_pitch;
    fb_w = bi->fb_width;
    fb_h = bi->fb_height;
    swap_rb = (bi->fb_pixel_format == BOOTINFO_PIXEL_RGBX);

    cols = fb_w / FONT_WIDTH;
    rows = fb_h / FONT_HEIGHT;
    if (cols == 0 || rows == 0)
        return false;

    ready = true;
    fb_clear();
    return true;
}

bool fb_available(void) { return ready; }
uint32_t fb_width_chars(void)  { return cols; }
uint32_t fb_height_chars(void) { return rows; }

void fb_clear(void)
{
    if (!ready)
        return;

    uint32_t bg = encode(BG_COLOUR);
    for (uint32_t y = 0; y < fb_h; y++)
        for (uint32_t x = 0; x < fb_w; x++)
            framebuffer[y * fb_pitch + x] = bg;

    cur_col = 0;
    cur_row = 0;
}

static void draw_glyph(char c, uint32_t col, uint32_t row)
{
    uint8_t ch = (uint8_t)c;
    if (ch >= 128)
        ch = '?';

    const uint8_t *glyph = font8x16[ch];
    uint32_t fg = encode(FG_COLOUR);
    uint32_t bg = encode(BG_COLOUR);

    uint32_t ox = col * FONT_WIDTH;
    uint32_t oy = row * FONT_HEIGHT;

    for (uint32_t y = 0; y < FONT_HEIGHT; y++) {
        uint8_t bits = glyph[y];
        for (uint32_t x = 0; x < FONT_WIDTH; x++) {
            /* Bit 7 is the leftmost pixel. */
            bool on = (bits & (0x80u >> x)) != 0;
            framebuffer[(oy + y) * fb_pitch + (ox + x)] = on ? fg : bg;
        }
    }
}

/* Copy every text row up one. This is a memmove of most of the screen for each
 * line, the price of having no hardware that understands rows of text. */
static void scroll(void)
{
    uint32_t line_pixels = FONT_HEIGHT * fb_pitch;
    uint32_t visible = rows * FONT_HEIGHT;

    for (uint32_t y = 0; y + FONT_HEIGHT < visible; y++) {
        volatile uint32_t *dst = &framebuffer[y * fb_pitch];
        volatile uint32_t *src = &framebuffer[(y + FONT_HEIGHT) * fb_pitch];
        for (uint32_t x = 0; x < fb_w; x++)
            dst[x] = src[x];
    }

    uint32_t bg = encode(BG_COLOUR);
    for (uint32_t y = visible - FONT_HEIGHT; y < visible; y++)
        for (uint32_t x = 0; x < fb_w; x++)
            framebuffer[y * fb_pitch + x] = bg;

    (void)line_pixels;
    cur_row = rows - 1;

    repaint_markers();
}

#define FB_MAX_MARKERS 8

static uint32_t marker_colour[FB_MAX_MARKERS];
static bool     marker_set[FB_MAX_MARKERS];

static void paint_marker(uint32_t index)
{
    const uint32_t size = 12, gap = 4;
    uint32_t step = size + gap;

    if ((index + 1) * step >= fb_w)
        return;

    uint32_t x0 = fb_w - (index + 1) * step;
    uint32_t colour = encode(marker_colour[index]);

    for (uint32_t y = 0; y < size; y++)
        for (uint32_t x = 0; x < size; x++)
            framebuffer[(y + gap) * fb_pitch + (x0 + x)] = colour;
}

/* Repainted after every scroll. Without this the markers slide off the top and
 * a late crash looks exactly like an early one, which is the opposite of what
 * a progress indicator is for. */
static void repaint_markers(void)
{
    for (uint32_t i = 0; i < FB_MAX_MARKERS; i++)
        if (marker_set[i])
            paint_marker(i);
}

void fb_marker(uint32_t index, uint32_t rgb)
{
    if (!ready || index >= FB_MAX_MARKERS)
        return;

    marker_colour[index] = rgb;
    marker_set[index] = true;
    paint_marker(index);
}

void fb_set_paging(bool enable)
{
    paged = enable;
    lines_since_pause = 0;
}

static void pause_for_key(void)
{
    in_pause = true;

    fb_write("-- more --");
    keyboard_wait_any();

    for (uint32_t x = 0; x < fb_w; x++)
        for (uint32_t y = 0; y < FONT_HEIGHT; y++)
            framebuffer[(cur_row * FONT_HEIGHT + y) * fb_pitch + x] = encode(BG_COLOUR);

    cur_col = 0;
    lines_since_pause = 0;
    in_pause = false;
}

static void newline(void)
{
    cur_col = 0;
    if (++cur_row >= rows)
        scroll();

    if (paged && !in_pause && ++lines_since_pause >= rows - 1)
        pause_for_key();
}

void fb_putc(char c)
{
    if (!ready)
        return;

    switch (c) {
    case '\n':
        newline();
        break;

    case '\r':
        cur_col = 0;
        break;

    case '\t':
        do {
            fb_putc(' ');
        } while (cur_col % 8 != 0);
        break;

    case '\b':
        if (cur_col > 0) {
            cur_col--;
            draw_glyph(' ', cur_col, cur_row);
        }
        break;

    default:
        if ((uint8_t)c < 32)
            break;
        draw_glyph(c, cur_col, cur_row);
        if (++cur_col >= cols)
            newline();
        break;
    }
}

void fb_write(const char *s)
{
    while (*s)
        fb_putc(*s++);
}
