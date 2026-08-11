/*
 * pit.c the 8253/8254 programmable interval timer. The only reason the
 * machine has any sense of time passing.
 */

#include "pit.h"
#include "isr.h"
#include "pic.h"
#include "io.h"

#define PIT_CHANNEL0    0x40
#define PIT_COMMAND     0x43

#define PIT_BASE_HZ     1193182u

/*
 * Channel 0, access low byte then high byte, mode 2, binary counting. Mode
 * 2 is a rate generator: it emits one pulse each time the count reaches
 * zero and reloads automatically.
 */
#define PIT_CMD_CHANNEL0_RATE  0x34

static volatile uint32_t ticks;
static uint32_t actual_hz;
static uint32_t ms_per_tick;

static void pit_irq(struct registers *regs)
{
    (void)regs;
    ticks++;
}

void pit_init(uint32_t hz)
{
    if (hz == 0)
        hz = 100;

    uint32_t divisor = PIT_BASE_HZ / hz;

    /* The divisor is a 16-bit reload value, so the rate is bounded: below
     * ~18.2 Hz it will not fit, and a divisor of 0 means 65536, not "as fast
     * as possible". */
    if (divisor == 0)
        divisor = 1;
    if (divisor > 0xFFFF)
        divisor = 0xFFFF;

    /* Report the rate actually achieved, not the one asked for, integer
     * division means they usually differ slightly. */
    actual_hz = PIT_BASE_HZ / divisor;
    ms_per_tick = 1000u / actual_hz;
    if (ms_per_tick == 0)
        ms_per_tick = 1;

    outb(PIT_COMMAND, PIT_CMD_CHANNEL0_RATE);
    outb(PIT_CHANNEL0, (uint8_t)(divisor & 0xFF));
    outb(PIT_CHANNEL0, (uint8_t)((divisor >> 8) & 0xFF));

    irq_install_handler(0, pit_irq);
    pic_unmask(0);
}

uint32_t pit_ticks(void)      { return ticks; }
uint32_t pit_hz(void)         { return actual_hz; }
uint32_t pit_ms_per_tick(void) { return ms_per_tick; }

uint32_t pit_uptime_ms(void)
{
    return ticks * ms_per_tick;
}

void pit_sleep_ms(uint32_t ms)
{
    uint32_t needed = (ms + ms_per_tick - 1) / ms_per_tick;   /* round up */
    uint32_t target = ticks + needed;

    /* Signed comparison of the difference, so this still terminates correctly
     * when the tick counter wraps past 2^32. */
    while ((int32_t)(ticks - target) < 0)
        __asm__ volatile ("hlt");
}
