/*
 * meizu_stage1_start.S
 *
 * Freestanding AArch64 bare-metal entry for Meizu PRO 7 (MT6757CD) &
 * Meizu MX6 (MT6797) Stage-1 mtkloader.
 *
 * Boot contract from MediaTek Little Kernel (LK):
 *   - Loaded at 0x40080000 (MTK_KERNEL_LOAD_PA), MMU and caches OFF
 *   - x0 = physical address of LK-patched Flattened Device Tree (FDT)
 *   - x1..x3 = 0
 *
 * ARM64 Image header fields patched by chainboot-meizu.py:
 *   +0x10 (image_size): rounded total size covering Stage-1 + Android Image + XNUP
 *   +0x28 (res2)      : byte length of stock uncompressed Android Image at +0x40000
 *   +0x30 (res3)      : byte offset of "XNUP" payload from _start (0 if absent)
 *   +0x38 (magic)     : "ARM\x64" (0x644D5241)
 */

.global _start
.global meizu_chain_stub
.global meizu_chain_stub_end
.global meizu_jump_to_xnu
.global meizu_psci_smc
.global meizu_stage1_vectors

.section .text.boot, "ax"

_start:
    b       primary_entry           /* +0x00: code0 */
    .word   0                       /* +0x04: code1 */
    .quad   0x0000000000080000      /* +0x08: text_offset (512 KiB) */
    .quad   0x0000000002000000      /* +0x10: image_size (patched by packer) */
    .quad   0x000000000000000a      /* +0x18: flags (LE, 4K pages, anywhere) */
    .quad   0                       /* +0x20: res1 */
    .quad   0                       /* +0x28: res2 = Android Image length */
    .quad   0                       /* +0x30: res3 = XNUP payload offset */
    .ascii  "ARM\x64"               /* +0x38: magic */
    .word   0                       /* +0x3c: res5 / PE-COFF offset */

primary_entry:
    /* Mask all interrupts (SError, IRQ, FIQ, Debug) immediately. */
    msr     daifset, #0xf
    mov     x19, x0                 /* Preserve LK FDT physical pointer */

    /* Install early exception vectors for whichever EL LK handed off in. */
    mrs     x1, CurrentEL
    lsr     x1, x1, #2
    and     x1, x1, #3
    adrp    x2, meizu_stage1_vectors
    add     x2, x2, :lo12:meizu_stage1_vectors
    cmp     x1, #2
    b.ne    1f
    msr     vbar_el2, x2
    b       2f
1:
    msr     vbar_el1, x2
2:
    isb

    /* Place stack 32 KiB below _start (0x40078000), 16-byte aligned. */
    adr     x0, _start
    sub     x0, x0, #0x8000
    mov     sp, x0

    /* Clear .bss (8-byte aligned by meizu_stage1.ld). */
    ldr     x0, =__bss_start
    ldr     x1, =__bss_end
3:
    cmp     x0, x1
    b.hs    4f
    str     xzr, [x0], #8
    b       3b
4:
    dsb     sy

    /* Enter C Stage-1 loader with x0 = FDT PA. */
    mov     x0, x19
    bl      meizu_stage1_main

5:
    wfe
    b       5b

/*
 * meizu_jump_to_xnu(uint64_t entry_pa, uint64_t boot_args_pa)
 *
 * Milestone 1 XNU-8796 handoff: drops from EL2 -> EL1h (zeroing CNTVOFF_EL2
 * so virtual counter == physical counter!) or cleanly disables EL1 MMU/caches
 * and branches to XNU entry with x0 = boot_args_pa.
 */
.section .text, "ax"
.balign 4
meizu_jump_to_xnu:
    msr     daifset, #0xf
    mov     x16, x0                 /* entry_pa */
    mov     x0, x1                  /* boot_args_pa -> XNU x0 */

    mrs     x2, CurrentEL
    lsr     x2, x2, #2
    and     x2, x2, #3
    cmp     x2, #2
    b.ne    1f

    /* EL2 -> EL1h handoff: zero CNTVOFF_EL2 and enable AArch64 EL1. */
    msr     cntvoff_el2, xzr
    mov     x2, #(1 << 31)          /* HCR_EL2.RW = 1 (AArch64 EL1) */
    msr     hcr_el2, x2
    mov     x2, #0x3                /* CNTHCTL_EL2: allow EL1 physical timer */
    msr     cnthctl_el2, x2
    mov     x2, #0x3c5              /* SPSR_EL2: EL1h, DAIF masked */
    msr     spsr_el2, x2
    msr     elr_el2, x16
    dsb     sy
    isb
    eret

1:
    /* Already at EL1: ensure MMU (M), D-cache (C), I-cache (I) are off. */
    mrs     x2, sctlr_el1
    bic     x2, x2, #0x1            /* M */
    bic     x2, x2, #0x4            /* C */
    bic     x2, x2, #0x1000         /* I */
    msr     sctlr_el1, x2
    isb
    ic      iallu
    dsb     sy
    isb
    br      x16

/*
 * meizu_chain_stub(uint64_t dtb, uint64_t dst, uint64_t src,
 *                  uint64_t len, uint64_t entry)
 *
 * Position-independent trampoline copied to MTK_CHAIN_STUB_PA before copying
 * the stock Android Image from (_start + 0x40000) down to 0x40080000.
 * len must be non-zero and 8-byte aligned.
 */
.balign 4
meizu_chain_stub:
1:
    ldr     x6, [x2], #8
    str     x6, [x1], #8
    subs    x3, x3, #8
    b.hi    1b
    dsb     sy
    ic      iallu
    dsb     sy
    isb
    mov     x1, xzr
    mov     x2, xzr
    mov     x3, xzr
    br      x4
meizu_chain_stub_end:

/*
 * int64_t meizu_psci_smc(uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3)
 */
.balign 4
meizu_psci_smc:
    smc     #0
    ret

/*
 * Early exception vector table (16 entries x 0x80 bytes, 2 KiB aligned).
 */
.macro MEIZU_VEC off
    .balign 0x80
    mov     x0, #\off
    b       meizu_fault_common
.endm

meizu_fault_common:
    mrs     x4, CurrentEL
    lsr     x4, x4, #2
    and     x4, x4, #3
    cmp     x4, #2
    b.ne    1f
    mrs     x1, esr_el2
    mrs     x2, elr_el2
    mrs     x3, far_el2
    b       2f
1:
    mrs     x1, esr_el1
    mrs     x2, elr_el1
    mrs     x3, far_el1
2:
    adr     x5, _start
    sub     x5, x5, #0x10000
    mov     sp, x5
    bl      meizu_stage1_fault
3:
    wfe
    b       3b

    .balign 0x800
meizu_stage1_vectors:
    MEIZU_VEC 0x000
    MEIZU_VEC 0x080
    MEIZU_VEC 0x100
    MEIZU_VEC 0x180
    MEIZU_VEC 0x200
    MEIZU_VEC 0x280
    MEIZU_VEC 0x300
    MEIZU_VEC 0x380
    MEIZU_VEC 0x400
    MEIZU_VEC 0x480
    MEIZU_VEC 0x500
    MEIZU_VEC 0x580
    MEIZU_VEC 0x600
    MEIZU_VEC 0x680
    MEIZU_VEC 0x700
    MEIZU_VEC 0x780
