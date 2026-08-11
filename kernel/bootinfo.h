#ifndef KERNEL_BOOTINFO_H
#define KERNEL_BOOTINFO_H

/*
 * bootinfo.h the contract between a bootloader and the kernel. Shared
 * verbatim by kernel/ and uefi/, because the two are compiled by different
 * compilers for different modes and the only thing keeping them agreeing is
 * this file.
 */

#include <stdint.h>

#define BOOTINFO_ADDR   0x00007000u
#define BOOTINFO_MAGIC  0x584F5342u     /* 'XOSB' */

#define BOOTINFO_FLAG_FRAMEBUFFER  (1u << 0)

/* Pixel layouts, matching the two UEFI reports without a linear-only mode. */
#define BOOTINFO_PIXEL_RGBX  0
#define BOOTINFO_PIXEL_BGRX  1

struct bootinfo {
    uint32_t magic;
    uint32_t flags;

    uint64_t fb_base;        /* physical address of the linear framebuffer */
    uint32_t fb_width;       /* visible pixels across                      */
    uint32_t fb_height;      /* visible pixels down                        */
    uint32_t fb_pitch;       /* pixels per scanline, NOT always width    */
    uint32_t fb_pixel_format;
} __attribute__((packed));

#endif /* KERNEL_BOOTINFO_H */
