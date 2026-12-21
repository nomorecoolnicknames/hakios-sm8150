/*
 * meizu_mtkloader.ld
 *
 * Linker script for freestanding AArch64 v2 HakiOS mtkloader targeting
 * Meizu PRO 7 (MT6757CD) and Meizu MX6 (MT6797).
 *
 * LK decompresses the ARM64 Linux Image payload to 0x40080000 with MMU/caches
 * OFF and x0 = FDT PA. The total loader image (including BSS) must fit strictly
 * within MZ_CHAIN_OFFSET (0x40000 = 256 KiB) so the stock Android Image follows
 * immediately at +0x40000.
 */

ENTRY(_start)

SECTIONS
{
    . = 0x40080000;

    .text : {
        KEEP(*(.text.boot))
        *(.text .text.*)
    }

    . = ALIGN(8);
    .rodata : {
        *(.rodata .rodata.*)
    }

    . = ALIGN(8);
    .data : {
        *(.data .data.*)
    }

    . = ALIGN(8);
    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(8);
        __bss_end = .;
    }

    . = ALIGN(16);
    __loader_end = .;

    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
        *(.ARM.exidx*)
        *(.ARM.attributes*)
    }
}

ASSERT((__loader_end - _start) <= 0x40000,
       "meizu_mtkloader exceeds MZ_CHAIN_OFFSET (256 KiB)")
