/*
 * pmm.c the physical frame allocator. One bit per 4 KiB frame of physical
 * memory: set means in use.
 */

#include "pmm.h"
#include "e820.h"
#include "string.h"

/* Enough bits to describe the whole 32-bit physical address space. 128 KiB of
 * .bss, which costs nothing in the image file because .bss is NOBITS, and it
 * saves having to bootstrap an allocator just to allocate the allocator. */
#define MAX_FRAMES  (1024u * 1024u)             /* 4 GiB / 4 KiB */
#define BITMAP_SIZE (MAX_FRAMES / 8u)           /* 131072 bytes  */

static uint8_t  bitmap[BITMAP_SIZE];
static uint32_t total_frames;
static uint32_t used_frames;

/* Where the kernel image ends, from the linker script. Everything from the
 * load address to here is code, data and .bss that must never be handed out. */
extern uint8_t __kernel_start[];
extern uint8_t __kernel_end[];

static inline bool frame_test(uint32_t frame)
{
    return (bitmap[frame / 8] & (1u << (frame % 8))) != 0;
}

static inline void frame_set(uint32_t frame)
{
    if (!frame_test(frame)) {
        bitmap[frame / 8] |= (uint8_t)(1u << (frame % 8));
        used_frames++;
    }
}

static inline void frame_clear(uint32_t frame)
{
    if (frame_test(frame)) {
        bitmap[frame / 8] &= (uint8_t)~(1u << (frame % 8));
        used_frames--;
    }
}

/* Mark [start, end) used or free, rounding the way that never over-promises:
 * a region being freed shrinks to whole frames it fully covers, a region being
 * reserved grows to every frame it touches at all. */
static void mark_range(uint64_t start, uint64_t end, bool in_use)
{
    if (end > 0xFFFFFFFFULL)
        end = 0xFFFFFFFFULL;
    if (start >= end)
        return;

    uint32_t first, last;

    if (in_use) {
        first = (uint32_t)(start / PAGE_SIZE);
        last  = (uint32_t)((end - 1) / PAGE_SIZE);
    } else {
        first = (uint32_t)((start + PAGE_SIZE - 1) / PAGE_SIZE);
        if (end < PAGE_SIZE)
            return;
        last  = (uint32_t)(end / PAGE_SIZE);
        if (last == 0)
            return;
        last--;
    }

    for (uint32_t f = first; f <= last && f < MAX_FRAMES; f++) {
        if (in_use)
            frame_set(f);
        else
            frame_clear(f);
    }
}

void pmm_init(void)
{
    /* Everything used until proven otherwise. */
    memset(bitmap, 0xFF, sizeof(bitmap));
    used_frames = MAX_FRAMES;

    uint32_t top = e820_usable_top();
    total_frames = top / PAGE_SIZE;

    const struct e820_entry *e = e820_entries();
    uint32_t count = e820_count();

    for (uint32_t i = 0; i < count; i++)
        if (e[i].type == E820_USABLE)
            mark_range(e[i].base, e[i].base + e[i].length, false);

    /*
     * Now claw back the parts that are usable in principle but already
     * taken. The low megabyte holds the interrupt vector table, the BIOS
     * data area, video memory, our own bootloader and its GDT, and the E820
     * map itself.
     */
    mark_range(0, 0x100000, true);

    /* The kernel itself: text, rodata, data, .bss and the stack in there. */
    mark_range((uint32_t)(uintptr_t)__kernel_start,
               (uint32_t)(uintptr_t)__kernel_end, true);

    /* Frame 0 stays reserved unconditionally so pmm_alloc_frame can use 0 as
     * its failure value without it colliding with a real allocation. */
    frame_set(0);

    /* Frames past the end of RAM were never freed, so they are still marked
     * used; exclude them from the accounting rather than reporting the machine
     * as having 4 GiB of mostly-used memory. */
    if (used_frames > MAX_FRAMES - total_frames)
        used_frames -= (MAX_FRAMES - total_frames);
    else
        used_frames = 0;
}

uint32_t pmm_alloc_frame(void)
{
    for (uint32_t f = 1; f < total_frames; f++) {
        if (!frame_test(f)) {
            frame_set(f);
            return f * PAGE_SIZE;
        }
    }

    return 0;   /* out of physical memory */
}

void pmm_free_frame(uint32_t phys)
{
    uint32_t frame = phys / PAGE_SIZE;

    if (frame != 0 && frame < MAX_FRAMES)
        frame_clear(frame);
}

uint32_t pmm_total_frames(void) { return total_frames; }
uint32_t pmm_used_frames(void)  { return used_frames; }
uint32_t pmm_free_frames(void)  { return total_frames - used_frames; }
