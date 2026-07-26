/* ==========================================================================
 *  linker.ld - link script for the bare-metal ARMv8-A bootloader.
 *
 *  QEMU's 'virt' machine loads a raw `-kernel` image at 0x4008_0000 (RAM starts
 *  at 0x4000_0000; the first 0x80000 is reserved). We therefore place our image
 *  base there and make sure the reset code (.text.boot from start.S) is the very
 *  first thing in the image, because execution begins at the image's first byte.
 *
 *  The script also carves out:
 *    - a primary stack (__stack_top),
 *    - a block of per-core secondary stacks (__sec_stack_top),
 *    - the .bss bounds (__bss_start/__bss_end) that start.S zeroes.
 * ========================================================================== */

ENTRY(_start)

/* Load/link address must match QEMU's -kernel entry for the 'virt' board. */
. = 0x40080000;

SECTIONS
{
    . = 0x40080000;

    /* .text.boot MUST come first so _start is at the image entry address. */
    .text : {
        KEEP(*(.text.boot))
        *(.text*)
    }

    .rodata : { *(.rodata*) }
    .data   : { *(.data*) }

    /* .bss is zeroed at runtime by start.S using these two symbols. */
    . = ALIGN(16);
    __bss_start = .;
    .bss : {
        *(.bss*)
        *(COMMON)
    }
    . = ALIGN(16);
    __bss_end = .;

    /* Primary core stack: 16 KiB. */
    . = ALIGN(16);
    . = . + 0x4000;
    __stack_top = .;

    /* Secondary cores' stacks: 4 KiB each x (NUM_CORES-1), plus headroom.
     * start.S computes each core's SP as __sec_stack_top - coreid*4096. */
    . = . + 0x4000;
    __sec_stack_top = .;

    /DISCARD/ : { *(.comment) *(.note*) }
}
