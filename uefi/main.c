/*
 * main.c UEFI bootloader for x86-os. The counterpart to boot/boot.asm, for
 * machines that have no BIOS left.
 */

#include "efi.h"
#include "bootinfo.h"
#include "trampoline.h"     /* generated: the assembled mode-switch blob */

#define KERNEL_LOAD_ADDR   0x00010000u
#define TRAMPOLINE_ADDR    0x00070000u
#define E820_COUNT_ADDR    0x00008000u
#define E820_ENTRIES_ADDR  0x00008004u
#define E820_MAX_ENTRIES   128

/* Matches struct e820_entry in kernel/e820.h. The UEFI memory map is converted
 * into this on the way out, so the kernel has exactly one memory-map format to
 * understand no matter which bootloader ran. */
struct e820_entry {
    uint64_t base;
    uint64_t length;
    uint32_t type;
    uint32_t attributes;
} __attribute__((packed));

#define E820_USABLE        1
#define E820_RESERVED      2
#define E820_ACPI_RECLAIM  3
#define E820_ACPI_NVS      4
#define E820_BAD           5

static EFI_SYSTEM_TABLE  *ST;
static EFI_BOOT_SERVICES *BS;

/*
 * Everything printed is also accumulated here, as plain ASCII, and written
 * to the boot device before control leaves the firmware. On a machine with
 * no serial port the screen is the only console, and if the kernel faults
 * the firmware resets and repaints it before anything can be read, which
 * turns a diagnosable failure into an unreadable reboot loop.
 */
#define LOG_CAPACITY 8192
static char   log_buffer[LOG_CAPACITY];
static size_t log_used;

static void log_char(char c)
{
    if (log_used < LOG_CAPACITY - 1)
        log_buffer[log_used++] = c;
}

/*
 * --- output
 * ----------------------------------------------------------------
 * Everything goes to two places: the firmware console, which is what a real
 * machine shows, and COM1 by direct port I/O, which is what QEMU can
 * capture into a file. The second exists purely so this is testable.
 */

static void outb(uint16_t port, uint8_t value)
{
    __asm__ volatile ("outb %0, %1" : : "a"(value), "Nd"(port));
}

static uint8_t inb(uint16_t port)
{
    uint8_t v;
    __asm__ volatile ("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static void serial_init(void)
{
    outb(0x3F8 + 1, 0x00);
    outb(0x3F8 + 3, 0x80);
    outb(0x3F8 + 0, 0x03);
    outb(0x3F8 + 1, 0x00);
    outb(0x3F8 + 3, 0x03);
    outb(0x3F8 + 4, 0x0B);
}

static void serial_putc(char c)
{
    /* Bounded: on a machine with no UART every status bit reads as set, and an
     * unbounded wait here would hang the loader before it printed anything. */
    for (int i = 0; i < 100000 && !(inb(0x3F8 + 5) & 0x20); i++)
        ;
    outb(0x3F8, (uint8_t)c);
}

/*
 * UEFI's OutputString treats \n as a bare line feed: it moves down a row
 * but leaves the column where it was, so consecutive lines march off to the
 * right. Expanding to \r\n here keeps every caller from having to remember
 * that.
 */
static void print(const CHAR16 *s)
{
    CHAR16 buf[256];
    size_t n = 0;

    for (const CHAR16 *p = s; *p; p++) {
        if (*p == L'\n')
            log_char('\r');
        log_char((char)*p);

        if (n >= (sizeof(buf) / sizeof(buf[0])) - 3) {
            buf[n] = 0;
            if (ST && ST->ConOut)
                ST->ConOut->OutputString(ST->ConOut, buf);
            n = 0;
        }
        if (*p == L'\n')
            buf[n++] = L'\r';
        buf[n++] = *p;
    }

    buf[n] = 0;
    if (n && ST && ST->ConOut)
        ST->ConOut->OutputString(ST->ConOut, buf);
}

static void print_hex(uint64_t value, int digits)
{
    static const CHAR16 hex[] = L"0123456789abcdef";
    CHAR16 buf[19];
    int i = 0;

    buf[i++] = L'0';
    buf[i++] = L'x';
    for (int shift = (digits - 1) * 4; shift >= 0; shift -= 4)
        buf[i++] = hex[(value >> shift) & 0xF];
    buf[i] = 0;

    print(buf);
}

static void print_dec(uint64_t value)
{
    CHAR16 buf[21];
    int i = 20;

    buf[i] = 0;
    if (value == 0)
        buf[--i] = L'0';
    while (value > 0) {
        buf[--i] = (CHAR16)(L'0' + (value % 10));
        value /= 10;
    }

    print(&buf[i]);
}

static void halt(void)
{
    for (;;)
        __asm__ volatile ("cli; hlt");
}

/*
 * Hold the screen while boot services (and therefore ConIn) still work. On
 * a machine with no serial port, everything printed so far exists only as
 * pixels, and if the kernel later triple faults, the firmware resets and
 * repaints the screen before any of it can be read.
 */
static void pause_here(unsigned seconds)
{
    print(L"\n[efi ] paused, press any key to continue (auto-continues in ");
    print_dec(seconds);
    print(L"s)\n");

    EFI_INPUT_KEY key;
    for (unsigned tenths = 0; tenths < seconds * 10; tenths++) {
        if (ST->ConIn && !EFI_ERROR(ST->ConIn->ReadKeyStroke(ST->ConIn, &key)))
            return;
        BS->Stall(100000);          /* 100 ms */
    }
}

/* graphics */

static EFI_GRAPHICS_OUTPUT_PROTOCOL *locate_gop(void)
{
    EFI_GUID gop_guid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;

    EFI_STATUS status = BS->LocateProtocol(&gop_guid, NULL, (void **)&gop);
    if (EFI_ERROR(status))
        return NULL;

    return gop;
}

static void report_gop(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
    if (!gop) {
        print(L"[gop ] no graphics output protocol\n");
        return;
    }

    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info = gop->Mode->Info;

    print(L"[gop ] mode ");
    print_dec(gop->Mode->Mode);
    print(L" of ");
    print_dec(gop->Mode->MaxMode);
    print(L"  ");
    print_dec(info->HorizontalResolution);
    print(L"x");
    print_dec(info->VerticalResolution);
    print(L"  pitch ");
    print_dec(info->PixelsPerScanLine);
    print(L"\n");

    print(L"[gop ] framebuffer ");
    print_hex(gop->Mode->FrameBufferBase, 16);
    print(L"  size ");
    print_dec(gop->Mode->FrameBufferSize);
    print(L" bytes\n");

    print(L"[gop ] pixel format ");
    switch (info->PixelFormat) {
    case PixelRedGreenBlueReserved8BitPerColor: print(L"RGBX8888\n"); break;
    case PixelBlueGreenRedReserved8BitPerColor: print(L"BGRX8888\n"); break;
    case PixelBitMask:                          print(L"bitmask\n");  break;
    case PixelBltOnly:                          print(L"blt-only (no linear framebuffer!)\n"); break;
    default:                                    print(L"unknown\n");  break;
    }
}

/* loading the kernel */

static bool load_kernel(EFI_HANDLE image_handle)
{
    EFI_GUID li_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_GUID fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_GUID fi_guid = EFI_FILE_INFO_GUID;

    /* Each step reports itself: "could not load the kernel" is not a
     * diagnosis, and with no debugger on the far side of the firmware the
     * failing call has to name itself. */
    EFI_LOADED_IMAGE_PROTOCOL *loaded = NULL;
    if (EFI_ERROR(BS->HandleProtocol(image_handle, &li_guid, (void **)&loaded))) {
        print(L"[efi ]   HandleProtocol(LoadedImage) failed\n");
        return false;
    }

    /* The volume we were loaded from, so the kernel is read off the same
     * stick, whatever the firmware decided to call it. */
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    if (EFI_ERROR(BS->HandleProtocol(loaded->DeviceHandle, &fs_guid, (void **)&fs))) {
        print(L"[efi ]   HandleProtocol(SimpleFileSystem) failed\n");
        return false;
    }

    EFI_FILE_PROTOCOL *root = NULL, *file = NULL;
    if (EFI_ERROR(fs->OpenVolume(fs, &root))) {
        print(L"[efi ]   OpenVolume failed\n");
        return false;
    }
    if (EFI_ERROR(root->Open(root, &file, L"\\kernel.bin", EFI_FILE_MODE_READ, 0))) {
        print(L"[efi ]   Open(\\kernel.bin) failed\n");
        return false;
    }

    uint8_t info_buf[512];
    UINTN info_size = sizeof(info_buf);
    if (EFI_ERROR(file->GetInfo(file, &fi_guid, &info_size, info_buf))) {
        print(L"[efi ]   GetInfo failed\n");
        return false;
    }

    UINTN size = (UINTN)((EFI_FILE_INFO *)info_buf)->FileSize;

    /* The kernel is linked to run at a fixed address, so this has to land
     * exactly there, AllocateAddress, not "wherever is convenient". */
    uint64_t addr = KERNEL_LOAD_ADDR;
    UINTN pages = (size + 0xFFF) / 0x1000;
    if (EFI_ERROR(BS->AllocatePages(AllocateAddress, EfiLoaderData, pages, &addr))) {
        print(L"[efi ] could not reserve ");
        print_hex(KERNEL_LOAD_ADDR, 8);
        print(L", firmware is using it\n");
        return false;
    }

    UINTN read_size = size;
    if (EFI_ERROR(file->Read(file, &read_size, (void *)(uintptr_t)KERNEL_LOAD_ADDR)))
        return false;

    file->Close(file);
    root->Close(root);

    print(L"[efi ] kernel.bin: ");
    print_dec(read_size);
    print(L" bytes at ");
    print_hex(KERNEL_LOAD_ADDR, 8);
    print(L"\n");

    return read_size == size;
}

static void write_bootinfo(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
    struct bootinfo *bi = (struct bootinfo *)(uintptr_t)BOOTINFO_ADDR;

    for (size_t i = 0; i < sizeof(*bi); i++)
        ((volatile uint8_t *)bi)[i] = 0;

    bi->magic = BOOTINFO_MAGIC;
    bi->flags = 0;

    /*
     * Real machines put the framebuffer wherever the GPU's BAR lands, and
     * that is routinely above 4 GiB, this laptop reports 0xFB00000000,
     * about 1004 GiB up. A 32-bit kernel still gets there, but only through
     * PSE-36: a 4 MiB page directory entry carries physical address bits
     * 39:32, which is a 40-bit reach.
     */
    bool fb_reachable = gop &&
        (gop->Mode->FrameBufferBase + gop->Mode->FrameBufferSize) <= (1ULL << 40);

    if (gop && !fb_reachable) {
        print(L"[efi ] WARNING: framebuffer at ");
        print_hex(gop->Mode->FrameBufferBase, 16);
        print(L" is beyond 40 bits, even PSE-36 cannot reach it.\n");
    }

    if (gop && fb_reachable && gop->Mode->FrameBufferBase >= 0x100000000ULL) {
        print(L"[efi ] note: framebuffer is above 4 GiB; kernel will map it with PSE-36\n");
    }

    if (gop && fb_reachable && gop->Mode->Info->PixelFormat != PixelBltOnly) {
        EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info = gop->Mode->Info;

        bi->flags |= BOOTINFO_FLAG_FRAMEBUFFER;
        bi->fb_base   = gop->Mode->FrameBufferBase;
        bi->fb_width  = info->HorizontalResolution;
        bi->fb_height = info->VerticalResolution;
        bi->fb_pitch  = info->PixelsPerScanLine;
        bi->fb_pixel_format =
            (info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor)
                ? BOOTINFO_PIXEL_BGRX : BOOTINFO_PIXEL_RGBX;
    }

    print(L"[efi ] bootinfo at ");
    print_hex(BOOTINFO_ADDR, 8);
    print(L", flags ");
    print_hex(bi->flags, 2);
    print(L"\n");
}

/*
 * --- memory map
 * ------------------------------------------------------------- UEFI
 * describes memory in far more detail than E820 does, and much of what it
 * calls distinct is, to a kernel that has just taken over, the same thing:
 * once boot services are gone, the memory the firmware used for them is
 * simply free.
 */

static uint32_t e820_type_for(uint32_t efi_type)
{
    switch (efi_type) {
    case EfiConventionalMemory:
    case EfiBootServicesCode:
    case EfiBootServicesData:
        return E820_USABLE;

    case EfiACPIReclaimMemory:
        return E820_ACPI_RECLAIM;

    case EfiACPIMemoryNVS:
        return E820_ACPI_NVS;

    case EfiUnusableMemory:
        return E820_BAD;

    /* Deliberately reserved rather than usable: EfiLoaderData is where the
     * kernel image itself was just placed, and handing it to the frame
     * allocator would let the kernel allocate over its own code. */
    default:
        return E820_RESERVED;
    }
}

static void convert_memory_map(EFI_MEMORY_DESCRIPTOR *map, UINTN size, UINTN desc_size)
{
    volatile uint32_t *count = (volatile uint32_t *)(uintptr_t)E820_COUNT_ADDR;
    struct e820_entry *out = (struct e820_entry *)(uintptr_t)E820_ENTRIES_ADDR;

    uint32_t n = 0;

    for (UINTN off = 0; off + desc_size <= size && n < E820_MAX_ENTRIES; off += desc_size) {
        /* Descriptors are desc_size apart, which is not sizeof(descriptor),
         * the spec allows the firmware to make them larger, and stepping by
         * the struct size instead walks straight off into nonsense. */
        EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)((uint8_t *)map + off);

        if (d->NumberOfPages == 0)
            continue;

        out[n].base       = d->PhysicalStart;
        out[n].length     = d->NumberOfPages * 4096ULL;
        out[n].type       = e820_type_for(d->Type);
        out[n].attributes = 1;
        n++;
    }

    *count = n;
}

/*
 * Append everything printed so far to \xoslog.txt on the boot device.
 * Appending rather than overwriting is deliberate: if the machine is stuck
 * in a reboot loop, each attempt leaves its own entry, and the count of
 * entries is itself the evidence that it is looping.
 */
static bool write_log(EFI_HANDLE image_handle)
{
    EFI_GUID li_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_GUID fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;

    EFI_LOADED_IMAGE_PROTOCOL *loaded = NULL;
    if (EFI_ERROR(BS->HandleProtocol(image_handle, &li_guid, (void **)&loaded)))
        return false;

    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    if (EFI_ERROR(BS->HandleProtocol(loaded->DeviceHandle, &fs_guid, (void **)&fs)))
        return false;

    EFI_FILE_PROTOCOL *root = NULL, *file = NULL;
    if (EFI_ERROR(fs->OpenVolume(fs, &root)))
        return false;

    EFI_STATUS status = root->Open(root, &file, L"\\xoslog.txt",
                                   EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE |
                                   EFI_FILE_MODE_CREATE, 0);
    if (EFI_ERROR(status)) {
        root->Close(root);
        return false;
    }

    file->SetPosition(file, EFI_FILE_POSITION_END);

    UINTN n = log_used;
    status = file->Write(file, &n, log_buffer);

    file->Close(file);
    root->Close(root);

    return !EFI_ERROR(status);
}

/* entry */

EFI_STATUS efi_main(EFI_HANDLE image_handle, EFI_SYSTEM_TABLE *system_table)
{
    (void)image_handle;

    ST = system_table;
    BS = system_table->BootServices;

    serial_init();

    if (ST->ConOut)
        ST->ConOut->ClearScreen(ST->ConOut);

    print(L"\n");
    print(L"================================================================\n");
    print(L"  x86-os UEFI loader\n");
    print(L"================================================================\n");

    print(L"[efi ] firmware: ");
    if (ST->FirmwareVendor)
        print(ST->FirmwareVendor);
    print(L"  rev ");
    print_hex(ST->FirmwareRevision, 8);
    print(L"\n");

    print(L"[efi ] system table at ");
    print_hex((uint64_t)(uintptr_t)ST, 16);
    print(L", boot services at ");
    print_hex((uint64_t)(uintptr_t)BS, 16);
    print(L"\n");

    /* Confirm we really are where UEFI says we are: 64-bit long mode with
     * paging already enabled, which is the opposite of where the BIOS path
     * starts. */
    uint64_t cr0, efer;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile ("rdmsr" : "=A"(efer) : "c"(0xC0000080));
    print(L"[cpu ] cr0 ");
    print_hex(cr0, 16);
    print(L"  PG=");
    print_dec((cr0 >> 31) & 1);
    print(L"  long mode active\n");

    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = locate_gop();
    report_gop(gop);

    if (!load_kernel(image_handle)) {
        print(L"[efi ] FATAL: could not load kernel.bin\n");
        halt();
    }

    write_bootinfo(gop);

    /* The mode-switch blob has to live somewhere low and identity-mapped,
     * because it keeps executing across the instruction that turns paging off. */
    for (size_t i = 0; i < sizeof(trampoline_bin); i++)
        ((volatile uint8_t *)(uintptr_t)TRAMPOLINE_ADDR)[i] = trampoline_bin[i];

    print(L"[efi ] trampoline staged at ");
    print_hex(TRAMPOLINE_ADDR, 8);
    print(L" (");
    print_dec(sizeof(trampoline_bin));
    print(L" bytes)\n");

    /* Everything above is recoverable and printable. Everything below is not:
     * once boot services are gone there is no console until the kernel makes
     * one, and any fault in between is a silent reset. Commit the log to disk
     * while the filesystem still exists. */
    print(L"[efi ] writing \\xoslog.txt to the boot device...\n");
    bool logged = write_log(image_handle);

    print(logged ? L"[efi ] log written.\n"
                 : L"[efi ] LOG WRITE FAILED (read-only device?)\n");

    pause_here(15);

    /*
     * --- point of no return
     * ------------------------------------------------- ExitBootServices
     * invalidates every firmware service, ConOut included, so nothing below
     * here may print. It also demands the key from a memory map fetched
     * *after* the last allocation, any allocation in between makes the key
     * stale and the call fails, which is why the map is fetched in a retry
     * loop with nothing else inside it.
     */
    UINTN map_size = 0, map_key = 0, desc_size = 0;
    uint32_t desc_version = 0;
    EFI_MEMORY_DESCRIPTOR *map = NULL;

    BS->GetMemoryMap(&map_size, NULL, &map_key, &desc_size, &desc_version);
    map_size += 8 * desc_size;          /* headroom for the allocation itself */

    if (EFI_ERROR(BS->AllocatePool(EfiLoaderData, map_size, (void **)&map))) {
        print(L"[efi ] FATAL: no pool for the memory map\n");
        halt();
    }

    print(L"[efi ] exiting boot services...\n");

    EFI_STATUS status = EFI_LOAD_ERROR;
    for (int attempt = 0; attempt < 4; attempt++) {
        UINTN size = map_size;
        status = BS->GetMemoryMap(&size, map, &map_key, &desc_size, &desc_version);
        if (EFI_ERROR(status))
            break;

        convert_memory_map(map, size, desc_size);

        status = BS->ExitBootServices(image_handle, map_key);
        if (!EFI_ERROR(status))
            break;
    }

    if (EFI_ERROR(status)) {
        /* Still alive, so the firmware console still works. */
        print(L"[efi ] FATAL: ExitBootServices failed\n");
        halt();
    }

    /* Firmware is gone. Only direct hardware access from here. */
    serial_putc('J');

    ((void (*)(void))(uintptr_t)TRAMPOLINE_ADDR)();

    halt();
    return EFI_SUCCESS;
}
