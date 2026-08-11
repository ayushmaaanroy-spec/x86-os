/*
 * console.c printf for a machine with no C library. <stdarg.h> is a
 * freestanding header, so va_list and friends are available even here, they
 * are compiler intrinsics, not library code.
 */

#include "console.h"
#include "serial.h"
#include "vga.h"
#include "fb.h"

static bool sink_vga;
static bool sink_serial;
static bool sink_fb;

void console_init(bool use_vga, bool use_serial, bool use_fb)
{
    sink_vga = use_vga;
    sink_serial = use_serial;
    sink_fb = use_fb;
}

void kputc(char c)
{
    if (sink_serial)
        serial_putc(c);
    if (sink_vga)
        vga_putc(c);
    if (sink_fb)
        fb_putc(c);
}

void kputs(const char *s)
{
    while (*s)
        kputc(*s++);
}

/*
 *
 * ---------------------------------------------------------------------------
 * Integer conversion. Everything stays in 32-bit unsigned arithmetic on
 * purpose.
 */
static size_t utoa(char *buf, uint32_t value, uint32_t base, bool upper)
{
    static const char lower_digits[] = "0123456789abcdef";
    static const char upper_digits[] = "0123456789ABCDEF";

    const char *digits = upper ? upper_digits : lower_digits;
    char tmp[32];
    size_t n = 0;

    if (value == 0) {
        tmp[n++] = '0';
    } else {
        while (value != 0) {
            tmp[n++] = digits[value % base];
            value /= base;
        }
    }

    /* tmp holds the digits least-significant first; reverse into buf. */
    for (size_t i = 0; i < n; i++)
        buf[i] = tmp[n - 1 - i];

    buf[n] = '\0';
    return n;
}

static void emit_padded(putc_fn out, const char *s, size_t len,
                        int width, bool left_align, bool zero_pad)
{
    int pad = width - (int)len;

    if (pad > 0 && !left_align) {
        char fill = zero_pad ? '0' : ' ';
        while (pad-- > 0)
            out(fill);
    }

    for (size_t i = 0; i < len; i++)
        out(s[i]);

    while (pad-- > 0)          /* only reachable when left_align is set */
        out(' ');
}

void kvprintf(putc_fn out, const char *fmt, va_list ap)
{
    char buf[40];

    for (const char *p = fmt; *p != '\0'; p++) {
        if (*p != '%') {
            out(*p);
            continue;
        }

        p++;
        if (*p == '\0')
            break;

        /* flags */
        bool left_align = false;
        bool zero_pad   = false;
        for (;; p++) {
            if (*p == '-')      left_align = true;
            else if (*p == '0') zero_pad = true;
            else                break;
        }

        /* minimum field width */
        int width = 0;
        while (*p >= '0' && *p <= '9')
            width = width * 10 + (*p++ - '0');

        /* Accept and ignore the length modifiers; on i386 long is 32 bits, so
         * %ld and %d take the same argument and print identically. */
        while (*p == 'l' || *p == 'h' || *p == 'z')
            p++;

        switch (*p) {
        case 'c': {
            /* Anything narrower than int is promoted when passed varargs. */
            char c = (char)va_arg(ap, int);
            emit_padded(out, &c, 1, width, left_align, false);
            break;
        }

        case 's': {
            const char *s = va_arg(ap, const char *);
            if (s == NULL)
                s = "(null)";
            size_t len = 0;
            while (s[len])
                len++;
            emit_padded(out, s, len, width, left_align, false);
            break;
        }

        case 'd':
        case 'i': {
            int32_t value = va_arg(ap, int32_t);
            size_t len;
            if (value < 0) {
                /* Negate in unsigned space: -INT32_MIN overflows a signed int
                 * and is undefined, but the unsigned cast is well defined. */
                uint32_t magnitude = (uint32_t)0 - (uint32_t)value;
                buf[0] = '-';
                len = 1 + utoa(buf + 1, magnitude, 10, false);
            } else {
                len = utoa(buf, (uint32_t)value, 10, false);
            }
            emit_padded(out, buf, len, width, left_align, zero_pad);
            break;
        }

        case 'u': {
            size_t len = utoa(buf, va_arg(ap, uint32_t), 10, false);
            emit_padded(out, buf, len, width, left_align, zero_pad);
            break;
        }

        case 'x':
        case 'X': {
            size_t len = utoa(buf, va_arg(ap, uint32_t), 16, *p == 'X');
            emit_padded(out, buf, len, width, left_align, zero_pad);
            break;
        }

        case 'p': {
            uintptr_t value = (uintptr_t)va_arg(ap, void *);
            buf[0] = '0';
            buf[1] = 'x';
            size_t digits = utoa(buf + 2, (uint32_t)value, 16, false);
            /* Pointers always print as a full 32-bit word: 0x0001a2b3. */
            char padded[11];
            padded[0] = '0';
            padded[1] = 'x';
            for (size_t i = 0; i < 8 - digits; i++)
                padded[2 + i] = '0';
            for (size_t i = 0; i < digits; i++)
                padded[2 + (8 - digits) + i] = buf[2 + i];
            emit_padded(out, padded, 10, width, left_align, false);
            break;
        }

        case '%':
            out('%');
            break;

        default:
            /* Unknown conversion: echo it verbatim so the bug is visible in
             * the output instead of silently swallowing an argument. */
            out('%');
            out(*p);
            break;
        }
    }
}

void kprintf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    kvprintf(kputc, fmt, ap);
    va_end(ap);
}
