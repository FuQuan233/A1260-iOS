ENTRY(_start)
SECTIONS
{
    . = 0;
    .text : { KEEP(*(.text.start)) *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .unexpected : { *(.data .data.* .bss .bss.* .got .got.* COMMON) }
    ASSERT(SIZEOF(.unexpected) == 0, "probe must not have writable globals or GOT")
    ASSERT(. <= PROBE_CODE_LIMIT, "probe must fit before its reserved workspace and stack")
    /DISCARD/ : { *(.ARM.exidx* .ARM.extab* .comment .note*) }
}
