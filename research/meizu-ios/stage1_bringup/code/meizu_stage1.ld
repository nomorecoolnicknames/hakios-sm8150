/*
 * meizu_stage1.ld
 *
 * Linker script for freestanding AArch64 Stage-1 bare-metal mtkloader
 * targeting Meizu PRO 7 (MT6757CD) and Meizu MX6 (MT6797).
 *
 * LK decompresses the ARM64 Linux Image payload to 0x40080000 (MTK_KERNEL_LOAD_PA)
 * with MMU/caches off and x0 = FDT PA. The Stage-1 binary must fit within
 * MTK_CHAIN_OFFSET (0x40000 = 256 KiB) so the stock Android Image follows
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
       "Stage-1 loader image exceeds MTK_CHAIN_OFFSET (256 KiB)")
