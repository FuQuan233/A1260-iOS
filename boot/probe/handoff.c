#include "handoff.h"

#define MACH_MAGIC 0xfeedfaceu
#define MACH_ARM 12u
#define MACH_ARM_V7 9u
#define MACH_EXECUTE 2u
#define SEGMENT 1u
#define UNIXTHREAD 5u
#define ARM_THREAD_STATE 1u
#define ARM_THREAD_WORDS 17u
#define EXECUTE 4u

#ifdef PROBE_XNU_ENTRY
#define MACH_BASE XNU_VIRT_BASE
#define MACH_FIRST 0x1000u
#define MACH_LIMIT XNU_ARGS_OFFSET
#define MAX_SEGMENTS 16u
#define MAX_COMMANDS 32u
#define ENTRY_BYTES 12u
#else
#define MACH_BASE HANDOFF_LINK_BASE
#define MACH_FIRST HANDOFF_TEXT_OFFSET
#define MACH_LIMIT HANDOFF_ARGS_OFFSET
#define MAX_SEGMENTS 4u
#define MAX_COMMANDS (MAX_SEGMENTS + 1u)
#define ENTRY_BYTES 4u
#endif

extern const uint8_t fixture_start[] __attribute__((visibility("hidden")));
extern const uint8_t fixture_end[] __attribute__((visibility("hidden")));
#ifdef PROBE_ROOT_PAYLOAD
extern const uint8_t rootfs_start[] __attribute__((visibility("hidden")));
extern const uint8_t rootfs_end[] __attribute__((visibility("hidden")));
#endif
extern uintptr_t probe_base(void);

struct segment {
    uint32_t offset;
    uint32_t file_offset;
    uint32_t file_size;
    uint32_t vm_size;
    uint32_t protection;
};

struct macho_entry {
    uint32_t offset;
    uint32_t marker;
};

static uint32_t read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool parse_segment(const uint8_t *command, uint32_t bytes, uint32_t image_size,
                          uint32_t commands_end, struct segment *segment)
{
    if (bytes < 56u || (bytes - 56u) % 68u || read_u32(command + 48) != (bytes - 56u) / 68u)
        return false;
    uint32_t address = read_u32(command + 24);
    uint32_t end = MACH_BASE + MACH_LIMIT;
    if (address < MACH_BASE + MACH_FIRST || address >= end || (address & 3u))
        return false;

    segment->offset = address - MACH_BASE;
    segment->vm_size = read_u32(command + 28);
    segment->file_offset = read_u32(command + 32);
    segment->file_size = read_u32(command + 36);
    segment->protection = read_u32(command + 44);
    return segment->vm_size <= end - address &&
           segment->file_size <= segment->vm_size && segment->file_offset <= image_size &&
           segment->file_size <= image_size - segment->file_offset &&
           (!segment->file_size || segment->file_offset >= commands_end
#ifdef PROBE_XNU_ENTRY
            || (segment->offset == MACH_FIRST && !segment->file_offset &&
                segment->file_size >= commands_end && (segment->protection & EXECUTE))
#endif
           );
}

#ifdef PROBE_XNU_ENTRY
/* Metadata emitted by ld64 for this kernel. None participates in the entry call. */
static bool supported_metadata(uint32_t cmd, uint32_t size)
{
    switch (cmd) {
    case 2: return size == 24u;     /* LC_SYMTAB */
    case 0xb: return size == 80u;   /* LC_DYSYMTAB */
    case 0x1b: return size == 24u;  /* LC_UUID */
    case 0x25: return size == 16u;  /* LC_VERSION_MIN_IPHONEOS */
    case 0x26: return size == 16u;  /* LC_FUNCTION_STARTS */
    case 0x2a: return size == 16u;  /* LC_SOURCE_VERSION */
    default: return false;
    }
}
#endif

static bool parse_macho(const uint8_t *image, uint32_t size, struct segment segments[MAX_SEGMENTS],
                        unsigned *segment_count, struct macho_entry *result)
{
    const uint32_t header_size = 28;
    if (size < header_size || read_u32(image) != MACH_MAGIC || read_u32(image + 4) != MACH_ARM ||
        read_u32(image + 8) != MACH_ARM_V7 || read_u32(image + 12) != MACH_EXECUTE)
        return false;
    uint32_t count = read_u32(image + 16);
    uint32_t bytes = read_u32(image + 20);
    if (count < 2u || count > MAX_COMMANDS || bytes > size - header_size)
        return false;

    uint32_t cursor = header_size;
    uint32_t end = header_size + bytes;
    uint32_t entry = 0;
    *segment_count = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (end - cursor < 8u)
            return false;
        const uint8_t *command = image + cursor;
        uint32_t cmd = read_u32(command);
        uint32_t length = read_u32(command + 4);
        if (length < 8u || length > end - cursor || (length & 3u))
            return false;

        if (cmd == SEGMENT) {
            if (*segment_count >= MAX_SEGMENTS)
                return false;
            struct segment *segment = &segments[*segment_count];
            if (!parse_segment(command, length, size, end, segment))
                return false;
            if (!segment->vm_size) {
#ifdef PROBE_XNU_ENTRY
                cursor += length;
                continue;
#else
                return false;
#endif
            }
            for (unsigned prev = 0; prev < *segment_count; ++prev) {
                const struct segment *other = &segments[prev];
                if (segment->offset < other->offset + other->vm_size &&
                    other->offset < segment->offset + segment->vm_size)
                    return false;
            }
            ++*segment_count;
        } else if (cmd == UNIXTHREAD) {
            if (entry || length != 16u + ARM_THREAD_WORDS * 4u ||
                read_u32(command + 8) != ARM_THREAD_STATE ||
                read_u32(command + 12) != ARM_THREAD_WORDS)
                return false;
            entry = read_u32(command + 16 + 15u * 4u);
            if ((entry & 3u) || entry < MACH_BASE)
                return false;
#ifdef PROBE_XNU_ENTRY
        } else if (!supported_metadata(cmd, length)) {
#else
        } else {
#endif
            return false;
        }
        cursor += length;
    }

    if (cursor != end || !entry)
        return false;
    result->offset = entry - MACH_BASE;
    for (unsigned i = 0; i < *segment_count; ++i) {
        const struct segment *segment = &segments[i];
        if (!(segment->protection & EXECUTE) || result->offset < segment->offset ||
            segment->file_size < ENTRY_BYTES ||
            result->offset - segment->offset > segment->file_size - ENTRY_BYTES)
            continue;
#ifdef PROBE_XNU_ENTRY
        const uint8_t *code = image + segment->file_offset + (result->offset - segment->offset);
        uint32_t marker = result->marker = read_u32(code + 8);
        return (read_u32(code) & 0xff000000u) == 0xea000000u &&
               read_u32(code + 4) == 0x41313236u &&
               marker >= XNU_ENTRY_MARKER && marker <= XNU_PID1_MARKER;
#else
        return true;
#endif
    }
    return false;
}

#ifdef PROBE_XNU_ENTRY
static bool lz4_length(const uint8_t **source, const uint8_t *end, uint32_t *length)
{
    if (*length != 15u)
        return true;
    unsigned byte;
    do {
        if (*source == end || *length > UINT32_MAX - 255u)
            return false;
        byte = *(*source)++;
        *length += byte;
    } while (byte == 255u);
    return true;
}

static void copy_xnu_segment(uint8_t *dst, const uint8_t *src, uint32_t size);

#ifdef PROBE_TRANSPORT_LZ4
static void root_lz4_progress(uint32_t used, uint32_t *next, const char *stage)
{
    if (used < *next)
        return;
    /* Refresh LK's watchdog after a completed chunk. */
    volatile uint32_t *watchdog = (volatile uint32_t *)(uintptr_t)0x10007000u;
    if (watchdog[0] & 1u) {
        watchdog[2] = 0x1971u;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    if (((*next) & 0x1ffffffu) == 0)
        log_a1260_xnu_stage(stage, used);
    *next += 0x800000u;
}
#endif

static void copy_lz4_match(uint8_t *dst, uint32_t offset, uint32_t length)
{
    const uint8_t *src = dst - offset;
    if (offset == 1u) {
        const uint8_t byte = *src;
        const uint32_t word = byte * 0x01010101u;
        while (length && ((uintptr_t)dst & 3u)) {
            *dst++ = byte;
            --length;
        }
        while (length >= 4u) {
            *(uint32_t *)(uintptr_t)dst = word;
            dst += 4;
            length -= 4;
        }
        while (length--)
            *dst++ = byte;
    } else {
        while (offset >= 16u && length >= offset) {
            copy_xnu_segment(dst, src, offset);
            dst += offset;
            src += offset;
            length -= offset;
        }
        for (uint32_t i = 0; i < length; ++i)
            dst[i] = src[i];
    }
}

/* One raw LZ4 block, with all source and destination accesses bounded. */
static bool unpack_lz4_block(const uint8_t *source, const uint8_t *end, uint8_t *output,
                             uint32_t size, bool root)
{
    uint32_t used = 0;
#ifdef PROBE_TRANSPORT_LZ4
    uint32_t next = 0x800000u;
#else
    (void)root;
#endif
    while (source != end) {
        unsigned token = *source++;
        uint32_t literals = token >> 4;
        if (!lz4_length(&source, end, &literals) || literals > (uint32_t)(end - source) ||
            literals > size - used)
            return false;
        copy_xnu_segment(output + used, source, literals);
        used += literals;
        source += literals;
        if (source == end)
            break;
        if (end - source < 2)
            return false;
        uint32_t offset = (uint32_t)source[0] | (uint32_t)source[1] << 8;
        source += 2;
        uint32_t match = token & 15u;
        if (!offset || offset > used || size - used < 4u ||
            !lz4_length(&source, end, &match) || match > size - used - 4u)
            return false;
        match += 4u;
        while (match) {
            uint32_t chunk = match > 0x800000u ? 0x800000u : match;
            copy_lz4_match(output + used, offset, chunk);
            used += chunk;
            match -= chunk;
#ifdef PROBE_TRANSPORT_LZ4
            if (root)
                root_lz4_progress(used, &next, "root-lz4-progress");
#endif
        }
    }
    return used == size;
}

bool unpack_a1260_xnu(uint32_t *size)
{
    if (probe_base() != 0x80008000u)
        return false;
    uint8_t *output = (uint8_t *)(uintptr_t)XNU_SCRATCH;
    const uint8_t *source = fixture_start;
    const uint8_t *end = fixture_end;
    if ((uintptr_t)end - (uintptr_t)source < 13u || read_u32(source) != 0x314c4e58u)
        return false;
    *size = read_u32(source + 4);
    if (!*size || *size > XNU_MEM_SIZE || !unpack_lz4_block(source + 12, end, output, *size, false))
        return false;
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < *size; ++i)
        hash = (hash ^ output[i]) * 16777619u;
    return hash == read_u32(source + 8);
}

#ifdef PROBE_TRANSPORT_LZ4
bool unpack_a1260_lz4_root(void)
{
    const uint8_t *payload = (const uint8_t *)(uintptr_t)(PROBE_INITRD_ADDR + PROBE_TRANSPORT_OFFSET);
    uint8_t *output = (uint8_t *)(uintptr_t)XNU_TRANSPORT_RAMDISK_PA;
    const uint32_t size = PROBE_TRANSPORT_EXPANDED_SIZE;
    log_a1260_xnu_stage("root-lz4", size);
    if (!unpack_lz4_block(payload + 12, payload + PROBE_TRANSPORT_SIZE, output, size, true))
        return false;

    uint32_t a = 1, b = 0, used = 0, next = 0x800000u;
    while (used < size) {
        /* With at most 5552 bytes per group both Adler-32 sums fit in u32. */
        uint32_t limit = size - used > 5552u ? used + 5552u : size;
        while (used < limit) {
            a += output[used++];
            b += a;
        }
        a %= 65521u;
        b %= 65521u;
        root_lz4_progress(used, &next, "root-lz4-checksum");
    }
    if (((b << 16) | a) != PROBE_TRANSPORT_CHECKSUM ||
        output[1024] != 'H' || (output[1025] != '+' && output[1025] != 'X'))
        return false;
    log_a1260_xnu_stage("root-lz4-verified", size);
    return true;
}
#endif

/* XNU segments are word-aligned. Batch the copy across the uncached DRAM bus. */
static void copy_xnu_segment(uint8_t *dst, const uint8_t *src, uint32_t size)
{
    if (!(((uintptr_t)dst | (uintptr_t)src) & 3u)) {
        while (size >= 16u) {
            __asm__ volatile("ldmia %0!, {r0-r3}\n\tstmia %1!, {r0-r3}"
                             : "+r"(src), "+r"(dst) :: "r0", "r1", "r2", "r3", "memory");
            size -= 16u;
        }
    }
    for (uint32_t i = 0; i < size; ++i)
        dst[i] = src[i];
}
#endif

static void write_u32(uint8_t *data, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        data[i] = (uint8_t)(value >> (8u * i));
}

static uint8_t *adt_node(uint8_t *out, uint32_t properties, uint32_t children)
{
    write_u32(out, properties);
    write_u32(out + 4, children);
    return out + 8;
}

/* Only used with the fixed property names in make_adt. */
static void adt_name(uint8_t *out, const char *name)
{
    for (unsigned i = 0; i < 32; ++i) {
        out[i] = (uint8_t)*name;
        if (*name)
            ++name;
    }
}

static uint8_t *adt_string(uint8_t *out, const char *name, const char *value)
{
    adt_name(out, name);
    unsigned length = 0;
    do {
        out[36 + length++] = (uint8_t)*value;
    } while (*value++);
    write_u32(out + 32, length);
    while (length & 3u)
        out[36 + length++] = 0;
    return out + 36 + length;
}

static uint8_t *adt_words(uint8_t *out, const char *name, const uint32_t *values, unsigned count)
{
    adt_name(out, name);
    write_u32(out + 32, count * 4u);
    for (unsigned i = 0; i < count; ++i)
        write_u32(out + 36 + 4u * i, values[i]);
    return out + 36 + 4u * count;
}

static uint32_t make_adt(uint8_t *out, const struct a1260_platform *platform, bool iokit,
                         const char *boot_line, uint32_t rootfs_size)
{
    uint8_t *next = adt_node(out, iokit ? 5u : 3u, platform ? 3u : 1u);
    next = adt_string(next, "name", "device-tree");
    next = adt_string(next, "compatible", "aic,a1260");
    next = adt_string(next, "model", "A1260");
    if (iokit) {
        const uint32_t cells = 1;
        next = adt_words(next, "#address-cells", &cells, 1);
        next = adt_words(next, "#size-cells", &cells, 1);
    }
    next = adt_node(next, 4, 1);
    next = adt_string(next, "name", "chosen");
    next = adt_string(next, "boot-args", boot_line);
    {
        const uint32_t disp_scale = 2;
        const uint32_t disp_rot = 0;
        next = adt_words(next, "display-scale", &disp_scale, 1);
        next = adt_words(next, "display-rotation", &disp_rot, 1);
    }
#ifdef PROBE_ROOT_TRANSPORT
    next = adt_node(next, 3u, 0);
#else
    next = adt_node(next, rootfs_size ? 2u : 1u, 0);
#endif
    next = adt_string(next, "name", "memory-map");
    if (rootfs_size) {
#ifdef PROBE_ROOT_TRANSPORT
        const uint32_t rootfs_range[] = {XNU_TRANSPORT_RAMDISK_PA, rootfs_size};
#ifdef PROBE_TRANSPORT_LZ4
        next = adt_words(next, "A1260ExternalRAMDisk", rootfs_range, 2);
#else
        const uint32_t compressed_range[] = {PROBE_INITRD_ADDR + PROBE_TRANSPORT_OFFSET, PROBE_TRANSPORT_SIZE,
                                             XNU_TRANSPORT_RAMDISK_PA, rootfs_size};
        next = adt_words(next, "A1260CompressedRAMDisk", compressed_range, 4);
#endif
#else
        const uint32_t rootfs_range[] = {XNU_PHYS_BASE + XNU_RAMDISK_OFFSET, rootfs_size};
#endif
        next = adt_words(next, "RAMDisk", rootfs_range, 2);
    }
    if (platform) {
        next = adt_node(next, 2, 0);
        next = adt_string(next, "name", "timer");
        next = adt_words(next, "clock-frequency", &platform->timer_hz, 1);
        next = adt_node(next, 2, 0);
        next = adt_string(next, "name", "interrupt-controller");
        if (iokit) {
            const uint32_t gic_reg[] = {platform->gic_distributor, 0x1000, platform->gic_cpu_interface, 0x1000};
            next = adt_words(next, "reg", gic_reg, 4);
        } else {
            const uint32_t gic_reg[] = {platform->gic_distributor, platform->gic_cpu_interface};
            next = adt_words(next, "reg", gic_reg, 2);
        }
    }
    return (uint32_t)(next - out);
}

#ifdef PROBE_XNU_ENTRY
bool prepare_a1260_xnu(uint32_t size, const struct darwin_video *video,
                      const struct a1260_platform *platform,
                      struct darwin_handoff *handoff)
{
    uint32_t base = XNU_PHYS_BASE;
    uint32_t args_offset = XNU_ARGS_OFFSET;
    uint32_t virt_base = XNU_VIRT_BASE;
    uint32_t phys_base = XNU_PHYS_BASE;
    uint32_t mem_size = XNU_MEM_SIZE;
    const uint8_t *image = (const uint8_t *)(uintptr_t)XNU_SCRATCH;
#else
bool prepare_darwin_handoff(const struct darwin_video *video, struct darwin_handoff *handoff)
{
    uintptr_t base = probe_base();
    if ((base & (HANDOFF_MEM_SIZE - 1u)) != HANDOFF_LK_OFFSET)
        return false;
    uint32_t args_offset = HANDOFF_ARGS_OFFSET;
    uint32_t virt_base = HANDOFF_VIRT_BASE;
    uint32_t phys_base = (uint32_t)base - HANDOFF_LK_OFFSET;
    uint32_t mem_size = HANDOFF_MEM_SIZE;
    const uint8_t *image = fixture_start;
    uint32_t size = (uint32_t)((uintptr_t)fixture_end - (uintptr_t)fixture_start);
    const struct a1260_platform *platform = NULL;
#endif
    struct segment segments[MAX_SEGMENTS];
    unsigned count;
    struct macho_entry entry;
    if (!parse_macho(image, size, segments, &count, &entry))
        return false;

    uint8_t *workspace = (uint8_t *)(uintptr_t)base;
    uint32_t rootfs_size = 0;
    const char *boot_line = HANDOFF_BOOT_LINE;
#ifdef PROBE_XNU_ENTRY
    uint32_t marker = entry.marker;
#ifdef PROBE_ROOT_PAYLOAD
    rootfs_size = (uint32_t)((uintptr_t)rootfs_end - (uintptr_t)rootfs_start);
    if (marker < XNU_BSD_ROOT_MARKER || rootfs_size < 4096u || rootfs_size % 4096u ||
        rootfs_size > XNU_VM_ARGS_OFFSET - XNU_RAMDISK_OFFSET ||
        rootfs_start[1024] != 'H' ||
        (rootfs_start[1025] != '+' && rootfs_start[1025] != 'X'))
        return false;
#elif defined(PROBE_ROOT_TRANSPORT)
    if (marker != XNU_PID1_MARKER)
        return false;
    rootfs_size = PROBE_TRANSPORT_EXPANDED_SIZE;
#elif defined(PROBE_EMMC_ROOT)
    if (marker != XNU_PID1_MARKER)
        return false;
    rootfs_size = 0;
#else
    if (marker >= XNU_BSD_ROOT_MARKER)
        return false;
#endif
#if defined(PROBE_ROOT_PAYLOAD) || defined(PROBE_ROOT_TRANSPORT)
    /* The 32 MiB window requires a nonzero 4 KiB mbuf reserve. */
#ifdef PROBE_LAUNCHD
#define PID1_BOOT_ARGS " keepsyms=1 init=/sbin/launchd a1260_live_log=1"
#else
#define PID1_BOOT_ARGS " keepsyms=1 init=/a1260-init"
#endif
    boot_line = marker == XNU_PID1_MARKER ?
        HANDOFF_BOOT_LINE " rd=md0 ncl=516" PID1_BOOT_ARGS :
        HANDOFF_BOOT_LINE " rd=md0 ncl=516";
#elif defined(PROBE_EMMC_ROOT)
    boot_line = HANDOFF_BOOT_LINE " rd=a1260root ncl=2048 keepsyms=1 init=/sbin/launchd a1260_live_log=1 a1260_emmc_root=1 fips_mode=0 launchctl_enforce_codesign=0";
#endif
    if (marker >= XNU_VM_MARKER) {
        args_offset = XNU_VM_ARGS_OFFSET;
        uint32_t segment_end = rootfs_size ? XNU_RAMDISK_OFFSET : args_offset;
        for (unsigned i = 0; i < count; ++i) {
            if (segments[i].offset + segments[i].vm_size > segment_end)
                return false;
        }
    }
    /* Loaded segments no longer need the decompression buffer after the copy. */
    if (marker >= XNU_MACH_VM_MARKER)
        mem_size = XNU_END - XNU_PHYS_BASE;
    if (marker >= XNU_ARM_INIT_MARKER) {
        if (platform->timer_hz != 13000000u || platform->gic_distributor != 0x10211000u ||
            platform->gic_cpu_interface != 0x10212000u) {
            log_a1260_xnu_stage("platform-invalid", platform->timer_hz);
            return false;
        }
    } else {
        platform = NULL;
    }
    log_a1260_xnu_stage("parsed", count);
#else
    /* Seed the BSS word so a successful fixture also proves zero-fill. */
    *(volatile uint32_t *)(base + HANDOFF_BSS_OFFSET) = 0xa1260u;
#endif
    for (unsigned i = 0; i < count; ++i) {
        const struct segment *segment = &segments[i];
        uint8_t *dst = workspace + segment->offset;
#ifdef PROBE_XNU_ENTRY
        log_a1260_xnu_stage("segment", base + segment->offset);
        copy_xnu_segment(dst, image + segment->file_offset, segment->file_size);
#else
        for (unsigned j = 0; j < segment->file_size; ++j)
            dst[j] = image[segment->file_offset + j];
#endif
        for (unsigned j = segment->file_size; j < segment->vm_size; ++j)
            dst[j] = 0;
    }

    uint32_t adt_offset = args_offset + HANDOFF_ADT_OFFSET - HANDOFF_ARGS_OFFSET;
#ifdef PROBE_XNU_ENTRY
    log_a1260_xnu_stage("args", base + args_offset);
#endif
#ifdef PROBE_XNU_ENTRY
    bool iokit = marker >= XNU_IOKIT_MARKER;
#else
    bool iokit = false;
#endif
#ifdef PROBE_ROOT_PAYLOAD
    copy_xnu_segment(workspace + XNU_RAMDISK_OFFSET, rootfs_start, rootfs_size);
    log_a1260_xnu_stage("ramdisk", base + XNU_RAMDISK_OFFSET);
#endif
    uint32_t adt_length = make_adt(workspace + adt_offset, platform, iokit, boot_line, rootfs_size);
    struct darwin_boot_args *args = (struct darwin_boot_args *)(workspace + args_offset);
    for (unsigned i = 0; i < sizeof(*args); ++i)
        ((uint8_t *)args)[i] = 0;
    args->revision = 1;
    args->version = 2;
    args->virt_base = virt_base;
    args->phys_base = phys_base;
    args->mem_size = mem_size;
    args->top_of_kernel_data = (base + adt_offset + HANDOFF_ADT_CAPACITY + 0x3fffu) & ~0x3fffu;
    if (video)
        args->video = *video;
    args->adt = MACH_BASE + adt_offset;
    args->adt_length = adt_length;
    for (unsigned i = 0; boot_line[i]; ++i)
        args->command_line[i] = boot_line[i];

#ifdef PROBE_XNU_ENTRY
    handoff->mmu = NULL;
    handoff->arm_init = NULL;
    handoff->hardware = NULL;
    handoff->gpt_irq = NULL;
    handoff->cpu_irq = NULL;
    handoff->platform_clock = NULL;
    handoff->vm = NULL;
    handoff->mach_vm = NULL;
    handoff->scheduler = NULL;
    handoff->timed_wait = NULL;
    handoff->iokit = NULL;
    handoff->bsd_root = NULL;
    handoff->verify_pid1 = marker == XNU_PID1_MARKER;
    if (marker != XNU_ENTRY_MARKER) {
        handoff->mmu = (volatile struct xnu_mmu_witness *)(workspace + args_offset + XNU_MMU_WITNESS_OFFSET);
        *handoff->mmu = (struct xnu_mmu_witness){0};
    }
    if (marker >= XNU_ARM_INIT_MARKER && marker < XNU_VM_MARKER) {
        handoff->arm_init = (volatile struct xnu_arm_init_witness *)(workspace + args_offset + XNU_ARM_INIT_WITNESS_OFFSET);
        handoff->arm_init->phase = 0;
        handoff->arm_init->stack_va = 0;
        handoff->arm_init->platform.timer_hz = 0;
        handoff->arm_init->platform.gic_distributor = 0;
        handoff->arm_init->platform.gic_cpu_interface = 0;
    }
    if (marker >= XNU_HARDWARE_MARKER && marker < XNU_VM_MARKER) {
        volatile uint8_t *sample = workspace + args_offset + XNU_HARDWARE_WITNESS_OFFSET;
        handoff->hardware = (volatile struct xnu_hardware_witness *)sample;
        for (unsigned i = 0; i < sizeof(*handoff->hardware); ++i)
            sample[i] = 0;
    }
    if (marker >= XNU_GPT_IRQ_MARKER && marker < XNU_VM_MARKER) {
        volatile uint8_t *sample = workspace + args_offset + XNU_GPT_IRQ_WITNESS_OFFSET;
        handoff->gpt_irq = (volatile struct xnu_gpt_irq_witness *)sample;
        for (unsigned i = 0; i < sizeof(*handoff->gpt_irq); ++i)
            sample[i] = 0;
    }
    if (marker >= XNU_CPU_IRQ_MARKER && marker < XNU_VM_MARKER) {
        volatile uint8_t *sample = workspace + args_offset + XNU_CPU_IRQ_OFFSET;
        handoff->cpu_irq = (volatile struct xnu_cpu_irq_witness *)sample;
        for (unsigned i = 0; i < sizeof(*handoff->cpu_irq); ++i)
            sample[i] = 0;
    }
    if (marker == XNU_PLATFORM_CLOCK_MARKER) {
        volatile uint8_t *sample = workspace + args_offset + XNU_PLATFORM_CLOCK_OFFSET;
        handoff->platform_clock = (volatile struct xnu_platform_clock_witness *)sample;
        for (unsigned i = 0; i < sizeof(*handoff->platform_clock); ++i)
            sample[i] = 0;
    }
    if (marker >= XNU_VM_MARKER) {
        volatile uint8_t *sample = workspace + args_offset + XNU_VM_WITNESS_OFFSET;
        handoff->vm = (volatile struct xnu_vm_witness *)sample;
        for (unsigned i = 0; i < sizeof(*handoff->vm); ++i)
            sample[i] = 0;
    }
    if (marker >= XNU_MACH_VM_MARKER) {
        volatile uint8_t *sample = workspace + args_offset + XNU_MACH_VM_OFFSET;
        handoff->mach_vm = (volatile struct xnu_mach_vm_witness *)sample;
        for (unsigned i = 0; i < sizeof(*handoff->mach_vm); ++i)
            sample[i] = 0;
    }
    if (marker >= XNU_SCHED_MARKER) {
        volatile uint8_t *sample = workspace + args_offset + XNU_SCHED_OFFSET;
        handoff->scheduler = (volatile struct xnu_sched_witness *)sample;
        for (unsigned i = 0; i < sizeof(*handoff->scheduler); ++i)
            sample[i] = 0;
    }
    if (marker >= XNU_TIMED_WAIT_MARKER) {
        volatile uint8_t *sample = workspace + args_offset + XNU_TIMED_WAIT_OFFSET;
        if (marker == XNU_TIMED_WAIT_MARKER)
            handoff->timed_wait = (volatile struct xnu_timed_wait_witness *)sample;
        for (unsigned i = 0; i < sizeof(struct xnu_timed_wait_witness); ++i)
            sample[i] = 0;
    }
    if (marker >= XNU_IOKIT_MARKER) {
        volatile uint8_t *sample = workspace + args_offset + XNU_IOKIT_OFFSET;
        handoff->iokit = (volatile struct xnu_iokit_witness *)sample;
        for (unsigned i = 0; i < sizeof(*handoff->iokit); ++i)
            sample[i] = 0;
    }
    if (marker >= XNU_BSD_ROOT_MARKER) {
        volatile uint8_t *sample = workspace + args_offset + XNU_BSD_ROOT_OFFSET;
        handoff->bsd_root = (volatile struct xnu_bsd_root_witness *)sample;
        for (unsigned i = 0; i < sizeof(*handoff->bsd_root); ++i)
            sample[i] = 0;
    }
#endif
    /* D-cache stays off. Invalidate I-cache before calling copied code. */
    uint32_t zero = 0;
    __asm__ volatile("dsb sy\n\tmcr p15, 0, %0, c7, c5, 0\n\tdsb sy\n\tisb sy"
                     :: "r"(zero) : "memory");
    handoff->args = args;
    handoff->entry = (uint32_t (*)(const struct darwin_boot_args *))(workspace + entry.offset);
    return true;
}
