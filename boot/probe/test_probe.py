#!/usr/bin/env python3
"""Execute the packaged ARM probe with mock WT6580 registers and RAM."""

import argparse
from pathlib import Path
import struct

from unicorn import Uc, UcError, UC_ARCH_ARM, UC_HOOK_BLOCK, UC_HOOK_CODE, UC_HOOK_INTR, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_ARM
from unicorn.arm_const import (
    UC_CPU_ARM_CORTEX_A7, UC_ARM_REG_CPSR, UC_ARM_REG_LR, UC_ARM_REG_R0, UC_ARM_REG_R1,
    UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_SP, UC_ARM_REG_PC, UC_ARM_REG_SPSR,
)

from build import HANDOFF_PREFIX_SIZE, PREFIX_SIZE, read_parts

LOAD = 0x80008000
FDT = 0x8E000000
LOG = 0x83FBF000
OVL = 0x14007000
RDMA = 0x14009000
FB = 0xBFB77000
FB_FIRST = 0xBFA00000
FB_LENGTH = 480 * 800 * 4
LOG_CAPACITY = 0x10000 - 12
SIGNATURE = 0x43474244
PORTRAIT = 480 | (800 << 16)

OVL_REGISTERS = {
    0x00C: 1, 0x02C: 9, 0x020: PORTRAIT,
    0x090: 0x21FF, 0x098: PORTRAIT, 0x09C: 0,
    0x0A4: 1920, 0xFA0: FB,
}
ARG_REGS = (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)
CP15_MMU_REGS = (
    (15, 0, 1, 0, 0, 0, False),  # SCTLR
    (15, 0, 2, 0, 0, 0, False),  # TTBR0
    (15, 0, 2, 0, 1, 0, False),  # TTBR1
    (15, 0, 2, 0, 2, 0, False),  # TTBCR
    (15, 0, 3, 0, 0, 0, False),  # DACR
    (15, 0, 12, 0, 0, 0, False),  # VBAR
)
GICD = 0x10211000
GICC = 0x10212000
GPT = 0x10008000
SGI = 15
GPT_IRQ = 124
GPT_INT = 1 << (GPT_IRQ % 32)
ARCH_IRQ = 29
ARCH_BIT = 1 << ARCH_IRQ
CNTP_CTL = (15, 0, 14, 2, 1, 0, False)
CNTPCT = (15, 0, 0, 14, 0, 0, True)
CNTP_CVAL = (15, 2, 0, 14, 0, 0, True)
CP15_THREAD_REGS = tuple((15, 0, 13, 0, op2, 0, False) for op2 in (1, 3, 4))


def arm_run(boot, fdt, *, address=FB, cpsr=0xC00000D3, previous=b"",
            head=None, signature=SIGNATURE, swapped=False, display=True, prefix_size=PREFIX_SIZE,
            xnu=False, xnu_memory=True, expect_mmu=False, long_descriptor=False, expect_hardware=False,
            expect_irq=False, block_sgi=False, sgi_timeout=False, expect_cpu_irq=False,
            gpt_timeout=False, gpt5_pending=False, expect_arch_irq=False, platform_clock=False,
            expect_vm=False, expect_mach_vm=False, expect_scheduler=False,
            vm_abort=False, scheduler_busy=False, expect_timed_wait=False, drop_timer_irq=False,
            expect_iokit=False, expect_bsd_root=False, expect_pid1=False):
    cpu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    if xnu:
        cpu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A7)
        for register, value in zip(CP15_MMU_REGS[1:], (0x83004000, 0x83008000,
                                                   0x80000000 if long_descriptor else 1,
                                                   0x55555555, 0x83FB0000)):
            cpu.cpr_write(*register, value)
        if expect_bsd_root:
            sctlr = CP15_MMU_REGS[0]
            cpu.cpr_write(*sctlr, cpu.cpr_read(*sctlr) | 2)
        original_mmu = tuple(cpu.cpr_read(*register) for register in CP15_MMU_REGS)
        if xnu_memory:
            cpu.mem_map(0x88000000, 0x2000000)
    irq_writes = []
    vector_entries = []
    gpt_writes = []
    arch_masked = False
    platform_due = 0

    def set_word(register, value):
        cpu.mem_write(register, struct.pack("<I", value))

    def get_word(register):
        return struct.unpack("<I", cpu.mem_read(register, 4))[0]

    if expect_pid1:
        def read_user_instruction(pc):
            # These probes use the short-descriptor TTBR0 region.
            split = cpu.cpr_read(*CP15_MMU_REGS[3]) & 7
            assert pc < 1 << (32 - split), hex(pc)
            table = cpu.cpr_read(*CP15_MMU_REGS[1]) & ~((1 << (14 - split)) - 1)
            descriptor = get_word(table + 4 * (pc >> 20))
            if descriptor & 3 == 2:
                return get_word((descriptor & 0xfff00000) | (pc & 0xfffff))
            assert descriptor & 3 == 1, (hex(pc), hex(descriptor))
            page = get_word((descriptor & 0xfffffc00) + 4 * ((pc >> 12) & 255))
            assert page & 2, (hex(pc), hex(page))
            return get_word((page & 0xfffff000) | (pc & 0xfff))

        def deliver_exception(_, exception, __):
            # Run the guest's own vectors with the architectural banked state.
            # Unicorn reports the post-SVC PC and the faulting abort PC.
            pc = cpu.reg_read(UC_ARM_REG_PC)
            state = cpu.reg_read(UC_ARM_REG_CPSR)
            if exception == 2:
                assert (state & 0x1f) == 0x10, (hex(pc), hex(state))
                mode, mask, vector, lr = 0x13, 0x80, 8, pc
            elif exception == 3:
                assert (state & 0x1f) == 0x10, (hex(pc), hex(state))
                cpu.cpr_write(15, 0, 5, 0, 1, 0, False, 7)  # IFSR, page translation
                cpu.cpr_write(15, 0, 6, 0, 2, 0, False, pc)  # IFAR
                mode, mask, vector, lr = 0x17, 0x180, 12, pc + 4
            elif exception == 4:
                # Unicorn does not populate DFSR/DFAR for these faults. Recover
                # the address for the copy routines and the ARM user probe.
                mode = state & 0x3f
                if mode == 0x10:
                    instruction = read_user_instruction(pc)
                else:
                    assert mode == 0x13 and 0x80001000 <= pc < 0x80600000, (hex(pc), hex(state))
                    instruction = get_word(pc + 0x08000000)
                register = (instruction >> 16) & 15
                registers = tuple(UC_ARM_REG_R0 + i for i in range(13)) + (UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC)
                address = pc + 8 if register == 15 else cpu.reg_read(registers[register])
                if instruction & 0x0c000000 == 0x04000000:
                    if instruction & (1 << 24):
                        assert not instruction & (1 << 25), (hex(pc), hex(instruction))
                        offset = instruction & 0xfff
                        address += offset if instruction & (1 << 23) else -offset
                else:
                    assert instruction & 0x0f800000 == 0x08800000, (hex(pc), hex(instruction))
                status = 7 if instruction & (1 << 20) else 0x807
                cpu.cpr_write(15, 0, 5, 0, 0, 0, False, status)  # DFSR
                cpu.cpr_write(15, 0, 6, 0, 0, 0, False, address & 0xffffffff)  # DFAR
                mode, mask, vector, lr = 0x17, 0x180, 16, pc + 8
            else:
                raise AssertionError((exception, hex(pc), hex(state)))
            vbar = cpu.cpr_read(*CP15_MMU_REGS[-1])
            cpu.reg_write(UC_ARM_REG_CPSR, (state & ~0x3f) | mask | mode)
            cpu.reg_write(UC_ARM_REG_SPSR, state)
            cpu.reg_write(UC_ARM_REG_LR, lr)
            cpu.reg_write(UC_ARM_REG_PC, vbar + vector)

        cpu.hook_add(UC_HOOK_INTR, deliver_exception)

    if expect_hardware:
        if expect_cpu_irq:
            cpu.mem_map(0x10200000, 0x1000)
        cpu.mem_map(GICD, 0x2000)
        registers = {
            GICD: 1, GICD + 4: 0x403, GICD + 8: 0x0200143B,
            GICD + 0x100: 0xFFFF, GICD + 0x800: 0x01010101,
            GICC: 1, GICC + 4: 0xF0, GICC + 0x18: 1023, GICC + 0xFC: 0x0202043B,
        }
        for register, value in registers.items():
            cpu.mem_write(register, struct.pack("<I", value))

        def handle_gic_write(_, __, target, size, value, *___):
            assert expect_irq and not block_sgi, hex(target)
            irq_writes.append((target, value))
            if target == GICD + 0xF00:
                assert size == 4 and value == 0x0200000F
                cpu.mem_write(GICD + 0xF2C, struct.pack("<I", 1 << 24))
                if not sgi_timeout:
                    cpu.mem_write(GICC + 0x18, struct.pack("<I", SGI))
                    cpu.mem_write(GICC + 0x0C, struct.pack("<I", SGI))
            elif target == GICC + 0x10:
                assert size == 4 and value in ((SGI, GPT_IRQ, ARCH_IRQ) if expect_cpu_irq else (SGI,))
                if value == GPT_IRQ:
                    assert not (get_word(GPT + 4) & (1 << 5)), "GPT6 source must be cleared before EOI"
                    set_word(GICD + 0x30C, 0)
                elif value == ARCH_IRQ:
                    assert arch_masked, "Physical timer must be masked before EOI"
                    cpu.cpr_write(*CNTP_CTL, 0)
                    set_word(GICD + 0x300, 0)
                else:
                    set_word(GICD + 0x300, 0)
            elif target == GICD + 0xF1C:
                assert sgi_timeout and value == 1 << 24
                cpu.mem_write(GICD + 0xF2C, b"\0" * 4)
            elif expect_cpu_irq and target in (GICD + 0x10C, GICD + 0x18C, GICD + 0x20C, GICD + 0x28C):
                assert size == 4 and value == GPT_INT
                if target == GICD + 0x18C:
                    set_word(GICD + 0x10C, 0)
                if target == GICD + 0x28C:
                    blocked = expect_arch_irq and get_word(GPT) == 1 << 5
                    set_word(GICD + 0x20C, GPT_INT if blocked else 0)
            elif expect_cpu_irq and target in (GICD + 0x400 + GPT_IRQ, GICD + 0x800 + GPT_IRQ, GICD + 0xC1C):
                assert size == (4 if target == GICD + 0xC1C else 1)
            elif (expect_arch_irq or platform_clock) and target in (
                GICD + 0x100, GICD + 0x180, GICD + 0x280, GICD + 0x400 + ARCH_IRQ,
            ):
                if target == GICD + 0x100:
                    assert value == ARCH_BIT
                    if not platform_clock:
                        set_word(GICC + 0x18, ARCH_IRQ)
                        set_word(GICC + 0x0C, ARCH_IRQ)
                if target == GICD + 0x180:
                    assert value == ARCH_BIT
                    set_word(GICD + 0x100, 0xFFFF)
                if target == GICD + 0x280:
                    assert value == ARCH_BIT
                    set_word(GICD + 0x200, 0)
            else:
                raise AssertionError(f"Unexpected GIC write at {target:#x}")

        cpu.hook_add(UC_HOOK_MEM_WRITE, handle_gic_write, begin=GICD, end=GICC + 0xFFF)
    if expect_irq:
        cpu.mem_map(GPT, 0x1000)
        cpu.mem_write(GPT + 0x40, struct.pack("<I", 0x31))
        samples = iter((1000, 1033))

        def advance_gpt(*_):
            cpu.mem_write(GPT + 0x48, struct.pack("<I", next(samples)))

        def acknowledge(*_):
            interrupt = get_word(GICC + 0x0C)
            if interrupt == GPT_IRQ:
                set_word(GICD + 0x30C, GPT_INT)
                set_word(GICD + 0x20C, 0)
            elif interrupt == ARCH_IRQ:
                set_word(GICD + 0x300, ARCH_BIT)
                set_word(GICD + 0x200, 0)
            else:
                assert interrupt == SGI
                set_word(GICD + 0x300, 1 << SGI)
                set_word(GICD + 0xF2C, 0)
            set_word(GICC + 0x18, 1023)

        cpu.hook_add(UC_HOOK_MEM_READ, advance_gpt, begin=GPT + 0x48, end=GPT + 0x48)
        cpu.hook_add(UC_HOOK_MEM_READ, acknowledge, begin=GICC + 0x0C, end=GICC + 0x0C)
        if block_sgi:
            cpu.mem_write(GICD + 0x400 + SGI, b"\xf0")
    if expect_vm:
        cpu.mem_map(GPT, 0x1000)
        set_word(GPT + 0x40, 0x31)
        if vm_abort:
            def abort_mmio_read(*_):
                # Inject a data abort before the load completes.
                pc = cpu.reg_read(UC_ARM_REG_PC)
                state = cpu.reg_read(UC_ARM_REG_CPSR)
                vbar = cpu.cpr_read(*CP15_MMU_REGS[-1])
                cpu.reg_write(UC_ARM_REG_CPSR, (state & ~0x3F) | 0x97)
                cpu.reg_write(UC_ARM_REG_SPSR, state)
                cpu.reg_write(UC_ARM_REG_LR, pc + 8)
                cpu.reg_write(UC_ARM_REG_PC, vbar + 0x10)

            cpu.hook_add(UC_HOOK_MEM_READ, abort_mmio_read, begin=GPT + 0x40, end=GPT + 0x40)
    if expect_scheduler:
        cpu.mem_map(GICD, 0x2000)
        for register, value in zip(CP15_THREAD_REGS, (0x52, 0x45, 0x87654300)):
            cpu.cpr_write(*register, value)
        original_thread = tuple(cpu.cpr_read(*register) for register in CP15_THREAD_REGS)
        cpu.cpr_write(*CNTP_CVAL, 0x0000123456789ABC)
        cpu.cpr_write(*CNTP_CTL, 2)
        set_word(GPT + 0x64, 0x10)
        if scheduler_busy:
            set_word(GPT + 0x60, 0x31)
    if expect_timed_wait or expect_iokit:
        set_word(GICD + 0x100, 0xFFFF)
        cpu.mem_write(GICD + 0x400 + ARCH_IRQ, b"\xa0")
        set_word(GICC + 0x18, 1023)
        set_word(GICC + 0x0C, 1023)
        timer_control, timer_compare = 0, 0
        timer_ticks = 0x100000000

        def observe_timer_programming(_, pc, size, *___):
            nonlocal timer_control, timer_compare
            if size != 4:
                return
            # Unicorn's CP_REG API exposes separate raw state for these 64-bit
            # timer accesses. Track the actual guest MCR/MCRR writes instead.
            instruction = get_word(pc + 0x08000000)
            thumb = bool(cpu.reg_read(UC_ARM_REG_CPSR) & 0x20)
            if thumb:
                instruction = (instruction << 16 | instruction >> 16) & 0xFFFFFFFF
            if instruction & 0xFFFF0FFF == 0xEE0E0F32:
                timer_control = cpu.reg_read(UC_ARM_REG_R0 + ((instruction >> 12) & 15))
            elif instruction & 0xFFF00FFF == 0xEC400F2E:
                low = cpu.reg_read(UC_ARM_REG_R0 + ((instruction >> 12) & 15))
                high = cpu.reg_read(UC_ARM_REG_R0 + ((instruction >> 16) & 15))
                timer_compare = (high << 32) | low
            elif expect_iokit and instruction & 0xFFF00FFF == 0xEC500F0E:
                # Count guest basic blocks during IOKit startup. Host callback
                # overhead would otherwise consume a runnable thread's quantum.
                cpu.reg_write(UC_ARM_REG_R0 + ((instruction >> 12) & 15), timer_ticks & 0xFFFFFFFF)
                cpu.reg_write(UC_ARM_REG_R0 + ((instruction >> 16) & 15), timer_ticks >> 32)
                cpu.reg_write(UC_ARM_REG_PC, (pc + size) | thumb)

        def gic_acknowledge(*_):
            if get_word(GICC + 0x0C) == ARCH_IRQ:
                set_word(GICD + 0x200, 0)
                set_word(GICD + 0x300, ARCH_BIT)
                set_word(GICC + 0x18, 1023)

        def gic_timer_write(_, __, target, size, value, *___):
            if target == GICD + 0x100:
                assert value == ARCH_BIT
            elif target == GICD + 0x180:
                assert value == ARCH_BIT
                set_word(GICD + 0x100, 0xFFFF)
            elif target == GICD + 0x280:
                assert value == ARCH_BIT
                set_word(GICD + 0x200, 0)
            elif target == GICC + 0x10:
                assert size == 4 and value == ARCH_IRQ
                assert timer_control & 3 == 3, "Timer PPI must be masked before EOI"
                set_word(GICD + 0x300, 0)
                set_word(GICC + 0x0C, 1023)

        def deliver_timer(_, pc, __, *___):
            nonlocal timer_ticks
            timer_ticks += 2 if expect_bsd_root else 26
            if drop_timer_irq or not (get_word(GICD + 0x100) & ARCH_BIT):
                return
            state = cpu.reg_read(UC_ARM_REG_CPSR)
            if state & 0x9F != 0x13 or timer_control & 3 != 1:
                return
            if (timer_ticks if expect_iokit else cpu.cpr_read(*CNTPCT)) < timer_compare:
                return
            set_word(GICD + 0x200, ARCH_BIT)
            set_word(GICC + 0x18, ARCH_IRQ)
            set_word(GICC + 0x0C, ARCH_IRQ)
            vector_entries.append(ARCH_IRQ)
            vbar = cpu.cpr_read(*CP15_MMU_REGS[-1])
            cpu.reg_write(UC_ARM_REG_CPSR, (state & ~0x3F) | 0x92)
            cpu.reg_write(UC_ARM_REG_SPSR, state)
            cpu.reg_write(UC_ARM_REG_LR, pc + 4)
            cpu.reg_write(UC_ARM_REG_PC, vbar + 0x18)

        def wake_idle(_, pc, size, *___):
            nonlocal timer_ticks
            if (size == 4 and timer_control & 3 == 1 and get_word(GICD + 0x100) & ARCH_BIT and
                    get_word(pc + 0x08000000) == 0xE320F003):
                # A physical timer wakes WFI even with CPSR.I set. The
                # following CPSIE lets the pending interrupt enter normally.
                timer_ticks = max(timer_ticks, timer_compare)
                cpu.reg_write(UC_ARM_REG_PC, pc + 4)

        cpu.hook_add(UC_HOOK_MEM_READ, gic_acknowledge, begin=GICC + 0x0C, end=GICC + 0x0C)
        cpu.hook_add(UC_HOOK_MEM_WRITE, gic_timer_write, begin=GICD + 0x100, end=GICC + 0x10)
        cpu.hook_add(UC_HOOK_CODE, observe_timer_programming, begin=0x80460000, end=0x804c0000)
        cpu.hook_add(UC_HOOK_BLOCK, deliver_timer, begin=0x80020000, end=0x80600000)
        if expect_bsd_root:
            cpu.hook_add(UC_HOOK_CODE, wake_idle, begin=0x800E0000, end=0x800F0000)
    if expect_cpu_irq:
        if gpt5_pending:
            set_word(GPT, 1 << 4)
            set_word(GPT + 4, 1 << 4)
            set_word(GICD + 0x20C, GPT_INT)

        def handle_gpt_write(_, __, target, size, value, *___):
            assert size == 4
            gpt_writes.append((target, value))
            if target == GPT + 8:
                assert value == 1 << 5
                set_word(GPT + 4, get_word(GPT + 4) & ~value)
            if target == GPT + 0x60 and value == 3 and not gpt_timeout:
                assert get_word(GPT) == 1 << 5 and get_word(GPT + 0x6C) == 13000
                assert get_word(GICD + 0x10C) == GPT_INT
                set_word(GPT + 4, get_word(GPT + 4) | (1 << 5))
                set_word(GICD + 0x20C, GPT_INT)
                set_word(GICC + 0x18, GPT_IRQ)
                set_word(GICC + 0x0C, GPT_IRQ)

        def deliver_irq(_, pc, __, *___):
            nonlocal arch_masked, platform_due
            state = cpu.reg_read(UC_ARM_REG_CPSR)
            if expect_arch_irq and (state & 0x1F) == 0x12 and vector_entries[-1:] == [ARCH_IRQ]:
                # Observe the mask write in the IRQ stub. Unicorn's coprocessor
                # API exposes the raw timer register used for injected status.
                if get_word(pc + 0x08000000) == 0xEE0E2F32:  # MCR CNTP_CTL, r2
                    arch_masked = bool(cpu.reg_read(UC_ARM_REG_R2) & 2)
            if (state & 0x9F) != 0x13:
                return
            interrupt = get_word(GICC + 0x18)
            if (platform_clock and interrupt == 1023 and get_word(GPT + 0x60) == 0x31 and
                vector_entries.count(ARCH_IRQ) < 2):
                count = cpu.cpr_read(*CNTPCT)
                if not platform_due:
                    platform_due = count + 13000
                if count < platform_due:
                    return
                platform_due = 0
                interrupt = ARCH_IRQ
                set_word(GICC + 0x18, interrupt)
                set_word(GICC + 0x0C, interrupt)
                cpu.cpr_write(*CNTP_CTL, 5)
                # This mode checks the platform driver's observable dispatch.
                arch_masked = True
            if interrupt not in (SGI, GPT_IRQ, ARCH_IRQ):
                return
            vector_entries.append(interrupt)
            vbar = cpu.cpr_read(*CP15_MMU_REGS[-1])
            cpu.reg_write(UC_ARM_REG_CPSR, (state & ~0x3F) | 0x92)
            cpu.reg_write(UC_ARM_REG_SPSR, state)
            cpu.reg_write(UC_ARM_REG_LR, pc + 4)
            cpu.reg_write(UC_ARM_REG_PC, vbar + 0x18)

        cpu.hook_add(UC_HOOK_MEM_WRITE, handle_gpt_write, begin=GPT, end=GPT + 0x7F)
        cpu.hook_add(UC_HOOK_CODE, deliver_irq, begin=0x800E3000, end=0x800E5000)
        if expect_arch_irq:
            def update_timer_pending(*_):
                ctl = cpu.cpr_read(*CNTP_CTL)
                if get_word(GPT + 0x60) == 0x31 and not vector_entries.count(ARCH_IRQ):
                    # Drive the comparator output while the GPT clock is on.
                    ctl = 5
                    cpu.cpr_write(*CNTP_CTL, 5)
                set_word(GICD + 0x200, ARCH_BIT if ctl & 7 == 5 else 0)

            cpu.hook_add(UC_HOOK_MEM_READ, update_timer_pending, begin=GICD + 0x200, end=GICD + 0x200)
    mapping_size = prefix_size + 0x2000
    cpu.mem_map(LOAD, mapping_size)
    cpu.mem_write(LOAD, bytes(boot[:mapping_size]))
    cpu.mem_map(FDT, (len(fdt) + 0xFFF) & ~0xFFF)
    cpu.mem_write(FDT, fdt)
    cpu.mem_map(LOG, 0x10000)
    # Map the real framebuffer with guard space before and after.
    cpu.mem_map(FB_FIRST, 0x600000)
    if head is None:
        head = len(previous)
    cpu.mem_write(LOG, struct.pack("<III", signature, head, len(previous)) + previous)

    if display:
        cpu.mem_map(OVL, 0x3000)
        registers = dict(OVL_REGISTERS)
        registers[0xFA0] = address
        if swapped:
            registers[0x090] |= 1 << 24
        for offset, value in registers.items():
            cpu.mem_write(OVL + offset, struct.pack("<I", value))
        cpu.mem_write(RDMA + 0x010, struct.pack("<I", 1))
    cpu.reg_write(UC_ARM_REG_CPSR, cpsr)
    args = (0, 0xFFFFFFFF, FDT, 0x12345678)
    for register, value in zip(ARG_REGS, args):
        cpu.reg_write(register, value)
    cpu.reg_write(UC_ARM_REG_LR, 0x87654320)
    cpu.reg_write(UC_ARM_REG_SP, 0x85000000)

    arrived = []

    def handoff(*_):
        # The linked XNU text can execute at the same virtual address as the
        # physical Linux entry. The loader only branches to Linux with MMU off.
        if xnu and cpu.cpr_read(*CP15_MMU_REGS[0]) & 1:
            return
        arrived.append(True)
        cpu.emu_stop()

    def guard_write(_, __, target, size, *___):
        assert FB <= target and target + size <= FB + FB_LENGTH, hex(target)

    cpu.hook_add(UC_HOOK_CODE, handoff, begin=LOAD + prefix_size, end=LOAD + prefix_size)
    cpu.hook_add(UC_HOOK_MEM_WRITE, guard_write, begin=FB_FIRST, end=FB_FIRST + 0x5FFFFF)
    try:
        end = 0 if xnu else LOAD + mapping_size
        cpu.emu_start(LOAD, end, timeout=60_000_000 if xnu else 15_000_000)
    except UcError as error:
        pc = cpu.reg_read(UC_ARM_REG_PC)
        state = cpu.reg_read(UC_ARM_REG_CPSR)
        raise AssertionError(
            f"ARM emulation stopped at PC {pc:#010x}, CPSR {state:#010x}, "
            f"SP {cpu.reg_read(UC_ARM_REG_SP):#010x}, CP15 {tuple(hex(cpu.cpr_read(*r)) for r in CP15_MMU_REGS)}, "
            f"IRQs {vector_entries}, writes {irq_writes}: {error}"
        ) from error
    if not arrived and (expect_timed_wait or expect_iokit):
        pc = cpu.reg_read(UC_ARM_REG_PC)
        cpsr_at_stop = cpu.reg_read(UC_ARM_REG_CPSR)
        if expect_pid1:
            witness = struct.unpack("<14I", cpu.mem_read(0x888013A0, 56))
        elif expect_bsd_root:
            witness = struct.unpack("<8I", cpu.mem_read(0x888013A0, 32))
        elif expect_iokit:
            witness = struct.unpack("<10I", cpu.mem_read(0x88801360, 40))
        else:
            witness = struct.unpack("<20I", cpu.mem_read(0x88801300, 80))
        length = get_word(0x88800A70)
        log = bytes(cpu.mem_read(0x88800A74, 2048))
        log = (log * 2)[length % 2048:length % 2048 + 2048] if length > 2048 else log[:length]
        raise AssertionError(f"XNU stopped at PC {pc:#x}, CPSR {cpsr_at_stop:#x}, "
                             f"IRQ entries {len(vector_entries)}, witness {tuple(map(hex, witness))}\n{log.decode(errors='replace')}")
    assert arrived, "Probe did not hand off to Linux"
    handoff_args = tuple(cpu.reg_read(reg) for reg in ARG_REGS)
    assert args == handoff_args, (args, handoff_args)
    assert cpu.reg_read(UC_ARM_REG_CPSR) == cpsr
    assert cpu.reg_read(UC_ARM_REG_SP) == 0x85000000
    assert cpu.reg_read(UC_ARM_REG_LR) == 0x87654320
    if xnu:
        assert tuple(cpu.cpr_read(*register) for register in CP15_MMU_REGS) == original_mmu
    if expect_scheduler:
        assert tuple(cpu.cpr_read(*register) for register in CP15_THREAD_REGS) == original_thread
        assert cpu.cpr_read(*CNTP_CVAL) == 0x0000123456789ABC
        assert cpu.cpr_read(*CNTP_CTL) & 3 == 2
        assert get_word(GPT + 0x60) == (0x31 if scheduler_busy else 0)
        assert get_word(GPT + 0x64) == 0x10
    if expect_timed_wait or expect_iokit:
        assert get_word(GICD + 0x100) == 0xFFFF and get_word(GICD + 0x300) == 0
        assert cpu.mem_read(GICD + 0x400 + ARCH_IRQ, 1) == b"\xa0"
        if expect_timed_wait and not (vm_abort or scheduler_busy or drop_timer_irq):
            witness = struct.unpack("<20I", cpu.mem_read(0x88801300, 80))
            assert len(vector_entries) >= 2, (vector_entries, tuple(map(hex, witness)))
    if expect_vm:
        l1 = struct.unpack("<4096I", cpu.mem_read(0x88808000, 0x4000))
        ram_mib = 32 if expect_mach_vm else 16
        ram_l2 = 0x8880C000
        managed_l2 = ram_l2 + ram_mib * 1024
        assert l1[0x800] == ram_l2 | 1
        assert l1[0x800 + ram_mib - 1] == (managed_l2 - 1024) | 1
        assert l1[0xC00] == managed_l2 | 1
        assert l1[0xFFF] == (managed_l2 + 0x100000) | 1
        assert get_word(ram_l2) == 0x88000452
        assert get_word(managed_l2 - 4) == (0x88000000 + (ram_mib << 20) - 4096) | 0x452
        if expect_mach_vm and not vm_abort:
            free_allocated, free_released = struct.unpack("<2I", cpu.mem_read(0x888012A8, 8))
            assert free_released - free_allocated == 2, (free_allocated, free_released)

    if expect_mmu:
        descriptors = {0x800 + index: ((0x880 + index) << 20) | 0x11402 for index in range(16)}
        descriptors[0x880] = 0x88011402
        if expect_hardware:
            descriptors[0x102] = 0x10210416 if expect_irq else 0x10218416
        if expect_irq:
            descriptors[0x100] = 0x10010416 if expect_cpu_irq else 0x10018416
            expected_writes = []
            if not block_sgi:
                expected_writes.append((GICD + 0xF00, 0x0200000F))
                expected_writes.append((GICD + 0xF1C, 1 << 24) if sgi_timeout else (GICC + 0x10, SGI))
            if expect_cpu_irq:
                if not (block_sgi or sgi_timeout):
                    events = [SGI]
                    if platform_clock:
                        events.extend((ARCH_IRQ, ARCH_IRQ))
                        expected_writes.extend(((GICC + 0x10, ARCH_IRQ), (GICC + 0x10, ARCH_IRQ)))
                    elif expect_arch_irq:
                        events.append(ARCH_IRQ)
                        expected_writes.append((GICC + 0x10, ARCH_IRQ))
                    elif not gpt_timeout:
                        events.append(GPT_IRQ)
                        expected_writes.append((GICC + 0x10, GPT_IRQ))
                    assert vector_entries == events, (vector_entries, events)
                    assert get_word(GICD + 0x10C) == get_word(GPT + 0x60) == 0
                    assert get_word(GICD + 0x20C) == (GPT_INT if gpt5_pending else 0)
                    assert get_word(GPT) == get_word(GPT + 4) == (1 << 4 if gpt5_pending else 0)
                    ack_count = 0 if platform_clock else 1 if gpt_timeout or expect_arch_irq else 2
                    assert gpt_writes.count((GPT + 8, 1 << 5)) == ack_count
                irq_writes = [(addr, value) for addr, value in irq_writes
                              if addr in (GICD + 0xF00, GICD + 0xF1C, GICC + 0x10)]
            assert irq_writes == expected_writes
        table = struct.unpack("<4096I", cpu.mem_read(0x88E04000, 0x4000))
        assert {index: value for index, value in enumerate(table) if value} == descriptors

    raw = bytes(cpu.mem_read(LOG, 0x10000))
    sig, head, used = struct.unpack_from("<III", raw)
    log = raw[12 + head:12 + used] + raw[12:12 + head] if sig == SIGNATURE else b""
    pixels = bytes(cpu.mem_read(FB, FB_LENGTH))
    return log, pixels


def pixel(frame, x, y):
    return struct.unpack_from("<I", frame, 4 * (x + 480 * y))[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path, help="A packaged probe image, --hold-loops 0 speeds up emulation")
    parser.add_argument("--vendor-dtb", type=Path,
                        help="Optional FDT reconstructed from the existing vendor /proc/device-tree capture")
    parser.add_argument("--log-only", action="store_true")
    parser.add_argument("--darwin-handoff", action="store_true")
    parser.add_argument("--xnu-entry", action="store_true")
    parser.add_argument("--expect-mmu", action="store_true", help="Verify XNU short-descriptor mappings")
    parser.add_argument("--expect-arm-init", action="store_true", help="Verify MMU and the native XNU ADT reader")
    parser.add_argument("--expect-hardware", action="store_true", help="Verify timer and read-only GIC samples")
    parser.add_argument("--expect-irq", action="store_true", help="Verify GPT and exactly one self SGI")
    parser.add_argument("--expect-cpu-irq", action="store_true", help="Verify the SGI and GPT IRQ vectors")
    parser.add_argument("--expect-platform-clock", action="store_true", help="Verify both Platform Expert clock events")
    parser.add_argument("--expect-vm", action="store_true", help="Verify XNU L1/L2, pmap and MMIO after handoff")
    parser.add_argument("--expect-mach-vm", action="store_true", help="Verify XNU kernel_map allocation and release")
    parser.add_argument("--expect-scheduler", action="store_true", help="Verify XNU first kernel thread and timebase")
    parser.add_argument("--expect-timed-wait", action="store_true", help="Verify native XNU timer wakeups")
    parser.add_argument("--expect-iokit", action="store_true", help="Verify A1260 IOKit device tree and platform")
    parser.add_argument("--expect-bsd-root", action="store_true", help="Verify a read-only HFS+ RAM root and file read")
    parser.add_argument("--expect-pid1", action="store_true", help="Verify static ARMv7 PID 1 and the BSD syscall round trip")
    parser.add_argument("--expect-dylinker", action="store_true", help="Verify PID 1 startup through the ARMv7 interpreter probe")
    args = parser.parse_args()
    args.expect_cpu_irq |= args.expect_platform_clock
    args.expect_irq |= args.expect_cpu_irq
    args.expect_hardware |= args.expect_irq
    args.expect_arm_init |= args.expect_hardware
    args.expect_mmu |= args.expect_arm_init
    args.expect_pid1 |= args.expect_dylinker
    args.expect_bsd_root |= args.expect_pid1
    args.expect_iokit |= args.expect_bsd_root
    args.expect_scheduler |= args.expect_timed_wait or args.expect_iokit
    args.expect_mach_vm |= args.expect_scheduler
    args.expect_vm |= args.expect_mach_vm
    if (args.expect_mmu or args.expect_vm) and not args.xnu_entry:
        parser.error("XNU MMU and arm_init checks require --xnu-entry")
    boot, zimage_size, _ = read_parts(args.image.read_bytes())
    fdt = boot[zimage_size:]
    if args.xnu_entry:
        prefix = struct.unpack_from("<I", boot, 0x38)[0]
        assert prefix % 0x100000 == 0 and 0x100000 <= prefix <= 0x500000
        options = dict(display=not args.log_only, prefix_size=prefix, xnu=True, expect_pid1=args.expect_pid1)
        for board_fdt in (fdt, args.vendor_dtb.read_bytes()) if args.vendor_dtb else (fdt,):
            log, _ = arm_run(boot, board_fdt, expect_mmu=args.expect_mmu,
                             expect_hardware=args.expect_hardware, expect_irq=args.expect_irq,
                             expect_cpu_irq=args.expect_cpu_irq, platform_clock=args.expect_platform_clock,
                             expect_vm=args.expect_vm, expect_mach_vm=args.expect_mach_vm,
                             expect_scheduler=args.expect_scheduler, expect_timed_wait=args.expect_timed_wait,
                             expect_iokit=args.expect_iokit, expect_bsd_root=args.expect_bsd_root, **options)
            assert b"A1260-XNU phase=unpack\nA1260-XNU phase=load size=" in log, log
            args_address = b"args=88800000" if args.expect_vm else b"args=88e00000"
            assert b"A1260-XNU phase=enter entry=880" in log and args_address in log, log
            assert b"A1260-XNU status=ok code=00000000 next=linux" in log, log
            if args.expect_vm:
                assert b"phase=vm stage=00000009 ttbr0=88808000 ttbr1=88808000 ttbcr=00000002" in log, log
                assert b"word=41313236" in log and b"gpt_control=00000031" in log, log
            if args.expect_mach_vm:
                assert b"phase=mach-vm stage=00000006 alloc=00000000" in log, log
                assert b"word0=41313236 word1=4d414348" in log, log
                assert b"phase=mach-vm-free pa0=00000000 pa1=00000000" in log, log
            if args.expect_scheduler:
                assert b"phase=scheduler stage=00000008" in log, log
                assert b"timer_hz=00c65d40 restored=00000001 panic_caller=00000000" in log, log
                switch = next(line for line in log.splitlines() if b"phase=thread-switch" in line)
                boot_thread, maintenance, resumed = (int(field.split(b"=")[1], 16) for field in switch.split()[-3:])
                assert boot_thread == resumed and maintenance and boot_thread != maintenance, switch
            if args.expect_timed_wait:
                waits = [line for line in log.splitlines() if b"phase=timer-wakeup" in line]
                assert len(waits) == 2 and b"phase=timed-wait stage=00000004" in log, log
                for line, expected_ns in zip(waits, (2_000_000, 5_000_000)):
                    fields = {key: int(value, 16) for key, value in
                              (field.split(b"=") for field in line.split()[2:])}
                    assert fields[b"deadline_ns"] == expected_ns <= fields[b"elapsed_ns"], line
                    assert fields[b"result"] == 1 and fields[b"iar"] == ARCH_IRQ, line
                    assert fields[b"irq_thread"] != boot_thread and fields[b"irq_thread"], line
            if args.expect_iokit:
                assert b"phase=iokit stage=0000000a" in log, log
                assert b"timer_hz=00c65d40 gicd=10211000 gicc=10212000 gic_restored=00000001" in log, log
            if args.expect_bsd_root:
                mode = b"mode=pid1" if args.expect_pid1 else b"mode=bsd-root"
                assert b"phase=ramdisk value=88700000" in log and mode in log, log
                assert b"phase=bsd-root stage=00000007" in log, log
                assert (b"mount_error=00000000 lookup_error=00000000 read_error=00000000 "
                        b"bytes=0000000f hash=d0c70618") in log, log
            if args.expect_pid1:
                record = next(line for line in log.splitlines() if b"phase=pid1" in line)
                fields = {key: int(value, 16) for key, value in
                          (field.split(b"=") for field in record.split()[2:])}
                assert fields[b"stage"] == 5 and fields[b"exec_error"] == 0, record
                assert fields[b"pid"] == 1 and fields[b"exit_value"] == 0x1260, record
                assert fields[b"cpsr"] & 0x1f == 0x10 and 0x1000 <= fields[b"pc"] < 0x2000, record
            if args.expect_dylinker:
                record = next(line for line in log.splitlines() if b"PID 1 dylinker:" in line)
                entry, header = (int(word, 16) for word in (record.split()[-4], record.split()[-1]))
                assert 0x1E000000 <= entry < 0x30000000 and header == 0x1000, record
            if args.expect_mmu:
                assert b"A1260-XNU phase=mmu va=800" in log, log
                assert b"ttbr0=88e04000 adt_va=80e00200 restored=yes" in log, log
            if args.expect_arm_init:
                phase = b"00000004" if args.expect_hardware else b"00000003"
                assert b"A1260-XNU phase=arm_init result=" + phase + b" stack_va=80" in log, log
                assert b"timer_hz=00c65d40 gicd=10211000 gicc=10212000" in log, log
            if args.expect_hardware:
                assert b"A1260-XNU phase=timer fault=00000000 " in log and b" advancing=yes" in log, log
                assert b"A1260-XNU phase=gic fault=00000000 " in log and b"gicc_iidr=0202043b" in log, log
            if args.expect_irq:
                assert b"A1260-XNU phase=gpt fault=00000000 ctl4=00000031 clk4=00000000 first4=000003e8 delta4=00000021" in log, log
                assert b"A1260-XNU phase=sgi result=00000005" in log and b"active_after=00000000" in log, log
                if args.expect_platform_clock:
                    assert b"phase=cpu-irq source=platform-timer-1 cpsr=" in log, log
                    assert b"phase=cpu-irq source=platform-timer-2 cpsr=" in log, log
                    assert b"phase=platform-clock stage=00000004 callbacks=00000002" in log, log
                elif args.expect_cpu_irq:
                    assert b"phase=cpu-irq source=sgi15 cpsr=" in log and b"pending=0000000f iar=0000000f" in log, log
                    assert b"phase=cpu-irq source=gpt6 cpsr=" in log and b"pending=0000007c iar=0000007c" in log, log
                    assert b"phase=gpt6-restore stage=00000003 status=00000000 pending=00000000 active=00000000 restored=yes" in log, log
                else:
                    assert b"iar=0000000f active=00008000 active_after=00000000" in log, log
            print(log.decode().strip())

        if args.expect_mmu:
            log, _ = arm_run(boot, fdt, long_descriptor=True, **options)
            assert b"A1260-XNU status=failed code=00000005 next=linux" in log, log
            print("PASS: LK long-descriptor state rejected without changing CP15 registers")

        if args.expect_vm:
            log, _ = arm_run(boot, fdt, expect_vm=True, expect_mach_vm=args.expect_mach_vm,
                             expect_scheduler=args.expect_scheduler, expect_timed_wait=args.expect_timed_wait,
                             expect_iokit=args.expect_iokit, expect_bsd_root=args.expect_bsd_root,
                             vm_abort=True, **options)
            assert b"phase=vm stage=00000008" in log and b"phase=vm-fault fault=00000003" in log, log
            assert b"status=failed code=00000012 next=linux" in log, log
            print("PASS: XNU abort vector reports a failed MMIO read and restores the Linux handoff")

        if args.expect_scheduler:
            log, _ = arm_run(boot, fdt, expect_vm=True, expect_mach_vm=True, expect_scheduler=True,
                             expect_timed_wait=args.expect_timed_wait, expect_iokit=args.expect_iokit,
                             expect_bsd_root=args.expect_bsd_root, scheduler_busy=True, **options)
            assert b"A1260: GPT6 or ARM timer already in use" in log, log
            assert b"phase=scheduler stage=00000003" in log, log
            assert b"status=failed code=00000014 next=linux" in log, log
            print("PASS: a busy GPT6 reports a panic, preserves the timer and resumes Linux")

        if args.expect_timed_wait:
            log, _ = arm_run(boot, fdt, expect_vm=True, expect_mach_vm=True, expect_scheduler=True,
                             expect_timed_wait=True, drop_timer_irq=True, **options)
            assert b"timeout=00000001 gic_restored=00000001" in log, log
            assert b"status=failed code=00000015 next=linux" in log, log
            print("PASS: an undelivered timer IRQ triggers the bounded watchdog and restores Linux")

        if args.expect_bsd_root:
            wrong_marker = bytearray(boot)
            marker = wrong_marker.rfind(b"A1260-HFS-ROOT\n", 0, prefix)
            assert marker >= 0
            wrong_marker[marker] = ord("X")
            log, _ = arm_run(wrong_marker, fdt, expect_vm=True, expect_mach_vm=True, expect_scheduler=True,
                             expect_iokit=True, expect_bsd_root=True, **options)
            assert b"phase=bsd-root stage=00000006" in log, log
            assert b"status=failed code=00000017 next=linux" in log, log
            print("PASS: marker mismatch after HFS+ mount returns a failed checkpoint and restores Linux")

        if args.expect_pid1:
            wrong_exit = bytearray(boot)
            instruction = struct.pack("<II", 0x03010260, 0x0A000000)  # movweq r0, #0x1260; beq
            offset = wrong_exit.rfind(instruction, 0, prefix)
            assert offset >= 0
            wrong_exit[offset] += 1
            log, _ = arm_run(wrong_exit, fdt, expect_vm=True, expect_mach_vm=True, expect_scheduler=True,
                             expect_iokit=True, expect_bsd_root=True, **options)
            assert b"phase=pid1 stage=00000004 exec_error=00000000 pid=00000001 exit_value=00001261" in log, log
            assert b"status=failed code=00000018 next=linux" in log, log
            print("PASS: unexpected PID 1 exit value is reported before returning to Linux")

        if args.expect_arm_init:
            unexpected_clock = fdt.replace(struct.pack(">I", 13000000), struct.pack(">I", 12000000))
            log, _ = arm_run(boot, unexpected_clock, **options)
            assert b"A1260-XNU phase=platform-invalid value=00b71b00" in log, log
            assert b"A1260-XNU status=rejected next=linux" in log, log
            assert b"A1260-XNU phase=enter" not in log
            print("PASS: unexpected board timer frequency rejected before calling XNU")

        if args.expect_cpu_irq and not args.expect_platform_clock:
            log, _ = arm_run(boot, fdt, expect_mmu=True, expect_hardware=True,
                             expect_irq=True, expect_cpu_irq=True, gpt5_pending=True, **options)
            assert b"source_status=00000030" in log, log
            assert b"phase=gpt6-restore stage=00000003 status=00000000 pending=10000000 active=00000000 restored=yes" in log, log
            assert b"status=ok code=00000000 next=linux" in log, log
            print("PASS: GPT5's latched status and pending interrupt survive the GPT6 test")
            log, _ = arm_run(boot, fdt, expect_mmu=True, expect_hardware=True,
                             expect_irq=True, expect_cpu_irq=True, gpt_timeout=True, gpt5_pending=True, **options)
            assert b"phase=gpt6-restore stage=00000003 status=00000000 pending=10000000 active=00000000 restored=yes" in log, log
            assert b"status=failed code=0000000f next=linux" in log, log
            print("PASS: GPT IRQ timeout restores the hardware state before Linux")
            log, _ = arm_run(boot, fdt, expect_mmu=True, expect_hardware=True, expect_irq=True,
                             expect_cpu_irq=True, gpt5_pending=True, expect_arch_irq=True, **options)
            assert b"phase=cpu-irq source=arm-timer cpsr=" in log and b"iar=0000001d source_status=00000005" in log, log
            assert b"status=ok code=00000000 next=linux" in log, log
            print("PASS: a busy GPT SPI falls back to the physical timer PPI")
        elif args.expect_irq and not args.expect_platform_clock:
            log, _ = arm_run(boot, fdt, expect_mmu=True, expect_hardware=True,
                             expect_irq=True, block_sgi=True, **options)
            assert b"A1260-XNU phase=sgi result=00000001" in log, log
            assert b"A1260-XNU status=failed code=0000000d next=linux" in log, log
            print("PASS: priority mask blocks the SGI probe before any GIC write")

            log, _ = arm_run(boot, fdt, expect_mmu=True, expect_hardware=True,
                             expect_irq=True, sgi_timeout=True, **options)
            assert b"A1260-XNU phase=sgi result=00000002" in log and b"pending_after=00000000" in log, log
            assert b"A1260-XNU status=failed code=0000000d next=linux" in log, log
            print("PASS: timed-out SGI withdraws only its own pending bit")

        damaged = bytearray(boot)
        payload = boot.index(b"XNL1", 0, prefix)
        damaged[payload + 8] ^= 1
        log, _ = arm_run(damaged, fdt, **options)
        assert b"A1260-XNU status=rejected stage=unpack next=linux" in log, log
        assert b"A1260-XNU phase=enter" not in log
        print("PASS: damaged XNU checksum rejected")

        if args.vendor_dtb:
            vendor = args.vendor_dtb.read_bytes()
            reservation = struct.pack(">4I", 0, 0x83FF0000, 0, 0x10000)
            assert vendor.count(reservation) == 1
            conflict = vendor.replace(reservation, struct.pack(">4I", 0, 0x88000000, 0, 0x10000))
            log, _ = arm_run(boot, conflict, xnu_memory=False, **options)
            assert b"A1260-XNU status=rejected stage=memory next=linux" in log, log
            print("PASS: overlapping DT reservation rejected before writing XNU RAM")
            if args.expect_mach_vm:
                conflict = vendor.replace(reservation, struct.pack(">4I", 0, 0x89000000, 0, 0x10000))
                log, _ = arm_run(boot, conflict, xnu_memory=False, **options)
                assert b"A1260-XNU status=rejected stage=memory next=linux" in log, log
                print("PASS: reservation in the extended Mach VM RAM window rejected")
        return
    if args.darwin_handoff:
        display = not args.log_only
        log, _ = arm_run(boot, fdt, display=display, prefix_size=HANDOFF_PREFIX_SIZE)
        assert b"A1260-DARWIN phase=enter entry=8000c000 args=8000e000 adt_va=8100e200" in log, log
        assert b"A1260-DARWIN status=ok code=00000000 next=linux" in log, log
        expected_video = b"video=bfb77000" if display else b"video=00000000"
        assert expected_video in log, log

        header = struct.pack("<5I", 0xFEEDFACE, 12, 9, 2, 3)
        start = boot.index(header, 0, HANDOFF_PREFIX_SIZE)
        damaged = bytearray(boot)
        struct.pack_into("<I", damaged, start + 28 + 24, 0x8100E000)
        log, _ = arm_run(damaged, fdt, display=display, prefix_size=HANDOFF_PREFIX_SIZE)
        assert b"A1260-DARWIN status=rejected next=linux" in log, log
        assert b"A1260-DARWIN phase=enter" not in log
        print("PASS: ARMv7 Mach-O, physical entry, boot_args/ADT, BSS and out-of-window rejection")

        if args.vendor_dtb:
            log, _ = arm_run(boot, args.vendor_dtb.read_bytes(), display=display,
                                 prefix_size=HANDOFF_PREFIX_SIZE)
            assert b"A1260-DARWIN status=ok code=00000000 next=linux" in log, log
            print("PASS: Darwin handoff using captured LK vendor DT")
        return
    if args.log_only:
        log, frame = arm_run(boot, fdt, display=False)
        assert b"screen=disabled next=linux" in log and not any(frame)
        if args.vendor_dtb:
            log, frame = arm_run(boot, args.vendor_dtb.read_bytes(), display=False)
            assert b"screen=disabled next=linux" in log and not any(frame)
        print("PASS: ramoops and Linux handoff with all display MMIO unmapped")
        return

    log, frame = arm_run(boot, fdt, previous=b"PREVIOUS\n")
    assert log.startswith(b"PREVIOUS\n")
    assert b"cpsr=c00000d3" in log and b"fdt=8e000000" in log and b"screen=painted next=linux" in log, log
    assert pixel(frame, 0, 0) == 0xFF45D19C and pixel(frame, 0, 100) == 0xFF132338
    assert pixel(frame, 84, 465) == 0xFFFA4141 and pixel(frame, 292, 465) == 0xFF4897FF
    assert pixel(frame, 81, 308) == 0xFFFFFFFF
    print("PASS: WT6580 screen, Linux ramoops and original LK arguments")

    feed = b"X" * LOG_CAPACITY
    log, frame = arm_run(boot, fdt, previous=feed, head=LOG_CAPACITY - 20, swapped=True)
    assert len(log) == LOG_CAPACITY and log.endswith(b"screen=painted next=linux\n")
    assert pixel(frame, 84, 465) == 0xFF4141FA
    print("PASS: ramoops append across end of ring and RGB swap")

    log, frame = arm_run(boot, fdt, address=0xBFFFFFFC, signature=0)
    assert b"screen=skipped next=linux" in log and not any(frame)
    print("PASS: invalid framebuffer does not write display RAM")

    invalid = b"no device tree" + fdt[14:]
    log, frame = arm_run(boot, invalid, previous=b"ORIGINAL\n")
    assert log == b"ORIGINAL\n" and not any(frame)
    log, frame = arm_run(boot, fdt, cpsr=0x60000053, previous=b"ORIGINAL\n")
    assert log == b"ORIGINAL\n" and not any(frame)
    wrong_board = fdt.replace(b"mediatek,mt6580\0", b"mediatek,mt6572\0")
    log, frame = arm_run(boot, wrong_board, previous=b"ORIGINAL\n")
    assert log == b"ORIGINAL\n" and not any(frame)
    print("PASS: early bypass with invalid DT, wrong board or unsafe CPU state")

    if args.vendor_dtb:
        log, frame = arm_run(boot, args.vendor_dtb.read_bytes())
        assert b"screen=painted next=linux" in log and any(frame)
        print("PASS: captured LK vendor DT")


if __name__ == "__main__":
    main()
