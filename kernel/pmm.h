#ifndef KERNEL_PMM_H
#define KERNEL_PMM_H

#include "types.h"

#define PAGE_SIZE 4096u

/* Build the frame bitmap from the E820 map, then reserve everything that is
 * already spoken for: the low megabyte, and the kernel image itself. */
void pmm_init(void);

/* Physical address of a free 4 KiB frame, or 0 on exhaustion. Frame 0 is
 * permanently reserved so that 0 can mean failure without ambiguity. */
uint32_t pmm_alloc_frame(void);
void     pmm_free_frame(uint32_t phys);

uint32_t pmm_total_frames(void);
uint32_t pmm_used_frames(void);
uint32_t pmm_free_frames(void);

#endif /* KERNEL_PMM_H */
