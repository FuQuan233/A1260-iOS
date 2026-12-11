.syntax unified
.arm
.text
.globl _start
.p2align 2
_start:
    @ XNU places the main Mach-O header pointer before argc.
    ldr     r2, [sp], #4
    ldr     r0, [r2]
    movw    r1, #0xface
    movt    r1, #0xfeed
    cmp     r0, r1
    bne     invalid_image

    ldr     r3, [r2, #16]       @ ncmds
    ldr     r0, [r2, #20]       @ sizeofcmds
    movw    r1, #4068           @ commands must fit in the first page
    cmp     r0, r1
    bhi     invalid_image
    add     r2, r2, #28
    add     r5, r2, r0

next_command:
    subs    r3, r3, #1
    bmi     invalid_image
    sub     r6, r5, r2
    cmp     r6, #8
    blo     invalid_image
    ldmia   r2, {r0, r1}
    cmp     r1, #8
    blo     invalid_image
    cmp     r1, r6
    bhi     invalid_image
    tst     r1, #3
    bne     invalid_image
    cmp     r0, #5              @ LC_UNIXTHREAD
    beq     enter_main
    add     r2, r2, r1
    b       next_command

enter_main:
    cmp     r1, #84
    bne     invalid_image
    ldr     r0, [r2, #8]
    cmp     r0, #1              @ ARM_THREAD_STATE
    bne     invalid_image
    ldr     r0, [r2, #12]
    cmp     r0, #17
    bne     invalid_image
    ldr     r0, [r2, #76]       @ ARM PC in the LC_UNIXTHREAD state
    cmp     r0, #0
    beq     invalid_image
    tst     r0, #3
    bne     invalid_image
    movw    r4, #0x15a1         @ PID 1 verifies the transfer
    bx      r0

invalid_image:
    mov     r0, #4
    mov     r12, #1             @ exit
    svc     #0x80
    udf     #0
