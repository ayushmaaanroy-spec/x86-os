/*
 * e820.c reading the BIOS memory map the bootloader captured. Physical
 * memory is not a flat expanse the kernel may do as it likes with.
 */

#include "e820.h"

#define FOUR_GIB 0x100000000ULL

uint32_t e820_count(void)
{
    return *(const volatile uint32_t *)E820_COUNT_ADDR;
}

const struct e820_entry *e820_entries(void)
{
    return (const struct e820_entry *)E820_ENTRIES_ADDR;
}

const char *e820_type_name(uint32_t type)
{
    switch (type) {
    case E820_USABLE:       return "usable";
    case E820_RESERVED:     return "reserved";
    case E820_ACPI_RECLAIM: return "acpi-reclaim";
    case E820_ACPI_NVS:     return "acpi-nvs";
    case E820_BAD:          return "bad";
    default:                return "unknown";
    }
}

uint32_t e820_usable_top(void)
{
    const struct e820_entry *e = e820_entries();
    uint32_t count = e820_count();
    uint64_t top = 0;

    for (uint32_t i = 0; i < count; i++) {
        if (e[i].type != E820_USABLE)
            continue;

        uint64_t end = e[i].base + e[i].length;

        /* Without PAE the page tables cannot describe anything at or above
         * 4 GiB, so a region up there is not merely unused, it is
         * unaddressable, and pretending otherwise would corrupt the bitmap. */
        if (end > FOUR_GIB)
            end = FOUR_GIB;

        if (end > top)
            top = end;
    }

    return (uint32_t)(top >= FOUR_GIB ? 0xFFFFF000u : top);
}
