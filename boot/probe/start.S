.syntax unified
.cpu cortex-a7
.arm
.section .text.start, "ax"
.global _start
.type _start, %function
_start:
    .rept 8
    mov r0, r0
    .endr
    b enter
    .word 0x016f2818
    .word 0
    .word 0                  @ Filled by build.py with prefix + Linux zImage size.
    .word 0x04030201
    .word 0x41313236       @ A1260 probe marker, distinct from the Linux extension.
#ifdef PROBE_XNU_ENTRY
    .word PROBE_PREFIX_SIZE
#endif

enter:
    mov r4, r0
    mov r5, r1
    mov r6, r2
    mov r7, r3
    mov r8, lr
    mov r9, sp

    mrs r10, cpsr
    and r12, r10, #0x1f
    cmp r12, #0x13           @ Run diagnostics only in SVC, with IRQ/FIQ masked.
    bne chain_linux
    and r12, r10, #0xc0
    cmp r12, #0xc0
    bne chain_linux
    tst r10, #0x200          @ Require little-endian data accesses.
    bne chain_linux
    mrc p15, 0, r11, c1, c0, 0
    tst r11, #0x5            @ Require MMU and data cache off.
    bne chain_linux

#ifdef PROBE_XNU_ENTRY
    @ Decode several MiB with I-cache enabled. The data cache and MMU stay off.
    mov r12, #0
    mcr p15, 0, r12, c7, c5, 0
    dsb sy
    orr r12, r11, #0x1000
    mcr p15, 0, r12, c1, c0, 0
    isb sy
#endif
    adr sp, _start
    add sp, sp, #PROBE_PREFIX_SIZE
    mov r0, r10
    mov r1, r11
    mov r2, r5
    mov r3, r6
    bl probe_main
#ifdef PROBE_XNU_ENTRY
    dsb sy
    mcr p15, 0, r11, c1, c0, 0
    isb sy
#endif

chain_linux:
    dsb sy
    mov sp, r9
    mov lr, r8
    mov r0, r4
    mov r1, r5
    mov r2, r6
    mov r3, r7
    msr cpsr_f, r10
    adr r12, _start
    add r12, r12, #PROBE_PREFIX_SIZE
    bx r12
.size _start, . - _start
#ifdef PROBE_DARWIN_HANDOFF
.global probe_base
.type probe_base, %function
probe_base:
    adr r0, _start
    bx lr
.size probe_base, . - probe_base

.section .rodata.fixture, "a"
.balign 4
.global fixture_start
.global fixture_end
fixture_start:
    .incbin PROBE_PAYLOAD
fixture_end:
#endif
#ifdef PROBE_ROOT_PAYLOAD
.section .rodata.rootfs, "a"
.balign 4
.global rootfs_start
.global rootfs_end
rootfs_start:
    .incbin PROBE_ROOT_PAYLOAD
rootfs_end:
#endif

.section .note.GNU-stack, "", %progbits
