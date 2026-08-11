/*
 * paging.c 32-bit two-level paging. Before this every address was physical.
 */

#include "paging.h"
#include "pmm.h"
#include "e820.h"
#include "bootinfo.h"
#include "isr.h"
#include "cpu.h"
#include "string.h"
#include "console.h"

#define ENTRIES_PER_TABLE 1024
#define PAGE_MASK         0xFFFFF000u

static uint32_t *page_directory;
static uint32_t  page_tables_used;
static uint32_t  faults_handled;

static uint32_t demand_base;
static uint32_t demand_length;

static uint32_t fb_window;      /* virtual address the framebuffer lives at */

/* Page directory entry bits that only mean anything for a 4 MiB page. */
#define PDE_PS      0x080       /* this entry maps 4 MiB directly, no table  */
#define PDE_PWT     0x008       /* write-through                             */
#define PDE_PCD     0x010       /* cache disable                             */

#define FOUR_MIB    0x400000u

bool paging_pse36_supported(void)
{
    uint32_t eax, ebx, ecx, edx;
    __asm__ volatile ("cpuid"
                      : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                      : "a"(1));
    return (edx & (1u << 17)) != 0;     /* CPUID.01H:EDX.PSE-36 */
}

/*
 * Map `bytes` of physical memory at `phys` into a free slice of the virtual
 * address space, using 4 MiB pages. This is the whole point of PSE-36.
 */
static uint32_t map_high_region(uint64_t phys, uint32_t bytes)
{
    uint32_t needed = (bytes + FOUR_MIB - 1) / FOUR_MIB;
    if (needed == 0 || needed >= 1024)
        return 0;

    /* Search downward from just under 4 GiB for consecutive directory slots
     * nothing else claimed. Overwriting an in-use entry would silently unmap
     * whatever was there, and if that were RAM, the frame allocator would go
     * on handing it out while writes landed on the screen instead. */
    for (uint32_t dir = 1023 - needed; dir >= 1; dir--) {
        bool free = true;
        for (uint32_t i = 0; i < needed; i++) {
            if (page_directory[dir + i] & PTE_PRESENT) {
                free = false;
                break;
            }
        }
        if (!free)
            continue;

        for (uint32_t i = 0; i < needed; i++) {
            uint64_t p = phys + (uint64_t)i * FOUR_MIB;

            page_directory[dir + i] =
                  (uint32_t)(p & 0xFFC00000u)                  /* bits 31:22 */
                | (uint32_t)(((p >> 32) & 0xFF) << 13)         /* bits 39:32 */
                | PTE_PRESENT | PTE_WRITE | PDE_PS
                | PDE_PCD | PDE_PWT;                           /* uncached   */
        }

        return dir << 22;
    }

    return 0;
}

/* Guard against a handler that "fixes" a fault without actually fixing it: the
 * instruction would retry, fault identically, and the machine would spin in the
 * fault path forever with no output. */
static uint32_t last_fault_addr;
static uint32_t repeat_faults;

static inline void invlpg(uint32_t virt)
{
    __asm__ volatile ("invlpg (%0)" : : "r"(virt) : "memory");
}

static inline void load_cr3(uint32_t phys)
{
    __asm__ volatile ("mov %0, %%cr3" : : "r"(phys) : "memory");
}

static inline uint32_t read_cr3(void)
{
    uint32_t v;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(v));
    return v;
}

/* Both the directory and every table are reached through their *physical*
 * addresses. That only works because this map is an identity map, the moment
 * the kernel moves to a higher half, it needs recursive mapping or a permanent
 * window to reach its own tables at all. */
bool paging_map(uint32_t virt, uint32_t phys, uint32_t flags)
{
    uint32_t dir_index   = virt >> 22;
    uint32_t table_index = (virt >> 12) & 0x3FF;

    if (!(page_directory[dir_index] & PTE_PRESENT)) {
        uint32_t table = pmm_alloc_frame();
        if (table == 0)
            return false;

        memset((void *)(uintptr_t)table, 0, PAGE_SIZE);
        page_directory[dir_index] = table | PTE_PRESENT | PTE_WRITE;
        page_tables_used++;
    }

    uint32_t *table = (uint32_t *)(uintptr_t)(page_directory[dir_index] & PAGE_MASK);
    table[table_index] = (phys & PAGE_MASK) | (flags & 0xFFF) | PTE_PRESENT;

    invlpg(virt);
    return true;
}

void paging_unmap(uint32_t virt)
{
    uint32_t dir_index   = virt >> 22;
    uint32_t table_index = (virt >> 12) & 0x3FF;

    if (!(page_directory[dir_index] & PTE_PRESENT))
        return;

    uint32_t *table = (uint32_t *)(uintptr_t)(page_directory[dir_index] & PAGE_MASK);
    table[table_index] = 0;
    invlpg(virt);
}

uint32_t paging_resolve(uint32_t virt)
{
    uint32_t dir_index   = virt >> 22;
    uint32_t table_index = (virt >> 12) & 0x3FF;

    if (!(page_directory[dir_index] & PTE_PRESENT))
        return 0;

    /* A 4 MiB entry maps memory directly and has no page table under it,
     * following it as though it were a table pointer reads the framebuffer as
     * if it were page tables, which resolves to convincing nonsense. */
    if (page_directory[dir_index] & PDE_PS)
        return (page_directory[dir_index] & 0xFFC00000u) | (virt & 0x3FFFFFu);

    const uint32_t *table =
        (const uint32_t *)(uintptr_t)(page_directory[dir_index] & PAGE_MASK);

    if (!(table[table_index] & PTE_PRESENT))
        return 0;

    return (table[table_index] & PAGE_MASK) | (virt & 0xFFF);
}

void paging_set_demand_region(uint32_t base, uint32_t length)
{
    demand_base = base & PAGE_MASK;
    demand_length = length;
}

/* Returns true if the fault was resolved and the faulting instruction should be
 * retried; false to let it panic. */
static bool on_page_fault(uint32_t cr2, uint32_t err, struct registers *regs)
{
    (void)regs;

    if (cr2 == last_fault_addr) {
        if (++repeat_faults > 3)
            return false;       /* not making progress, let it panic */
    } else {
        last_fault_addr = cr2;
        repeat_faults = 0;
    }

    /* Only a genuine miss is serviceable. A fault with PF_PRESENT set means the
     * page is there and the access was illegal, writing a read-only page, or
     * ring 3 touching kernel memory, and mapping something would paper over a
     * real bug. */
    if (err & PF_PRESENT)
        return false;

    if (demand_length == 0 ||
        cr2 < demand_base ||
        cr2 >= demand_base + demand_length)
        return false;

    uint32_t frame = pmm_alloc_frame();
    if (frame == 0)
        return false;

    memset((void *)(uintptr_t)frame, 0, PAGE_SIZE);

    if (!paging_map(cr2 & PAGE_MASK, frame, PTE_WRITE)) {
        pmm_free_frame(frame);
        return false;
    }

    faults_handled++;
    return true;
}

void paging_init(void)
{
    page_directory = (uint32_t *)(uintptr_t)pmm_alloc_frame();
    memset(page_directory, 0, PAGE_SIZE);

    /* The low megabyte, unconditionally: the IDT and GDT live down there, so
     * does video memory at 0xB8000, and so does this kernel. Losing any of it
     * across the CR0.PG write means an immediate triple fault. */
    for (uint32_t addr = 0; addr < 0x100000; addr += PAGE_SIZE)
        paging_map(addr, addr, PTE_WRITE);

    /* Then every usable region the firmware reported. Deliberately not the
     * reserved ones: firmware flash windows sit near the top of the 4 GiB
     * space, and mapping out to them would cost megabytes of page tables to
     * describe memory the kernel will never touch. */
    const struct e820_entry *e = e820_entries();
    uint32_t count = e820_count();

    for (uint32_t i = 0; i < count; i++) {
        if (e[i].type != E820_USABLE)
            continue;

        uint64_t start = e[i].base & ~(uint64_t)0xFFF;
        uint64_t end   = e[i].base + e[i].length;

        if (end > 0xFFFFF000ULL)
            end = 0xFFFFF000ULL;

        for (uint64_t addr = start; addr < end; addr += PAGE_SIZE)
            paging_map((uint32_t)addr, (uint32_t)addr, PTE_WRITE);
    }

    /*
     * The framebuffer is device memory, well outside anything E820 calls
     * usable, so the loop above never touched it. Without an explicit
     * mapping the first character drawn after paging comes on would
     * page-fault, and on a machine where the framebuffer is the only
     * console, the panic reporting that fault would have nowhere to appear.
     */
    const struct bootinfo *bi = (const struct bootinfo *)(uintptr_t)BOOTINFO_ADDR;
    if (bi->magic == BOOTINFO_MAGIC && (bi->flags & BOOTINFO_FLAG_FRAMEBUFFER)) {
        uint64_t fb_bytes = (uint64_t)bi->fb_pitch * bi->fb_height * 4;

        if (bi->fb_base + fb_bytes <= 0xFFFFF000ULL) {
            /* Below 4 GiB: an ordinary identity mapping reaches it. */
            uint64_t start = bi->fb_base & ~(uint64_t)0xFFF;
            uint64_t end   = bi->fb_base + fb_bytes;

            for (uint64_t addr = start; addr < end; addr += PAGE_SIZE)
                paging_map((uint32_t)addr, (uint32_t)addr, PTE_WRITE);

            fb_window = (uint32_t)bi->fb_base;
        } else {
            /* Above 4 GiB: no 32-bit page table entry can name it, so it gets
             * a PSE-36 window instead and the console uses that address. */
            uint32_t base = map_high_region(bi->fb_base & ~(uint64_t)(FOUR_MIB - 1),
                                            (uint32_t)fb_bytes + FOUR_MIB);
            if (base)
                fb_window = base + (uint32_t)(bi->fb_base & (FOUR_MIB - 1));
        }
    }

    isr_set_page_fault_handler(on_page_fault);

    load_cr3((uint32_t)(uintptr_t)page_directory);

    /* PG turns the map on. WP is set at the same time so that a read-only page
     * is enforced even in ring 0, without it the kernel silently ignores its
     * own write protection, which makes it useless as a bug detector. */
    /* CR4.PSE must be set before paging starts, or the 4 MiB entries written
     * above are read as ordinary page-table pointers and the framebuffer
     * mapping becomes garbage pointing at garbage. */
    uint32_t cr4;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1u << 4);
    __asm__ volatile ("mov %0, %%cr4" : : "r"(cr4) : "memory");

    uint32_t cr0 = read_cr0();
    cr0 |= (1u << 31) | (1u << 16);
    __asm__ volatile ("mov %0, %%cr0" : : "r"(cr0) : "memory");
}

uint32_t paging_framebuffer_window(void) { return fb_window; }

uint32_t paging_map_high(uint64_t phys, uint32_t bytes)
{
    uint32_t virt = map_high_region(phys & ~(uint64_t)(FOUR_MIB - 1), bytes + FOUR_MIB);
    if (virt == 0)
        return 0;

    /* Reload CR3 to drop any stale translations for the range just claimed. */
    load_cr3(read_cr3());

    return virt + (uint32_t)(phys & (FOUR_MIB - 1));
}

uint32_t paging_page_tables_used(void) { return page_tables_used; }
uint32_t paging_faults_handled(void)   { return faults_handled; }
uint32_t paging_cr3(void)              { return read_cr3(); }
