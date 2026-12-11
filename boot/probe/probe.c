#include <stdbool.h>
#include <stdint.h>

#include "handoff.h"

#define RAM_FIRST 0x80000000u
#define RAM_END 0xbfa00000u
#define FB_END 0xc0000000u
#define LOG_BASE 0x83fbf000u
#define LOG_SIZE 0x10000u
#define LOG_SIGNATURE 0x43474244u
#define OVL_BASE 0x14007000u
#define RDMA_BASE 0x14009000u
#define WIDTH 480u
#define HEIGHT 800u
#define PITCH (WIDTH * 4u)

#ifdef PROBE_ROOT_TRANSPORT
struct a1260_initrd {
    uint32_t start;
    uint32_t end;
    uint8_t *end_cell;
};
#endif

struct ramoops {
    uint32_t signature;
    uint32_t head;
    uint32_t size;
    char data[LOG_SIZE - 12u];
};

struct log_line {
    char data[256];
    unsigned length;
};

static uint32_t be32(const uint8_t *bytes)
{
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
           ((uint32_t)bytes[2] << 8) | bytes[3];
}

static bool property_is(const uint8_t *data, unsigned length, const char *name)
{
    while (length && *name && *data == (uint8_t)*name) {
        ++name;
        ++data;
        --length;
    }
    return length && *data == 0 && *name == 0;
}

#ifdef PROBE_XNU_ENTRY
static bool overlaps_range(uint32_t start, uint32_t size, uint32_t first, uint32_t end)
{
    return size && start < end && (start >= first || size > first - start);
}

static bool xnu_overlaps(uint32_t start, uint32_t size)
{
    if (overlaps_range(start, size, XNU_PHYS_BASE, XNU_END))
        return true;
#ifdef PROBE_ROOT_TRANSPORT
    const uint32_t input_end =
        (PROBE_INITRD_ADDR + PROBE_TRANSPORT_OFFSET + PROBE_TRANSPORT_SIZE + 0xfffffu) & ~0xfffffu;
    const uint32_t output_end = (XNU_TRANSPORT_RAMDISK_PA + PROBE_TRANSPORT_EXPANDED_SIZE + 0xfffffu) & ~0xfffffu;
    return overlaps_range(start, size, PROBE_INITRD_ADDR, input_end) ||
           overlaps_range(start, size, XNU_TRANSPORT_RAMDISK_PA, output_end);
#else
    return false;
#endif
}

/* Both DTs accepted by this probe use two address cells and two size cells. */
static bool xnu_reg_safe(const uint8_t *reg, uint32_t length)
{
    if (!length || (length & 15u))
        return false;
    for (; length; reg += 16, length -= 16) {
        if (!be32(reg) && (be32(reg + 8) || xnu_overlaps(be32(reg + 4), be32(reg + 12))))
            return false;
    }
    return true;
}

static bool xnu_reserve_map_safe(const uint8_t *fdt, uint32_t end, uint32_t cursor)
{
    if (cursor < 40u || (cursor & 7u) || cursor > end)
        return false;
    while (end - cursor >= 16u) {
        const uint8_t *entry = fdt + cursor;
        if (!(be32(entry) | be32(entry + 4) | be32(entry + 8) | be32(entry + 12)))
            return true;
        if (!xnu_reg_safe(entry, 16u))
            return false;
        cursor += 16u;
    }
    return false;
}
#endif

/* Accept the LK vendor DT or the WT6580 board DT with its console reserved. */
static bool a1260_fdt(uint32_t address
#ifdef PROBE_XNU_ENTRY
                     , bool *xnu_memory_safe, struct a1260_platform *platform
#endif
#ifdef PROBE_ROOT_TRANSPORT
                     , struct a1260_initrd *initrd
#endif
                     )
{
    if ((address & 3u) || address < RAM_FIRST || address > RAM_END - 40u)
        return false;

    const uint8_t *fdt = (const uint8_t *)(uintptr_t)address;
    if (be32(fdt) != 0xd00dfeedu)
        return false;

    uint32_t total = be32(fdt + 4);
    uint32_t nodes = be32(fdt + 8);
    uint32_t names = be32(fdt + 12);
    uint32_t names_size = be32(fdt + 32);
    uint32_t nodes_size = be32(fdt + 36);
    if (total < 40u || total > 0x80000u || total > RAM_END - address ||
        (address < LOG_BASE + LOG_SIZE && address + total > LOG_BASE) ||
        be32(fdt + 20) < 17u || nodes < 40u || names < 40u ||
        (nodes & 3u) || (nodes_size & 3u) ||
        nodes > total || nodes_size > total - nodes ||
        names > total || names_size > total - names)
        return false;

    const uint8_t *node = fdt + nodes;
    const uint8_t *limit = node + nodes_size;
    unsigned depth = 0;
    bool mt6580 = false;
    bool memory = false;
    bool memory_layout = false;
    bool reserved = false;
    bool console = false;
    unsigned zone = 0;
    unsigned checks = 0;
#ifdef PROBE_XNU_ENTRY
    bool scratch_safe = !xnu_overlaps(address, total) &&
                        xnu_reserve_map_safe(fdt, nodes < names ? nodes : names, be32(fdt + 16));
    unsigned root_cells = 0;
    unsigned reserve_cells = 0;
    bool timer = false;
    bool gic = false;
#endif
#if defined(PROBE_XNU_ENTRY) || defined(PROBE_ROOT_TRANSPORT)
    bool chosen = false;
    unsigned initrd_fields = 0;
    uint32_t initrd_start = 0;
    uint32_t initrd_end = 0;
#endif

    while ((unsigned)(limit - node) >= 4u) {
        uint32_t token = be32(node);
        node += 4;
        if (token == 1u) {
            const uint8_t *name = node;
            while (node != limit && *node)
                ++node;
            if (node == limit)
                return false;
            unsigned length = (unsigned)(node - name) + 1u;
            unsigned aligned = (length + 3u) & ~3u;
            if (aligned > (unsigned)(limit - name))
                return false;
            if (++depth == 2u) {
                memory = property_is(name, length, "memory");
                reserved = property_is(name, length, "reserved-memory");
#if defined(PROBE_XNU_ENTRY) || defined(PROBE_ROOT_TRANSPORT)
                chosen = property_is(name, length, "chosen");
#endif
#ifdef PROBE_XNU_ENTRY
                timer = property_is(name, length, "timer") || property_is(name, length, "arch-timer");
                gic = property_is(name, length, "interrupt-controller@10210000") ||
                      property_is(name, length, "interrupt-controller@10211000");
#endif
            } else if (depth == 3u && reserved) {
                if (property_is(name, length, "pstore-reserved-memory@83f10000"))
                    zone = 1;
                if (property_is(name, length, "ramoops@83fbf000"))
                    zone = 2;
                checks = 0;
            }
            node = name + aligned;
        } else if (token == 2u) {
            if (!depth)
                return false;
            if (depth == 3u && zone) {
                console |= zone == 1 ? checks == 1u : checks == 3u;
                zone = 0;
            }
            --depth;
        } else if (token == 3u) {
            if ((unsigned)(limit - node) < 8u)
                return false;
            uint32_t length = be32(node);
            uint32_t offset = be32(node + 4);
            node += 8;
            if (length > (unsigned)(limit - node) || ((length + 3u) & ~3u) > (unsigned)(limit - node) ||
                offset >= names_size)
                return false;
            const uint8_t *name = fdt + names + offset;
            unsigned left = names_size - offset;
#ifdef PROBE_XNU_ENTRY
            if (depth == 1u || (depth == 2u && reserved)) {
                unsigned *cells = depth == 1u ? &root_cells : &reserve_cells;
                if (length == 4u && be32(node) == 2u) {
                    if (property_is(name, left, "#address-cells"))
                        *cells |= 1u;
                    if (property_is(name, left, "#size-cells"))
                        *cells |= 2u;
                }
            }
            if (depth == 3u && reserved && property_is(name, left, "reg"))
                scratch_safe &= xnu_reg_safe(node, length);
            if (depth == 2u && timer && length == 4u && property_is(name, left, "clock-frequency"))
                platform->timer_hz = be32(node);
            if (depth == 2u && gic && length >= 32u && !(length & 15u) &&
                property_is(name, left, "reg") && !be32(node) && !be32(node + 8) &&
                !be32(node + 16) && !be32(node + 24) &&
                be32(node + 12) >= 0x1000u && be32(node + 28) >= 0x1000u) {
                platform->gic_distributor = be32(node + 4);
                platform->gic_cpu_interface = be32(node + 20);
            }
#endif
#if defined(PROBE_XNU_ENTRY) || defined(PROBE_ROOT_TRANSPORT)
            if (depth == 2u && chosen) {
                bool start = property_is(name, left, "linux,initrd-start");
                if (start || property_is(name, left, "linux,initrd-end")) {
                    unsigned bit = start ? 1u : 2u;
                    if ((initrd_fields & bit) || (length != 4u && (length != 8u || be32(node)))) {
#ifdef PROBE_XNU_ENTRY
                        scratch_safe = false;
#endif
                        initrd_fields |= 4u;
                    } else {
                        if (start)
                            initrd_start = be32(node + length - 4u);
                        else {
                            initrd_end = be32(node + length - 4u);
#ifdef PROBE_ROOT_TRANSPORT
                            initrd->end_cell = (uint8_t *)(uintptr_t)(node + length - 4u);
#endif
                        }
                        initrd_fields |= bit;
                    }
                }
            }
#endif
            if (depth == 1u && property_is(name, left, "compatible")) {
                for (unsigned start = 0; start < length; ++start) {
                    if (start && node[start - 1] != 0)
                        continue;
                    mt6580 |= property_is(node + start, length - start, "mediatek,MT6580") ||
                              property_is(node + start, length - start, "mediatek,mt6580");
                }
            }
            if (depth == 2u && memory && length == 16u && property_is(name, left, "reg") &&
                be32(node) == 0 && be32(node + 4) == RAM_FIRST &&
                be32(node + 8) == 0 && be32(node + 12) == RAM_END - RAM_FIRST)
                memory_layout = true;

            if (depth == 3u && zone) {
                if (length == 16u && property_is(name, left, "reg") &&
                    be32(node) == 0 && be32(node + 8) == 0 &&
                    ((zone == 1 && be32(node + 4) == 0x83f10000u && be32(node + 12) == 0xe0000u) ||
                     (zone == 2 && be32(node + 4) == LOG_BASE && be32(node + 12) == LOG_SIZE)))
                    checks |= 1u;
                if (length == 4u && property_is(name, left, "console-size") &&
                    be32(node) == LOG_SIZE)
                    checks |= 2u;
                if (zone == 2 && length == 4u && be32(node) &&
                    (property_is(name, left, "ecc-size") || property_is(name, left, "record-size") ||
                     property_is(name, left, "pmsg-size") || property_is(name, left, "ftrace-size")))
                    checks |= 4u;
            }
            node += (length + 3u) & ~3u;
        } else if (token == 9u) {
#ifdef PROBE_XNU_ENTRY
            bool initrd_safe;
#ifdef PROBE_ROOT_TRANSPORT
            initrd_safe = initrd_fields == 3u && initrd_start == PROBE_INITRD_ADDR &&
                initrd_end == initrd_start + PROBE_TRANSPORT_OFFSET + PROBE_TRANSPORT_SIZE;
#else
            initrd_safe = !initrd_fields || (initrd_fields == 3u &&
                initrd_start == 0x84000000u && initrd_end >= initrd_start && initrd_end <= XNU_PHYS_BASE);
#endif
            *xnu_memory_safe = scratch_safe && root_cells == 3u && reserve_cells == 3u &&
                               initrd_safe;
#endif
#ifdef PROBE_ROOT_TRANSPORT
            if (initrd_fields == 3u && initrd_start >= RAM_FIRST && initrd_end >= initrd_start &&
                initrd_end <= RAM_END && (initrd_end <= address || initrd_start >= address + total)) {
                initrd->start = initrd_start;
                initrd->end = initrd_end;
            }
#endif
            return depth == 0 && mt6580 && memory_layout && console;
        } else if (token != 4u) {
            return false;
        }
    }
    return false;
}

static void append_text(struct log_line *line, const char *text)
{
    while (*text && line->length < sizeof(line->data))
        line->data[line->length++] = *text++;
}

static void append_hex(struct log_line *line, const char *label, uint32_t value)
{
    append_text(line, label);
    for (unsigned shift = 32; shift; shift -= 4) {
        if (line->length == sizeof(line->data))
            return;
        line->data[line->length++] = "0123456789abcdef"[(value >> (shift - 4)) & 15u];
    }
}

static void save_console(const struct log_line *line)
{
    volatile struct ramoops *log = (volatile struct ramoops *)(uintptr_t)LOG_BASE;
    uint32_t head = log->head;
    uint32_t size = log->size;
    const unsigned capacity = sizeof(log->data);
    if (log->signature != LOG_SIGNATURE || size > capacity || head >= capacity ||
        (size < capacity && head != size)) {
        head = 0;
        size = 0;
    }
    for (unsigned index = 0; index < line->length; ++index) {
        log->data[head++] = line->data[index];
        if (head == capacity)
            head = 0;
    }
    unsigned used = size + line->length;
    __asm__ volatile("dsb sy" ::: "memory");
    log->head = head;
    log->size = used > capacity ? capacity : used;
    log->signature = LOG_SIGNATURE;
    __asm__ volatile("dsb sy" ::: "memory");
}

#ifdef PROBE_ROOT_TRANSPORT
static bool check_root_transport(const struct a1260_initrd *initrd)
{
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-PROBE root-transport");
    append_hex(&line, " start=", initrd->start);
    append_hex(&line, " end=", initrd->end);

    /* Give Android its original initrd even if the appended payload is truncated. */
    uint32_t android_end = PROBE_INITRD_ADDR + PROBE_ANDROID_INITRD_SIZE;
    bool android_range = initrd->start == PROBE_INITRD_ADDR && initrd->end >= android_end;
    if (android_range) {
        for (unsigned i = 0; i < 4; ++i)
            initrd->end_cell[i] = (uint8_t)(android_end >> (24u - i * 8u));
        append_hex(&line, " linux_end=", android_end);
    }
    bool expected_range = android_range &&
        initrd->end == initrd->start + PROBE_TRANSPORT_OFFSET + PROBE_TRANSPORT_SIZE;
    if (!expected_range) {
        append_text(&line, " status=range-mismatch\n");
        save_console(&line);
        return false;
    }

    const uint8_t *payload = (const uint8_t *)(uintptr_t)(initrd->start + PROBE_TRANSPORT_OFFSET);
#ifdef PROBE_TRANSPORT_LZ4
    append_hex(&line, " lz4=", (uint32_t)(uintptr_t)payload);
    bool sampled = __builtin_bswap32(be32(payload)) == XNU_ROOT_LZ4_MAGIC &&
        __builtin_bswap32(be32(payload + 4)) == PROBE_TRANSPORT_EXPANDED_SIZE &&
        __builtin_bswap32(be32(payload + 8)) == PROBE_TRANSPORT_CHECKSUM;
#else
    const uint8_t *footer = payload + PROBE_TRANSPORT_SIZE - 8u;
    append_hex(&line, " gzip=", (uint32_t)(uintptr_t)payload);
    bool sampled = payload[0] == 0x1f && payload[1] == 0x8b && payload[2] == 8 &&
        __builtin_bswap32(be32(footer)) == PROBE_TRANSPORT_CHECKSUM &&
        __builtin_bswap32(be32(footer + 4)) == PROBE_TRANSPORT_EXPANDED_SIZE;
#endif
    append_hex(&line, " bytes=", PROBE_TRANSPORT_SIZE);
    append_text(&line, sampled ? " status=sampled\n" : " status=compression-mismatch\n");
    save_console(&line);
    return sampled;
}
#endif

static uint32_t reg32(uint32_t base, unsigned offset)
{
    return *(const volatile uint32_t *)(uintptr_t)(base + offset);
}

static uint32_t color(uint32_t rgb, bool swap)
{
    if (swap)
        rgb = ((rgb & 0xffu) << 16) | (rgb & 0xff00u) | ((rgb >> 16) & 0xffu);
    return 0xff000000u | rgb;
}

static void fill(volatile uint32_t *fb, unsigned x, unsigned y,
                 unsigned width, unsigned height, uint32_t pixel)
{
    for (unsigned row = y; row < y + height; ++row)
        for (unsigned col = x; col < x + width; ++col)
            fb[row * WIDTH + col] = pixel;
}

/* 5x7 capitals for the two short on-device messages. */
static const char glyphs[] = " 0126ABCEILNOPRTXU";
static const uint8_t pixels[][7] = {
    {0,0,0,0,0,0,0}, {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14},
    {14,17,1,2,4,8,31}, {6,8,16,30,17,17,14}, {14,17,17,31,17,17,17},
    {30,17,17,30,17,17,30}, {14,17,16,16,16,17,14}, {31,16,16,30,16,16,31},
    {14,4,4,4,4,4,14}, {16,16,16,16,16,16,31}, {17,25,21,19,17,17,17},
    {14,17,17,17,17,17,14}, {30,17,17,30,16,16,16}, {30,17,17,30,20,18,17},
    {31,4,4,4,4,4,4}, {17,17,10,4,10,17,17}, {17,17,17,17,17,17,14},
};

static void draw_text(volatile uint32_t *fb, const char *text,
                      unsigned x, unsigned y, uint32_t ink)
{
    const unsigned scale = 5;
    for (; *text; ++text, x += 6 * scale) {
        unsigned glyph = 0;
        while (glyphs[glyph] && glyphs[glyph] != *text)
            ++glyph;
        if (!glyphs[glyph])
            continue;
        for (unsigned row = 0; row < 7; ++row)
            for (unsigned col = 0; col < 5; ++col)
                if (pixels[glyph][row] & (16u >> col))
                    fill(fb, x + col * scale, y + row * scale, scale, scale, ink);
    }
}

static bool draw_probe(struct log_line *line, struct darwin_video *video)
{
    uint32_t enable = reg32(OVL_BASE, 0x00c);
    uint32_t layers = reg32(OVL_BASE, 0x02c) & 15u;
    uint32_t roi = reg32(OVL_BASE, 0x020);
    uint32_t rdma = reg32(RDMA_BASE, 0x010);
    append_hex(line, " ovl=", enable);
    append_hex(line, " layers=", layers);
    append_hex(line, " rdma=", rdma);
    if (!(enable & 1u) || !layers || (rdma & 3u) != 1u)
        return false;

    unsigned layer = 3;
    while (!(layers & (1u << layer)))
        --layer;
    unsigned offset = 0x20u * layer;
    uint32_t config = reg32(OVL_BASE, 0x030 + offset);
    uint32_t size = reg32(OVL_BASE, 0x038 + offset);
    uint32_t position = reg32(OVL_BASE, 0x03c + offset);
    uint32_t pitch = reg32(OVL_BASE, 0x044 + offset) & 0xffffu;
    uint32_t address = reg32(OVL_BASE, 0xf40 + offset);
    append_hex(line, " fb=", address);
    append_hex(line, " pitch=", pitch);
    append_hex(line, " cfg=", config);
    /* Only the full-screen ARGB8888 memory plane tested on WT6580. */
    const uint32_t disallowed = (1u << 30) | (3u << 28) | (1u << 25) | (3u << 9);
    if (roi != (WIDTH | (HEIGHT << 16)) || size != roi || position ||
        ((config >> 12) & 15u) != 2u || (config & disallowed) ||
        ((config & 0x100u) && (config & 0xffu) != 0xffu) ||
        pitch != PITCH || (address & 3u) || address < RAM_END ||
        address > FB_END - PITCH * HEIGHT)
        return false;

    video->base = address;
    video->display = 1;
    video->row_bytes = pitch;
    video->width = WIDTH;
    video->height = HEIGHT;
    video->depth = 32;
    bool swap = (config & (1u << 24)) != 0;
    volatile uint32_t *fb = (volatile uint32_t *)(uintptr_t)address;
    fill(fb, 0, 0, WIDTH, HEIGHT, color(0x132338, swap));
    fill(fb, 0, 0, WIDTH, 24, color(0x45d19c, swap));
    fill(fb, 0, HEIGHT - 24, WIDTH, 24, color(0x45d19c, swap));
    draw_text(fb, "A1260 PROBE", 76, 308, 0xffffffffu);
    draw_text(fb, "LINUX NEXT", 91, 365, 0xffffffffu);
    fill(fb, 84, 465, 104, 48, color(0xfa4141, swap));
    fill(fb, 188, 465, 104, 48, color(0x45d19c, swap));
    fill(fb, 292, 465, 104, 48, color(0x4897ff, swap));
    __asm__ volatile("dsb sy" ::: "memory");
    return true;
}

#ifndef PROBE_DRAW_SCREEN
#define PROBE_DRAW_SCREEN 1
#endif

#ifndef PROBE_HOLD
#define PROBE_HOLD 390000000u
#endif

#ifdef PROBE_XNU_ENTRY
void log_a1260_xnu_stage(const char *stage, uint32_t value)
{
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=");
    append_text(&line, stage);
    append_hex(&line, " value=", value);
    append_text(&line, "\n");
    save_console(&line);
}

struct mmu_registers {
    uint32_t sctlr;
    uint32_t ttbr0;
    uint32_t ttbr1;
    uint32_t ttbcr;
    uint32_t dacr;
    uint32_t vbar;
};

static void read_mmu_registers(struct mmu_registers *regs)
{
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0\n\t"
                     "mrc p15, 0, %1, c2, c0, 0\n\t"
                     "mrc p15, 0, %2, c2, c0, 2\n\t"
                     "mrc p15, 0, %3, c3, c0, 0\n\t"
                     "mrc p15, 0, %4, c12, c0, 0\n\t"
                     "mrc p15, 0, %5, c2, c0, 1"
                     : "=r"(regs->sctlr), "=r"(regs->ttbr0), "=r"(regs->ttbcr), "=r"(regs->dacr),
                       "=r"(regs->vbar), "=r"(regs->ttbr1)
                     :: "memory");
}

static uint32_t check_xnu_mmu(const struct darwin_handoff *handoff, const struct mmu_registers *before)
{
    struct mmu_registers after;
    read_mmu_registers(&after);
    bool restored = before->sctlr == after.sctlr && before->ttbr0 == after.ttbr0 &&
                    before->ttbr1 == after.ttbr1 && before->ttbcr == after.ttbcr && before->dacr == after.dacr &&
                    before->vbar == after.vbar;
    struct xnu_mmu_witness witness = *handoff->mmu;
    uint32_t entry_va = (uint32_t)(uintptr_t)handoff->entry - XNU_PHYS_BASE + XNU_VIRT_BASE;
    bool translated = witness.virtual_pc - entry_va < 0x1000u &&
                      witness.ttbr0 == handoff->args->top_of_kernel_data &&
                      (witness.sctlr & 5u) == 1u && witness.adt_va == handoff->args->adt;

    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=mmu");
    append_hex(&line, " va=", witness.virtual_pc);
    append_hex(&line, " sctlr=", witness.sctlr);
    append_hex(&line, " ttbr0=", witness.ttbr0);
    append_hex(&line, " adt_va=", witness.adt_va);
    append_text(&line, restored ? " restored=yes\n" : " restored=no\n");
    save_console(&line);
    return !translated ? 7u : !restored ? 8u : 0u;
}

static uint32_t check_xnu_arm_init(const struct darwin_handoff *handoff, const struct a1260_platform *platform)
{
    struct xnu_arm_init_witness witness = *handoff->arm_init;
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=arm_init");
    append_hex(&line, " result=", witness.phase);
    append_hex(&line, " stack_va=", witness.stack_va);
    append_hex(&line, " timer_hz=", witness.platform.timer_hz);
    append_hex(&line, " gicd=", witness.platform.gic_distributor);
    append_hex(&line, " gicc=", witness.platform.gic_cpu_interface);
    append_text(&line, "\n");
    save_console(&line);
    uint32_t expected = handoff->hardware ? XNU_ARM_INIT_HW_SAMPLED : XNU_ARM_INIT_ADT_OK;
    bool correct = witness.phase == expected &&
                   witness.stack_va - XNU_VIRT_BASE < XNU_ARGS_OFFSET &&
                   witness.platform.timer_hz == platform->timer_hz &&
                   witness.platform.gic_distributor == platform->gic_distributor &&
                   witness.platform.gic_cpu_interface == platform->gic_cpu_interface;
    return correct ? 0u : 10u;
}

static uint32_t check_xnu_hardware(const volatile struct xnu_hardware_witness *sample)
{
    uint64_t first = (uint64_t)sample->first_hi << 32 | sample->first_lo;
    uint64_t last = (uint64_t)sample->last_hi << 32 | sample->last_lo;
    bool running = !sample->timer_fault && last > first;
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=timer");
    append_hex(&line, " fault=", sample->timer_fault);
    append_hex(&line, " cntfrq=", sample->cntfrq);
    append_hex(&line, " first_hi=", sample->first_hi);
    append_hex(&line, " first_lo=", sample->first_lo);
    append_hex(&line, " last_hi=", sample->last_hi);
    append_hex(&line, " last_lo=", sample->last_lo);
    append_hex(&line, " cntp_ctl=", sample->cntp_ctl);
    append_text(&line, running ? " advancing=yes\n" : " advancing=no\n");
    save_console(&line);

    line.length = 0;
    append_text(&line, "A1260-XNU phase=gic");
    append_hex(&line, " fault=", sample->gic_fault);
    append_hex(&line, " gicd_ctlr=", sample->gicd_ctlr);
    append_hex(&line, " gicd_typer=", sample->gicd_typer);
    append_hex(&line, " gicd_iidr=", sample->gicd_iidr);
    append_hex(&line, " gicc_ctlr=", sample->gicc_ctlr);
    append_hex(&line, " gicc_pmr=", sample->gicc_pmr);
    append_hex(&line, " gicc_hppir=", sample->gicc_hppir);
    append_hex(&line, " gicc_iidr=", sample->gicc_iidr);
    append_text(&line, "\n");
    save_console(&line);

    line.length = 0;
    append_text(&line, "A1260-XNU phase=gic-state");
    append_hex(&line, " group0=", sample->gicd_group0);
    append_hex(&line, " enable0=", sample->gicd_enable0);
    append_hex(&line, " active0=", sample->gicd_active0);
    append_text(&line, "\n");
    save_console(&line);
    bool gic_valid = !sample->gic_fault && sample->gicd_iidr != 0 && sample->gicd_iidr != UINT32_MAX &&
                     sample->gicc_iidr != 0 && sample->gicc_iidr != UINT32_MAX;
    return !gic_valid ? 12u : !running ? 11u : 0u;
}

static uint32_t check_xnu_gpt_irq(const volatile struct xnu_gpt_irq_witness *sample, bool *gpt_running,
                                  bool polled)
{
    uint32_t delta4 = sample->gpt4_last - sample->gpt4_first;
    uint32_t delta6 = sample->gpt6_last - sample->gpt6_first;
    *gpt_running = !sample->gpt_fault && (((sample->gpt4_ctl & 1u) && delta4) ||
                                         ((sample->gpt6_ctl & 1u) && delta6));
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=gpt");
    append_hex(&line, " fault=", sample->gpt_fault);
    append_hex(&line, " ctl4=", sample->gpt4_ctl);
    append_hex(&line, " clk4=", sample->gpt4_clk);
    append_hex(&line, " first4=", sample->gpt4_first);
    append_hex(&line, " delta4=", delta4);
    append_hex(&line, " ctl6=", sample->gpt6_ctl);
    append_hex(&line, " clk6=", sample->gpt6_clk);
    append_hex(&line, " first6=", sample->gpt6_first);
    append_hex(&line, " delta6=", delta6);
    append_text(&line, *gpt_running ? " advancing=yes\n" : " advancing=no\n");
    save_console(&line);

    line.length = 0;
    append_text(&line, "A1260-XNU phase=sgi");
    append_hex(&line, " result=", sample->sgi_stage);
    append_hex(&line, " target=", sample->sgi_target);
    append_hex(&line, " priority=", sample->sgi_priority);
    append_hex(&line, " command=", sample->sgi_command);
    append_hex(&line, " pending=", sample->sgi_pending);
    append_hex(&line, " iar=", sample->sgi_iar);
    if (polled)
        append_hex(&line, " active=", sample->sgi_active);
    append_hex(&line, " active_after=", sample->sgi_active_after);
    append_hex(&line, " pending_before=", sample->sgi_pending_before);
    append_hex(&line, " pending_after=", sample->sgi_pending_after);
    append_text(&line, "\n");
    save_console(&line);
    return sample->sgi_stage == XNU_SGI_COMPLETE ? 0u : 13u;
}

static bool check_irq_exception(const char *source, const volatile struct xnu_irq_context *irq, uint32_t id)
{
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=cpu-irq source=");
    append_text(&line, source);
    append_hex(&line, " cpsr=", irq->cpsr);
    append_hex(&line, " spsr=", irq->spsr);
    append_hex(&line, " resume=", irq->resume_pc);
    append_hex(&line, " pending=", irq->pending);
    append_hex(&line, " iar=", irq->iar);
    if (id != 15u)
        append_hex(&line, " source_status=", irq->source_status);
    append_text(&line, "\n");
    save_console(&line);
    return (irq->cpsr & 0x9fu) == 0x92u && (irq->spsr & 0x9fu) == 0x13u &&
           irq->resume_pc - XNU_VIRT_BASE < XNU_ARGS_OFFSET &&
           irq->pending == id && (irq->iar & 0x3ffu) == id;
}

static uint32_t check_xnu_cpu_irq(const volatile struct xnu_cpu_irq_witness *sample)
{
    bool sgi = check_irq_exception("sgi15", &sample->sgi, 15u);
    bool gpt = check_irq_exception("gpt6", &sample->gpt, 124u) && (sample->gpt.source_status & (1u << 5));
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=gpt6-restore");
    append_hex(&line, " stage=", sample->gpt_stage);
    append_hex(&line, " status=", sample->gpt_status);
    append_hex(&line, " pending=", sample->gpt_pending);
    append_hex(&line, " active=", sample->gpt_active);
    append_text(&line, sample->restored ? " restored=yes\n" : " restored=no\n");
    save_console(&line);
    line.length = 0;
    append_text(&line, "A1260-XNU phase=gpt6-check");
    append_hex(&line, " reject=", sample->reject);
    append_hex(&line, " irqen=", sample->old_irqen);
    append_hex(&line, " high=", sample->old_high);
    append_hex(&line, " pre_pending=", sample->pre_pending);
    append_hex(&line, " armed_status=", sample->armed_status);
    append_hex(&line, " route_check=", sample->route_check);
    append_hex(&line, " old_pol=", sample->old_polarity);
    append_hex(&line, " mask=", sample->readback_mask);
    append_text(&line, "\n");
    save_console(&line);
    if (sample->arch_stage) {
        uint32_t id = sample->arch_timer.expected;
        bool physical = check_irq_exception("arm-timer", &sample->arch_timer, id);
        physical = physical && (id == 29u || id == 30u) &&
                   (sample->arch_timer.source_status & 7u) == 5u && sample->arch_rate_delta;
        line.length = 0;
        append_text(&line, "A1260-XNU phase=arm-timer-restore");
        append_hex(&line, " stage=", sample->arch_stage);
        append_hex(&line, " counter_delta=", sample->arch_rate_delta);
        append_hex(&line, " pending=", sample->arch_pending);
        append_text(&line, sample->arch_restored ? " restored=yes\n" : " restored=no\n");
        save_console(&line);
        gpt |= physical && sample->arch_restored;
    }
    return !sgi ? 14u : !gpt ? 15u : !sample->restored ? 16u : 0u;
}

static uint32_t check_xnu_platform_clock(const volatile struct xnu_platform_clock_witness *clock,
                                        const volatile struct xnu_cpu_irq_witness *irq)
{
    bool sgi = check_irq_exception("sgi15", &irq->sgi, 15u);
    bool first = check_irq_exception("platform-timer-1", &clock->events[0], 29u);
    bool second = check_irq_exception("platform-timer-2", &clock->events[1], 29u);
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=platform-clock");
    append_hex(&line, " stage=", clock->stage);
    append_hex(&line, " callbacks=", clock->callbacks);
    append_hex(&line, " ticks=", clock->ticks);
    append_hex(&line, " hz=", clock->frequency);
    append_text(&line, clock->restored ? " restored=yes\n" : " restored=no\n");
    save_console(&line);
    bool events_ok = first && second && (clock->events[0].source_status & 7u) == 5u &&
        (clock->events[1].source_status & 7u) == 5u && clock->callbacks == 2u;
    return sgi && events_ok && clock->stage == 4u && clock->ticks >= 26000u &&
        clock->frequency == 13000000u && clock->restored ? 0u : 17u;
}

static uint32_t check_xnu_vm(const volatile struct xnu_vm_witness *vm)
{
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=vm");
    append_hex(&line, " stage=", vm->phase);
    append_hex(&line, " ttbr0=", vm->ttbr0);
    append_hex(&line, " ttbr1=", vm->ttbr1);
    append_hex(&line, " ttbcr=", vm->ttbcr);
    append_hex(&line, " first=", vm->first_avail);
    append_hex(&line, " end=", vm->avail_end);
    append_text(&line, "\n");
    save_console(&line);

    line.length = 0;
    append_text(&line, "A1260-XNU phase=pmap");
    append_hex(&line, " pa=", vm->page_pa);
    append_hex(&line, " va=", vm->page_va);
    append_hex(&line, " extract=", vm->page_extract);
    append_hex(&line, " word=", vm->page_word);
    append_hex(&line, " free_before=", vm->free_before);
    append_hex(&line, " free_after=", vm->free_after);
    append_hex(&line, " gpt_va=", vm->gpt_va);
    append_hex(&line, " gpt_control=", vm->gpt_control);
    append_text(&line, "\n");
    save_console(&line);

    if (vm->fault) {
        line.length = 0;
        append_text(&line, "A1260-XNU phase=vm-fault");
        append_hex(&line, " fault=", vm->fault);
        append_hex(&line, " lr=", vm->fault_lr);
        append_hex(&line, " spsr=", vm->fault_spsr);
        append_hex(&line, " fsr=", vm->fault_status);
        append_hex(&line, " far=", vm->fault_address);
        append_text(&line, "\n");
        save_console(&line);
    }
    uint32_t length = vm->log_length;
    uint32_t start = length > sizeof(vm->log) ? length - sizeof(vm->log) : 0;
    for (uint32_t i = start; i < length;) {
        line.length = 0;
        append_text(&line, "A1260-XNU vm-log ");
        while (i < length && line.length < sizeof(line.data) - 2u) {
            char c = vm->log[i++ % sizeof(vm->log)];
            if (c == '\n')
                break;
            if (c >= ' ' && c <= '~')
                line.data[line.length++] = c;
        }
        append_text(&line, "\n");
        save_console(&line);
    }
    return !vm->fault && vm->phase == 9u && vm->page_word == 0x41313236u ? 0u : 18u;
}

static uint32_t check_xnu_mach_vm(const volatile struct xnu_mach_vm_witness *vm)
{
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=mach-vm");
    append_hex(&line, " stage=", vm->phase);
    append_hex(&line, " alloc=", vm->alloc_status);
    append_hex(&line, " va=", vm->address);
    append_hex(&line, " pa0=", vm->page_pa[0]);
    append_hex(&line, " pa1=", vm->page_pa[1]);
    append_hex(&line, " word0=", vm->word[0]);
    append_hex(&line, " word1=", vm->word[1]);
    append_text(&line, "\n");
    save_console(&line);

    line.length = 0;
    append_text(&line, "A1260-XNU phase=mach-vm-free");
    append_hex(&line, " pa0=", vm->after_free[0]);
    append_hex(&line, " pa1=", vm->after_free[1]);
    append_hex(&line, " free_before=", vm->free_before);
    append_hex(&line, " free_allocated=", vm->free_allocated);
    append_hex(&line, " free_released=", vm->free_released);
    append_text(&line, "\n");
    save_console(&line);
    return vm->phase == 6u && !vm->alloc_status && !vm->after_free[0] && !vm->after_free[1] &&
           vm->free_released > vm->free_allocated ? 0u : 19u;
}

static uint32_t check_xnu_scheduler(const volatile struct xnu_sched_witness *scheduler)
{
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=scheduler");
    append_hex(&line, " stage=", scheduler->phase);
    append_hex(&line, " thread=", scheduler->thread);
    append_hex(&line, " stack=", scheduler->stack);
    append_hex(&line, " sp=", scheduler->stack_pointer);
    append_hex(&line, " processor=", scheduler->processor);
    append_hex(&line, " state=", scheduler->processor_state);
    append_hex(&line, " elapsed_ns=", scheduler->elapsed_ns);
    append_hex(&line, " timer_hz=", scheduler->clock_hz);
    append_hex(&line, " restored=", scheduler->restored);
    append_hex(&line, " panic_caller=", scheduler->panic_caller);
    append_text(&line, "\n");
    save_console(&line);
    line.length = 0;
    append_text(&line, "A1260-XNU phase=thread-switch");
    append_hex(&line, " from=", scheduler->thread);
    append_hex(&line, " maintenance=", scheduler->maintenance_thread);
    append_hex(&line, " resumed=", scheduler->resumed);
    append_text(&line, "\n");
    save_console(&line);
    return scheduler->phase == 8u && scheduler->elapsed_ns && scheduler->clock_hz == 13000000u &&
           scheduler->restored && !scheduler->panic_caller ? 0u : 20u;
}

static uint32_t check_xnu_timed_wait(const volatile struct xnu_timed_wait_witness *wait)
{
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=timed-wait");
    append_hex(&line, " stage=", wait->phase);
    append_hex(&line, " watchdog=", wait->watchdog);
    append_hex(&line, " timeout=", wait->timeout);
    append_hex(&line, " gic_restored=", wait->gic_restored);
    append_text(&line, "\n");
    save_console(&line);

    bool ok = wait->phase == 4u && !wait->timeout && wait->gic_restored;
    for (unsigned i = 0; i < 2; ++i) {
        const volatile struct xnu_timed_wait_sample *sample = &wait->samples[i];
        line.length = 0;
        append_text(&line, "A1260-XNU phase=timer-wakeup");
        append_hex(&line, " sample=", i + 1);
        append_hex(&line, " deadline_ns=", sample->requested_ns);
        append_hex(&line, " elapsed_ns=", sample->elapsed_ns);
        append_hex(&line, " result=", sample->result);
        append_hex(&line, " irqs=", sample->interrupts);
        append_hex(&line, " iar=", sample->iar);
        append_hex(&line, " pc=", sample->irq_pc);
        append_hex(&line, " cpsr=", sample->irq_cpsr);
        append_hex(&line, " irq_thread=", sample->irq_thread);
        append_text(&line, "\n");
        save_console(&line);
        ok &= sample->result == 1u && sample->interrupts && (sample->iar & 0x3ffu) == 29u;
    }
    return ok ? 0u : 21u;
}

static uint32_t check_xnu_iokit(const volatile struct xnu_iokit_witness *iokit)
{
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=iokit");
    append_hex(&line, " stage=", iokit->phase);
    append_hex(&line, " registry=", iokit->registry_root);
    append_hex(&line, " service_root=", iokit->service_root);
    append_hex(&line, " platform=", iokit->platform);
    append_hex(&line, " timer=", iokit->timer);
    append_hex(&line, " interrupt_controller=", iokit->interrupt_controller);
    append_text(&line, "\n");
    save_console(&line);

    line.length = 0;
    append_text(&line, "A1260-XNU phase=iokit-resources");
    append_hex(&line, " timer_hz=", iokit->timer_hz);
    append_hex(&line, " gicd=", iokit->gic_distributor);
    append_hex(&line, " gicc=", iokit->gic_cpu_interface);
    append_hex(&line, " gic_restored=", iokit->gic_restored);
    append_text(&line, "\n");
    save_console(&line);
    return iokit->phase == 10u && iokit->gic_restored ? 0u : 22u;
}

static uint32_t check_xnu_bsd_root(const volatile struct xnu_bsd_root_witness *root)
{
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=bsd-root");
    append_hex(&line, " stage=", root->phase);
    append_hex(&line, " device=", root->root_device);
    append_hex(&line, " flags=", root->mount_flags);
    append_hex(&line, " mount_error=", root->mount_error);
    append_hex(&line, " lookup_error=", root->lookup_error);
    append_hex(&line, " read_error=", root->read_error);
    append_hex(&line, " bytes=", root->bytes);
    append_hex(&line, " hash=", root->content_hash);
    append_text(&line, "\n");
    save_console(&line);
    return root->phase == 7u && (root->mount_flags & 1u) && !root->mount_error &&
           !root->lookup_error && !root->read_error ? 0u : 23u;
}

static uint32_t check_xnu_pid1(const volatile struct xnu_bsd_root_witness *root)
{
    struct log_line line;
    line.length = 0;
    append_text(&line, "A1260-XNU phase=pid1");
    append_hex(&line, " stage=", root->pid1_phase);
    append_hex(&line, " exec_error=", root->exec_error);
    append_hex(&line, " pid=", root->pid);
    append_hex(&line, " exit_value=", root->exit_value);
    append_hex(&line, " pc=", root->user_pc);
    append_hex(&line, " cpsr=", root->user_cpsr);
    append_text(&line, "\n");
    save_console(&line);
    return root->pid1_phase == 5u && !root->exec_error && root->pid == 1u &&
           root->exit_value == 0x1260u && (root->user_cpsr & 0x1fu) == 0x10u ? 0u : 24u;
}
#endif

void probe_main(uint32_t cpsr, uint32_t sctlr, uint32_t r1, uint32_t fdt)
{
#ifdef PROBE_XNU_ENTRY
    bool xnu_memory_safe;
    struct a1260_platform platform = {0};
#endif
#ifdef PROBE_ROOT_TRANSPORT
    struct a1260_initrd initrd = {0};
#endif
    if (!a1260_fdt(fdt
#ifdef PROBE_XNU_ENTRY
                   , &xnu_memory_safe, &platform
#endif
#ifdef PROBE_ROOT_TRANSPORT
                   , &initrd
#endif
                   ))
        return;

    struct log_line entry;
    entry.length = 0;
    append_text(&entry, "\nA1260-PROBE entry");
    append_hex(&entry, " cpsr=", cpsr);
    append_hex(&entry, " sctlr=", sctlr);
    append_hex(&entry, " r1=", r1);
    append_hex(&entry, " fdt=", fdt);
    append_text(&entry, "\n");
    save_console(&entry);

    struct log_line result;
    result.length = 0;
    append_text(&result, "A1260-PROBE");
    struct darwin_video video;
    bool drew = PROBE_DRAW_SCREEN && draw_probe(&result, &video);
    if (drew)
        append_text(&result, " screen=painted next=linux\n");
    else if (PROBE_DRAW_SCREEN)
        append_text(&result, " screen=skipped next=linux\n");
    else
        append_text(&result, " screen=disabled next=linux\n");
    save_console(&result);

#ifdef PROBE_ROOT_TRANSPORT
#ifdef PROBE_XNU_ENTRY
    if (!check_root_transport(&initrd))
        return;
#else
    check_root_transport(&initrd);
#endif
#endif

#if defined(PROBE_DARWIN_HANDOFF)
    struct darwin_handoff handoff;
    struct log_line launch;
    const struct darwin_video *boot_video = drew ? &video : NULL;
#ifdef PROBE_XNU_ENTRY
#define HANDOFF_LOG "A1260-XNU"
    launch.length = 0;
    if (!xnu_memory_safe) {
        append_text(&launch, HANDOFF_LOG " status=rejected stage=memory next=linux\n");
        save_console(&launch);
        return;
    }
#ifdef PROBE_TRANSPORT_LZ4
    if (!unpack_a1260_lz4_root()) {
        append_text(&launch, HANDOFF_LOG " status=rejected stage=root-lz4 next=linux\n");
        save_console(&launch);
        return;
    }
#endif
    append_text(&launch, HANDOFF_LOG " phase=unpack\n");
    save_console(&launch);
    launch.length = 0;
    uint32_t size;
    if (!unpack_a1260_xnu(&size)) {
        append_text(&launch, HANDOFF_LOG " status=rejected stage=unpack next=linux\n");
        save_console(&launch);
        return;
    }
    append_text(&launch, HANDOFF_LOG " phase=load");
    append_hex(&launch, " size=", size);
    append_text(&launch, "\n");
    save_console(&launch);
    bool prepared = prepare_a1260_xnu(size, boot_video, &platform, &handoff);
#else
#define HANDOFF_LOG "A1260-DARWIN"
    bool prepared = prepare_darwin_handoff(boot_video, &handoff);
#endif
    launch.length = 0;
    if (prepared) {
        append_text(&launch, HANDOFF_LOG " phase=enter");
        append_hex(&launch, " entry=", (uint32_t)(uintptr_t)handoff.entry);
        append_hex(&launch, " args=", (uint32_t)(uintptr_t)handoff.args);
        append_hex(&launch, " adt_va=", handoff.args->adt);
        append_hex(&launch, " adt_len=", handoff.args->adt_length);
        append_hex(&launch, " video=", handoff.args->video.base);
#ifdef PROBE_XNU_ENTRY
        if (handoff.verify_pid1)
            append_text(&launch, " mode=pid1");
        else if (handoff.bsd_root)
            append_text(&launch, " mode=bsd-root");
        else if (handoff.iokit)
            append_text(&launch, " mode=iokit");
        else if (handoff.timed_wait)
            append_text(&launch, " mode=timed-wait");
        else if (handoff.scheduler)
            append_text(&launch, " mode=scheduler");
        else if (handoff.mach_vm)
            append_text(&launch, " mode=mach-vm");
        else if (handoff.vm)
            append_text(&launch, " mode=vm");
        else if (handoff.platform_clock)
            append_text(&launch, " mode=platform-clock");
        else if (handoff.cpu_irq)
            append_text(&launch, " mode=cpu-irq");
        else if (handoff.gpt_irq)
            append_text(&launch, " mode=gpt-sgi");
        else if (handoff.hardware)
            append_text(&launch, " mode=hardware");
        else if (handoff.arm_init)
            append_text(&launch, " mode=arm_init");
        else if (handoff.mmu)
            append_text(&launch, " mode=mmu");
#endif
        append_text(&launch, "\n");
        save_console(&launch);

#ifdef PROBE_XNU_ENTRY
        struct mmu_registers before;
        if (handoff.mmu)
            read_mmu_registers(&before);
#endif
        uint32_t status = handoff.entry(handoff.args);
#ifdef PROBE_XNU_ENTRY
        if (handoff.mmu) {
            uint32_t mmu_status = check_xnu_mmu(&handoff, &before);
            if (!status)
                status = mmu_status;
        }
        if (handoff.arm_init) {
            uint32_t init_status = check_xnu_arm_init(&handoff, &platform);
            if (!status)
                status = init_status;
        }
        if (handoff.hardware) {
            uint32_t hw_status = check_xnu_hardware(handoff.hardware);
            if (handoff.gpt_irq) {
                bool gpt_running;
                uint32_t irq_status = check_xnu_gpt_irq(handoff.gpt_irq, &gpt_running, !handoff.cpu_irq);
                if (hw_status == 11u && gpt_running)
                    hw_status = 0;
                if (!hw_status)
                    hw_status = irq_status;
            }
            if (handoff.cpu_irq) {
                uint32_t irq_status = handoff.platform_clock ?
                    check_xnu_platform_clock(handoff.platform_clock, handoff.cpu_irq) :
                    check_xnu_cpu_irq(handoff.cpu_irq);
                if (!hw_status)
                    hw_status = irq_status;
            }
            if (!status)
                status = hw_status;
        }
        if (handoff.vm) {
            uint32_t vm_status = check_xnu_vm(handoff.vm);
            if (!status)
                status = vm_status;
        }
        if (handoff.mach_vm) {
            uint32_t vm_status = check_xnu_mach_vm(handoff.mach_vm);
            if (!status)
                status = vm_status;
        }
        if (handoff.scheduler) {
            uint32_t scheduler_status = check_xnu_scheduler(handoff.scheduler);
            if (!status)
                status = scheduler_status;
        }
        if (handoff.timed_wait) {
            uint32_t wait_status = check_xnu_timed_wait(handoff.timed_wait);
            if (!status)
                status = wait_status;
        }
        if (handoff.iokit) {
            uint32_t iokit_status = check_xnu_iokit(handoff.iokit);
            if (!status)
                status = iokit_status;
        }
        if (handoff.bsd_root) {
            uint32_t root_status = check_xnu_bsd_root(handoff.bsd_root);
            if (!status)
                status = root_status;
        }
        if (handoff.verify_pid1) {
            uint32_t pid1_status = check_xnu_pid1(handoff.bsd_root);
            if (!status)
                status = pid1_status;
        }
#endif
        launch.length = 0;
        append_text(&launch, status == 0 ? HANDOFF_LOG " status=ok" : HANDOFF_LOG " status=failed");
        append_hex(&launch, " code=", status);
        append_text(&launch, " next=linux\n");
    } else {
        append_text(&launch, HANDOFF_LOG " status=rejected next=linux\n");
    }
    save_console(&launch);
#endif

    if (drew) {
        /* No timer setup in the shim. A bounded busy wait makes the marker visible. */
        unsigned delay = PROBE_HOLD;
        if (delay)
            __asm__ volatile("1: subs %0, %0, #1; bne 1b" : "+r"(delay) :: "cc");
    }
}
