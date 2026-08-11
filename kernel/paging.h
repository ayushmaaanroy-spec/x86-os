#ifndef KERNEL_PAGING_H
#define KERNEL_PAGING_H

#include "types.h"

#define PTE_PRESENT 0x001
#define PTE_WRITE   0x002
#define PTE_USER    0x004

/* Page fault error-code bits (pushed by the CPU for vector 14). */
#define PF_PRESENT  0x1     /* fault was a protection violation, not a miss */
#define PF_WRITE    0x2     /* the access was a write                        */
#define PF_USER     0x4     /* it happened in ring 3                         */

/* Build an identity map covering the low megabyte and every usable RAM region,
 * install a page fault handler, then set CR0.PG. Requires pmm_init(). */
void paging_init(void);

bool paging_map(uint32_t virt, uint32_t phys, uint32_t flags);
void paging_unmap(uint32_t virt);

/* Physical address backing a virtual one, or 0 if unmapped. */
uint32_t paging_resolve(uint32_t virt);

/* Virtual address the framebuffer is reachable at once paging is on, or 0 if
 * there is none. Identity for a framebuffer below 4 GiB; a PSE-36 window
 * otherwise, because a 32-bit page table entry cannot hold the real address. */
uint32_t paging_framebuffer_window(void);

bool     paging_pse36_supported(void);

/* Map physical memory that a 32-bit page table entry cannot name, using 4 MiB
 * PSE-36 pages. Returns the virtual address it landed at, or 0. */
uint32_t paging_map_high(uint64_t phys, uint32_t bytes);

uint32_t paging_page_tables_used(void);
uint32_t paging_faults_handled(void);
uint32_t paging_cr3(void);

/* Arrange for the next touch of [base, base+length) to be backed on demand
 * rather than faulting fatally. Used to demonstrate the fault path. */
void paging_set_demand_region(uint32_t base, uint32_t length);

#endif /* KERNEL_PAGING_H */
