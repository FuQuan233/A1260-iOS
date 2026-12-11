#include "handoff.h"

static bool equal(const uint8_t *bytes, unsigned size, const char *name)
{
    for (unsigned i = 0; i < size; ++i) {
        uint8_t byte = bytes[i];
        if (byte != (uint8_t)*name)
            return false;
        if (!byte)
            return true;
        ++name;
    }
    return false;
}

static const uint8_t *node(const uint8_t *p, const uint8_t *end, uint32_t props, uint32_t kids)
{
    const uint32_t *header = (const uint32_t *)p;
    if ((size_t)(end - p) < 8u || header[0] != props || header[1] != kids)
        return 0;
    return p + 8;
}

static const uint8_t *property(const uint8_t *p, const uint8_t *end, const char *name,
                               const char *value)
{
    if (!p || (size_t)(end - p) < 36u || !equal(p, 32, name))
        return 0;
    uint32_t size = *(const uint32_t *)(p + 32);
    if (size > (size_t)(end - p - 36) || !equal(p + 36, size, value))
        return 0;
    unsigned padded = (size + 3u) & ~3u;
    if (padded > (size_t)(end - p - 36))
        return 0;
    return p + 36 + padded;
}

__attribute__((section(".text.start")))
uint32_t darwin_probe(const struct darwin_boot_args *args)
{
    uint32_t cpsr, sctlr;
    __asm__ volatile("mrs %0, cpsr\n\tmrc p15, 0, %1, c1, c0, 0" : "=r"(cpsr), "=r"(sctlr));
    if ((cpsr & 0xffu) != 0xd3u || (sctlr & 5u))
        return 1;

    if (args->revision != 1 || args->version != 2 || args->mem_size != HANDOFF_MEM_SIZE ||
        (args->phys_base & (HANDOFF_MEM_SIZE - 1u)) ||
        args->virt_base != HANDOFF_VIRT_BASE || args->virt_base == args->phys_base)
        return 2;
    uint32_t base = args->phys_base + HANDOFF_LK_OFFSET;
    if ((uintptr_t)args != base + HANDOFF_ARGS_OFFSET || args->machine_type ||
        args->top_of_kernel_data != base + HANDOFF_L1_OFFSET ||
        (args->top_of_kernel_data & 0x3fffu))
        return 3;
    if (args->adt != args->virt_base + HANDOFF_LK_OFFSET + HANDOFF_ADT_OFFSET ||
        args->adt_length > HANDOFF_ADT_CAPACITY || !args->adt_length ||
        !equal((const uint8_t *)args->command_line, sizeof(args->command_line), HANDOFF_BOOT_LINE))
        return 4;
    if (args->video.base && (args->video.base < 0xbfa00000u ||
        args->video.base > 0xc0000000u - 480u * 800u * 4u || args->video.row_bytes != 1920u ||
        args->video.width != 480u || args->video.height != 800u || args->video.depth != 32u))
        return 5;
    if (*(const volatile uint32_t *)(uintptr_t)(base + HANDOFF_BSS_OFFSET))
        return 6;

    const uint8_t *adt = (const uint8_t *)(uintptr_t)(args->adt - args->virt_base + args->phys_base);
    const uint8_t *end = adt + args->adt_length;
    const uint8_t *p = node(adt, end, 3, 1);
    p = property(p, end, "name", "device-tree");
    p = property(p, end, "compatible", "aic,a1260");
    p = property(p, end, "model", "A1260");
    if (!p)
        return 7;
    p = node(p, end, 2, 1);
    p = property(p, end, "name", "chosen");
    p = property(p, end, "boot-args", HANDOFF_BOOT_LINE);
    if (!p)
        return 8;
    p = node(p, end, 1, 0);
    p = property(p, end, "name", "memory-map");
    return p == end ? 0 : 9;
}
