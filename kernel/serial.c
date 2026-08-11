/*
 * serial.c polled driver for the 16550 UART on COM1. This is the main way I
 * debug the kernel.
 */

#include "serial.h"
#include "isr.h"
#include "pic.h"
#include "io.h"

/* Register offsets from the port base. Several are context-dependent: the
 * meaning of offsets 0 and 1 changes with the DLAB bit in the line control
 * register, because the original 8250 had more registers than address lines. */
#define REG_DATA        0   /* DLAB=0: receive buffer / transmit holding      */
#define REG_IER         1   /* DLAB=0: interrupt enable                       */
#define REG_DIVISOR_LO  0   /* DLAB=1: baud rate divisor, low byte            */
#define REG_DIVISOR_HI  1   /* DLAB=1: baud rate divisor, high byte           */
#define REG_FCR         2   /* write: FIFO control                            */
#define REG_LCR         3   /* line control (word length, parity, DLAB)       */
#define REG_MCR         4   /* modem control                                  */
#define REG_LSR         5   /* line status                                    */
#define REG_SCRATCH     7   /* scratch: no hardware effect, readable/writable */

#define IER_RX_AVAILABLE 0x01   /* interrupt when a byte has been received    */

#define LCR_8N1         0x03    /* 8 data bits, no parity, 1 stop bit         */
#define LCR_DLAB        0x80    /* remap offsets 0-1 to the divisor latch     */

/* Documented for reference only, see serial_init() for why this driver never
 * writes FCR. */
#define FCR_ENABLE      0x01
#define FCR_CLEAR_RX    0x02
#define FCR_CLEAR_TX    0x04
#define FCR_TRIGGER_14  0xC0

#define MCR_DTR         0x01
#define MCR_RTS         0x02
#define MCR_OUT2        0x08    /* gates the UART's IRQ line on a PC          */
#define MCR_LOOPBACK    0x10

#define LSR_DATA_READY  0x01
#define LSR_RX_ERROR    0x1E    /* overrun | parity | framing | break         */
#define LSR_THR_EMPTY   0x20    /* transmit holding register can take a byte  */

/* The UART is clocked at 1.8432 MHz and divides by 16 internally, so
 * baud = 115200 / divisor. Divisor 3 gives 38400, which every terminal and
 * emulator handles without argument. */
#define BAUD_DIVISOR    3

static uint16_t port_base = COM1_BASE;

/* Line status sampled before the kernel touches the port at all, i.e. exactly
 * as the firmware left it. Reading LSR is non-destructive. */
static uint8_t inherited_lsr;

/* Whether a UART was actually found. Every loop that polls a status bit has to
 * respect this: an absent device leaves the bus floating, reads come back as
 * 0xFF, and *every* status bit therefore looks permanently set, including
 * "a byte is waiting", which turns a drain loop into an infinite one. */
static bool uart_ok;

/* Received bytes, filled either by the IRQ4 handler or, before interrupts are
 * running, by the rescue in serial_init(). Single producer, single consumer,
 * each touching a different index, the one shape of ring that is safe without
 * a lock, which matters when the producer is an interrupt handler. */
#define RX_BUFFER_SIZE 128

static volatile char     rx_ring[RX_BUFFER_SIZE];
static volatile uint32_t rx_head;
static volatile uint32_t rx_tail;

static void rx_push(char c)
{
    uint32_t next = (rx_head + 1) % RX_BUFFER_SIZE;

    if (next == rx_tail)
        return;             /* full: drop, rather than overwrite unread input */

    rx_ring[rx_head] = c;
    rx_head = next;
}

static inline uint8_t reg_read(uint8_t offset)
{
    return inb((uint16_t)(port_base + offset));
}

static inline void reg_write(uint8_t offset, uint8_t value)
{
    outb((uint16_t)(port_base + offset), value);
}

/* Is there a UART here? Uses the scratch register, which has no hardware
 * effect, rather than loopback mode. Loopback cuts the receiver off from the
 * outside world while it's engaged, so probing with it eats incoming bytes. */
static bool uart_present(void)
{
    static const uint8_t patterns[] = { 0xAA, 0x55, 0x00, 0xFF };

    uint8_t saved = reg_read(REG_SCRATCH);
    bool present = true;

    for (size_t i = 0; i < sizeof(patterns); i++) {
        reg_write(REG_SCRATCH, patterns[i]);
        if (reg_read(REG_SCRATCH) != patterns[i]) {
            present = false;
            break;
        }
    }

    reg_write(REG_SCRATCH, saved);
    return present;
}

int serial_init(void)
{
    port_base = COM1_BASE;
    inherited_lsr = reg_read(REG_LSR);
    uart_ok = false;

    if (!uart_present())
        return -1;

    uart_ok = true;

    reg_write(REG_IER, 0x00);                   /* polled driver: no IRQs     */

    reg_write(REG_LCR, LCR_DLAB);               /* expose the divisor latch   */
    reg_write(REG_DIVISOR_LO, BAUD_DIVISOR & 0xFF);
    reg_write(REG_DIVISOR_HI, (BAUD_DIVISOR >> 8) & 0xFF);
    reg_write(REG_LCR, LCR_8N1);                /* latch closed, 8N1 framing  */

    /*
     * Deliberately no write to FCR anywhere in this driver. Enabling the
     * FIFO is not a neutral act: the 16550 resets both FIFOs whenever the
     * enable bit *changes state*, discarding whatever the receiver held,
     * and that reset unavoidably races with bytes arriving during init.
     */

    /* Collect anything already waiting. Skipped if the line shows a framing,
     * parity, overrun or break error: the divisor changed two instructions
     * ago, so a byte clocked in under the firmware's settings may be noise. */
    if (!(inherited_lsr & LSR_RX_ERROR)) {
        int guard = RX_BUFFER_SIZE;
        while ((reg_read(REG_LSR) & LSR_DATA_READY) && guard-- > 0)
            rx_push((char)reg_read(REG_DATA));
    }

    reg_write(REG_MCR, MCR_DTR | MCR_RTS | MCR_OUT2);   /* live */

    return 0;
}

uint8_t serial_inherited_lsr(void)
{
    return inherited_lsr;
}

static void wait_tx_ready(void)
{
    while (!(reg_read(REG_LSR) & LSR_THR_EMPTY))
        ;
}

void serial_putc(char c)
{
    /* Terminals want CRLF; the kernel emits bare LF like everything else. */
    if (c == '\n') {
        wait_tx_ready();
        reg_write(REG_DATA, '\r');
    }

    wait_tx_ready();
    reg_write(REG_DATA, (uint8_t)c);
}

void serial_write(const char *s)
{
    while (*s)
        serial_putc(*s++);
}

static void serial_irq(struct registers *regs)
{
    (void)regs;

    /* Drain the whole FIFO, not just one byte. The 16550 holds up to 16 and
     * asserts a single interrupt for the batch; leaving bytes behind would
     * stall until the next arrival nudged it. Bounded all the same, a stuck
     * or absent device must not be able to trap us in here forever. */
    int guard = RX_BUFFER_SIZE;
    while ((reg_read(REG_LSR) & LSR_DATA_READY) && guard-- > 0)
        rx_push((char)reg_read(REG_DATA));
}

void serial_enable_interrupts(void)
{
    /* No UART means no interrupt to enable, and no status bit worth reading. */
    if (!uart_ok)
        return;

    /* Must be called with IF still clear. Nothing here is protected against
     * the handler running concurrently, it does not have to be, because the
     * handler cannot run yet. */

    /* Anything that arrived while receive was still unattended is collected
     * now. Enabling IER with bytes already waiting would work too (the
     * condition is level-triggered), but draining first keeps ordering
     * obvious. */
    int guard = RX_BUFFER_SIZE;
    while ((reg_read(REG_LSR) & LSR_DATA_READY) && guard-- > 0)
        rx_push((char)reg_read(REG_DATA));

    irq_install_handler(4, serial_irq);
    reg_write(REG_IER, IER_RX_AVAILABLE);
    pic_unmask(4);
}

bool serial_present(void)
{
    return uart_ok;
}

bool serial_rx_ready(void)
{
    return rx_head != rx_tail;
}

char serial_getc(void)
{
    if (rx_head == rx_tail)
        return 0;

    char c = rx_ring[rx_tail];
    rx_tail = (rx_tail + 1) % RX_BUFFER_SIZE;
    return c;
}
