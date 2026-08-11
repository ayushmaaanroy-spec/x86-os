#ifndef KERNEL_E820_H
#define KERNEL_E820_H

#include "types.h"

/* Fixed addresses the bootloader leaves the map at. Must match boot/boot.asm. */
#define E820_COUNT_ADDR    0x00008000
#define E820_ENTRIES_ADDR  0x00008004

#define E820_USABLE         1
#define E820_RESERVED       2
#define E820_ACPI_RECLAIM   3
#define E820_ACPI_NVS       4
#define E820_BAD            5

/* One region, in the layout INT 15h/E820 returns. Base and length are 64-bit
 * even on a 32-bit machine, because the call was defined for PAE systems. */
struct e820_entry {
    uint64_t base;
    uint64_t length;
    uint32_t type;
    uint32_t attributes;
} __attribute__((packed));

uint32_t                   e820_count(void);
const struct e820_entry   *e820_entries(void);
const char                *e820_type_name(uint32_t type);

/* Highest byte of usable RAM below 4 GiB, as a 32-bit address. Regions that
 * start above 4 GiB are unreachable without PAE and are ignored. */
uint32_t e820_usable_top(void);

#endif /* KERNEL_E820_H */
