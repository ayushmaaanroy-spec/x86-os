#ifndef KERNEL_IO_H
#define KERNEL_IO_H

#include "types.h"

/* x86 keeps device registers in a separate 64 KiB I/O address space that plain
 * loads and stores cannot reach, only the IN/OUT instructions can, and no C
 * operator maps to them. Inline assembly is the only way down. */

static inline void outb(uint16_t port, uint8_t value)
{
    /* "a" pins value to AL, "Nd" lets constant ports use the short encoding
     * and everything else go through DX. */
    __asm__ volatile ("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t value;
    __asm__ volatile ("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void outw(uint16_t port, uint16_t value)
{
    __asm__ volatile ("outw %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint16_t inw(uint16_t port)
{
    uint16_t value;
    __asm__ volatile ("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

/* A dummy write to the unused POST port burns roughly one ISA bus cycle.
 * Older chipsets need the delay between back-to-back accesses to the same
 * device; QEMU does not, but the cost is nil and the habit is cheap. */
static inline void io_wait(void)
{
    outb(0x80, 0);
}

#endif /* KERNEL_IO_H */
