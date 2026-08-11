#ifndef KERNEL_CPU_H
#define KERNEL_CPU_H

#include "types.h"

/* Control registers and descriptor tables are only reachable through
 * instructions the C language has no syntax for. */

static inline uint32_t read_cr0(void)
{
    uint32_t value;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(value));
    return value;
}

static inline uint32_t read_eflags(void)
{
    uint32_t value;
    __asm__ volatile ("pushfl; popl %0" : "=r"(value));
    return value;
}

static inline uint16_t read_cs(void) { uint16_t v; __asm__ volatile ("mov %%cs, %0" : "=r"(v)); return v; }
static inline uint16_t read_ds(void) { uint16_t v; __asm__ volatile ("mov %%ds, %0" : "=r"(v)); return v; }
static inline uint16_t read_ss(void) { uint16_t v; __asm__ volatile ("mov %%ss, %0" : "=r"(v)); return v; }

/* The operand the descriptor-table instructions consume and produce: a 16-bit
 * limit followed by a 32-bit base. GDTR and IDTR share the layout, so LGDT,
 * SGDT, LIDT and SIDT all take this. */
struct dtr {
    uint16_t limit;
    uint32_t base;
} __attribute__((packed));

/* One GDT entry, in the scattered layout the 80286 chose and the 80386 had to
 * stay compatible with, the base and limit fields are split across the
 * descriptor rather than stored contiguously. */
struct gdt_entry {
    uint16_t limit_low;      /* limit  0:15                                  */
    uint16_t base_low;       /* base   0:15                                  */
    uint8_t  base_mid;       /* base  16:23                                  */
    uint8_t  access;         /* P | DPL(2) | S | type(4)                     */
    uint8_t  granularity;    /* G | D/B | L | AVL | limit 16:19              */
    uint8_t  base_high;      /* base  24:31                                  */
} __attribute__((packed));

static inline void read_gdtr(struct dtr *out)
{
    __asm__ volatile ("sgdt %0" : "=m"(*out));
}

static inline void read_idtr(struct dtr *out)
{
    __asm__ volatile ("sidt %0" : "=m"(*out));
}

/* Faulting address for a page fault (vector 14). Meaningless otherwise. */
static inline uint32_t read_cr2(void)
{
    uint32_t value;
    __asm__ volatile ("mov %%cr2, %0" : "=r"(value));
    return value;
}

static inline uint32_t gdt_entry_base(const struct gdt_entry *e)
{
    return (uint32_t)e->base_low
         | ((uint32_t)e->base_mid  << 16)
         | ((uint32_t)e->base_high << 24);
}

static inline uint32_t gdt_entry_limit(const struct gdt_entry *e)
{
    uint32_t limit = (uint32_t)e->limit_low
                   | (((uint32_t)e->granularity & 0x0F) << 16);

    /* G=1 means the limit counts 4 KiB pages, not bytes. */
    if (e->granularity & 0x80)
        limit = (limit << 12) | 0xFFF;

    return limit;
}

static inline void cli(void) { __asm__ volatile ("cli"); }
static inline void sti(void) { __asm__ volatile ("sti"); }

/* Park the CPU. HLT with interrupts disabled is unwakeable, which is what we
 * want for an intentional stop. */
static inline __attribute__((noreturn)) void halt_forever(void)
{
    for (;;)
        __asm__ volatile ("cli; hlt");
}

#endif /* KERNEL_CPU_H */
