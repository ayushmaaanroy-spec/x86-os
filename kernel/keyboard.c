/*
 * keyboard.c PS/2 keyboard on IRQ1. The controller doesn't give you
 * characters, it gives you scancodes: one when a key goes down, another
 * when it comes back up.
 */

#include "keyboard.h"
#include "isr.h"
#include "pic.h"
#include "pit.h"
#include "cpu.h"
#include "io.h"

#define PS2_DATA    0x60
#define PS2_STATUS  0x64
#define PS2_STATUS_OUTPUT_FULL 0x01

#define SC_RELEASED     0x80    /* set in the scancode when a key is let go */
#define SC_EXTENDED     0xE0    /* prefix: the next byte is an extended key */

#define SC_LEFT_SHIFT   0x2A
#define SC_RIGHT_SHIFT  0x36
#define SC_CAPS_LOCK    0x3A
#define SC_LEFT_CTRL    0x1D
#define SC_LEFT_ALT     0x38

#define KB_BUFFER_SIZE  64      /* must be a power of two */

static const char keymap[128] = {
    [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4', [0x06] = '5',
    [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9', [0x0B] = '0',
    [0x0C] = '-', [0x0D] = '=', [0x0E] = '\b', [0x0F] = '\t',
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',
    [0x15] = 'y', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
    [0x1A] = '[', [0x1B] = ']', [0x1C] = '\n',
    [0x1E] = 'a', [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g',
    [0x23] = 'h', [0x24] = 'j', [0x25] = 'k', [0x26] = 'l',
    [0x27] = ';', [0x28] = '\'', [0x29] = '`', [0x2B] = '\\',
    [0x2C] = 'z', [0x2D] = 'x', [0x2E] = 'c', [0x2F] = 'v', [0x30] = 'b',
    [0x31] = 'n', [0x32] = 'm',
    [0x33] = ',', [0x34] = '.', [0x35] = '/', [0x37] = '*', [0x39] = ' ',
};

static const char keymap_shifted[128] = {
    [0x02] = '!', [0x03] = '@', [0x04] = '#', [0x05] = '$', [0x06] = '%',
    [0x07] = '^', [0x08] = '&', [0x09] = '*', [0x0A] = '(', [0x0B] = ')',
    [0x0C] = '_', [0x0D] = '+', [0x0E] = '\b', [0x0F] = '\t',
    [0x10] = 'Q', [0x11] = 'W', [0x12] = 'E', [0x13] = 'R', [0x14] = 'T',
    [0x15] = 'Y', [0x16] = 'U', [0x17] = 'I', [0x18] = 'O', [0x19] = 'P',
    [0x1A] = '{', [0x1B] = '}', [0x1C] = '\n',
    [0x1E] = 'A', [0x1F] = 'S', [0x20] = 'D', [0x21] = 'F', [0x22] = 'G',
    [0x23] = 'H', [0x24] = 'J', [0x25] = 'K', [0x26] = 'L',
    [0x27] = ':', [0x28] = '"', [0x29] = '~', [0x2B] = '|',
    [0x2C] = 'Z', [0x2D] = 'X', [0x2E] = 'C', [0x2F] = 'V', [0x30] = 'B',
    [0x31] = 'N', [0x32] = 'M',
    [0x33] = '<', [0x34] = '>', [0x35] = '?', [0x37] = '*', [0x39] = ' ',
};

/* Modifier state has to persist between interrupts: the scancode for 'a' is
 * identical whether or not shift is being held. */
static volatile bool shift_held;
static volatile bool caps_locked;
static volatile bool expecting_extended;

/* Single-producer (the IRQ) single-consumer (the kernel) ring. With only one
 * writer and one reader, and each touching a different index, no locking is
 * needed, which matters, because the producer runs in interrupt context. */
static volatile char ring[KB_BUFFER_SIZE];
static volatile uint32_t ring_head;
static volatile uint32_t ring_tail;

static volatile uint32_t scancodes_seen;

static void ring_push(char c)
{
    uint32_t next = (ring_head + 1) % KB_BUFFER_SIZE;

    if (next == ring_tail)
        return;             /* full: drop, rather than overwrite unread input */

    ring[ring_head] = c;
    ring_head = next;
}

static void decode(uint8_t scancode)
{
    if (scancode == SC_EXTENDED) {
        expecting_extended = true;
        return;
    }

    bool released = (scancode & SC_RELEASED) != 0;
    uint8_t key = scancode & 0x7F;

    if (expecting_extended) {
        /* Arrows, right ctrl/alt, keypad enter and friends. They share
         * scancodes with the unextended keys, so they have to be dropped
         * rather than decoded through the same table. */
        expecting_extended = false;
        return;
    }

    if (key == SC_LEFT_SHIFT || key == SC_RIGHT_SHIFT) {
        shift_held = !released;
        return;
    }

    if (key == SC_CAPS_LOCK) {
        if (!released)                  /* latch on press, ignore the release */
            caps_locked = !caps_locked;
        return;
    }

    if (released || key == SC_LEFT_CTRL || key == SC_LEFT_ALT)
        return;

    char c = shift_held ? keymap_shifted[key] : keymap[key];
    if (c == 0)
        return;

    /* Caps lock inverts the shift state, but only for letters, it must not
     * turn '1' into '!'. */
    if (caps_locked) {
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        else if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    }

    ring_push(c);
}

static void keyboard_irq(struct registers *regs)
{
    (void)regs;

    /* The byte has to be read even if it is going to be discarded: the
     * controller will not raise another interrupt until its output buffer is
     * drained, so skipping this read wedges the keyboard permanently. */
    uint8_t scancode = inb(PS2_DATA);

    scancodes_seen++;
    decode(scancode);
}

void keyboard_init(void)
{
    /* Discard anything the firmware left in the output buffer, for the same
     * reason: a byte sitting there means no further interrupts. */
    int guard = 16;
    while ((inb(PS2_STATUS) & PS2_STATUS_OUTPUT_FULL) && guard-- > 0)
        (void)inb(PS2_DATA);

    irq_install_handler(1, keyboard_irq);
    pic_unmask(1);
}

bool keyboard_available(void)
{
    return ring_head != ring_tail;
}

char keyboard_getc(void)
{
    if (ring_head == ring_tail)
        return 0;

    char c = ring[ring_tail];
    ring_tail = (ring_tail + 1) % KB_BUFFER_SIZE;
    return c;
}

uint32_t keyboard_scancode_count(void)
{
    return scancodes_seen;
}

/* How long to wait at a pause before giving up and carrying on. A machine
 * whose keyboard never reports, no legacy USB emulation, say, should print
 * its boot report slowly, not appear to have hung. */
#define WAIT_TIMEOUT_MS   15000
#define WAIT_SPIN_LIMIT   5000000u      /* used only when no clock exists yet */

void keyboard_wait_any(void)
{
    /* Drop anything already buffered, so a keystroke typed earlier cannot
     * satisfy, and instantly skip, the pause the caller just asked for. */
    while (keyboard_available())
        (void)keyboard_getc();

    bool interrupts_on = (read_eflags() & (1u << 9)) != 0;

    /* Two different ways in, depending on how far the kernel has booted. With
     * interrupts running the IRQ handler owns port 0x60, so reading it here
     * would race the handler for the same byte; wait on its buffer instead.
     * Before that, nothing else is looking, so poll the controller directly. */
    bool have_clock = interrupts_on && pit_hz() != 0;
    uint32_t deadline = 0;
    if (have_clock)
        deadline = pit_ticks() + (WAIT_TIMEOUT_MS / pit_ms_per_tick());

    uint32_t spins = 0;

    for (;;) {
        if (interrupts_on) {
            if (keyboard_available()) {
                (void)keyboard_getc();
                return;
            }
        } else if (inb(PS2_STATUS) & PS2_STATUS_OUTPUT_FULL) {
            uint8_t scancode = inb(PS2_DATA);
            if (!(scancode & SC_RELEASED))
                return;             /* a key went down */
        }

        if (have_clock) {
            if ((int32_t)(pit_ticks() - deadline) >= 0)
                return;
        } else if (++spins > WAIT_SPIN_LIMIT) {
            return;
        }
    }
}
