.syntax unified
.arm
.text
.globl _start
.p2align 2
_start:
#ifdef A1260_DYLD_PROBE
    movw    r2, #0x15a1
    cmp     r4, r2
    movne   r0, #3
    bne     exit_probe
#endif
    ldr     r1, [sp]
    cmp     r1, #1
    movne   r0, #1
    bne     exit_probe

    mov     r12, #20            @ getpid
    svc     #0x80
    bcs     bad_pid
    cmp     r0, #1
    movweq  r0, #0x1260
    beq     exit_probe
bad_pid:
    mov     r0, #2
exit_probe:
    mov     r12, #1             @ exit
    svc     #0x80
    udf     #0
