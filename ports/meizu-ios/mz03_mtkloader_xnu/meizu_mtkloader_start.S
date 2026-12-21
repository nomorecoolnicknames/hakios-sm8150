/*
 * meizu_mtkloader_start.S
 *
 * Freestanding AArch64 v2 bare-metal entry for Meizu PRO 7 (MT6757CD) &
 * Meizu MX6 (MT6797) HakiOS mtkloader.
 *
 * Boot contract from MediaTek Little Kernel (LK):
 *   - Loaded at 0x40080000 (MZ_KERNEL_PA), MMU and caches OFF
 *   - x0 = physical address of LK-patched Flattened Device Tree (FDT)
 *   - x1..x3 = 0
 *
 * ARM64 Linux Image header fields patched by chainboot_meizu_v2.py:
 *   +0x10 (image_size): 1 MiB-aligned span covering loader + Android Image + XNUP
 *   +0x28 (res2)      : byte length of stock uncompressed Android Image at +0x40000
 *   +0x30 (res3)      : byte offset of "XNUP" payload from _start (0 if absent)
 *   +0x38 (magic)     : "ARM\x64" (0x644D5241)
 */

.global _start
.global meizu_jump_to_xnu
.global meizu_chain_stub
.global meizu_chain_stub_end
.global meizu_xnu_return_stub
.global meizu_dcache_clean_all
.global meizu_dcache_clean_range
.global meizu_psci_system_reset
.global meizu_psci_cpu_on
.global meizu_mtkloader_vectors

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
    msr     daifset, #0xf
    mov     x19, x0                 /* Preserve LK FDT physical pointer */

    mrs     x1, CurrentEL
    lsr     x1, x1, #2
    and     x1, x1, #3
    adrp    x2, meizu_mtkloader_vectors
    add     x2, x2, :lo12:meizu_mtkloader_vectors
    cmp     x1, #2
    b.ne    1f
    msr     vbar_el2, x2
    b       2f
1:
    msr     vbar_el1, x2
2:
    isb

    /* Stack 32 KiB below _start (0x40078000), 16-byte aligned. */
    adr     x0, _start
    sub     x0, x0, #0x8000
    mov     sp, x0

    /* Clear .bss (8-byte aligned by meizu_mtkloader.ld). */
    ldr     x0, =__bss_start
    ldr     x1, =__bss_end
3:
    cmp     x0, x1
    b.hs    4f
    str     xzr, [x0], #8
    b       3b
4:
    dsb     sy

    mov     x0, x19
    bl      meizu_mtkloader_main
5:
    wfe
    b       5b

/*
 * meizu_jump_to_xnu(uint64_t entry_pa, uint64_t boot_args_pa)
 *
 * Enters XNU at EL1h with MMU and caches OFF, x0 = boot_args_pa.
 * On EL2 -> EL1h drop, zeroes CNTVOFF_EL2 so virtual counter == physical counter!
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

    /* EL2 -> EL1h handoff: zero CNTVOFF_EL2, allow EL1 timers, AArch64 EL1h. */
    msr     cntvoff_el2, xzr
    mov     x2, #(1 << 31)          /* HCR_EL2.RW = 1 */
    msr     hcr_el2, x2
    mov     x2, #0x3                /* CNTHCTL_EL2: EL1PCTEN | EL1PCEN */
    msr     cnthctl_el2, x2
    mov     x2, #0x3c5              /* SPSR_EL2: EL1h, DAIF masked */
    msr     spsr_el2, x2
    msr     elr_el2, x16
    dsb     sy
    isb
    eret

1:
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
 * meizu_xnu_return_stub(log_pa, log_len, reason, code, elr, far)
 *
 * Target of XNU's loader_stub_slot[1] ("XNULDRST") on panic, early exception,
 * checkpoint, or loader_return_after expiry. Cleans all D-cache levels to PoC,
 * disables MMU/caches, restores loader vectors & stack, records x29/x30/TCR/TTBR1
 * into mz_xnu_fp[4], and calls C meizu_xnu_returned().
 */
.balign 4
meizu_xnu_return_stub:
    msr     daifset, #0xf
    mov     x19, x0
    mov     x20, x1
    mov     x21, x2
    mov     x22, x3
    mov     x23, x4
    mov     x24, x5
    mov     x25, x29
    mov     x26, x30

    bl      meizu_dcache_clean_all

    mrs     x9, sctlr_el1
    bic     x9, x9, #0x1            /* M */
    bic     x9, x9, #0x4            /* C */
    bic     x9, x9, #0x1000         /* I */
    msr     sctlr_el1, x9
    isb
    ic      iallu
    tlbi    vmalle1
    dsb     sy
    isb

    adrp    x9, meizu_mtkloader_vectors
    add     x9, x9, :lo12:meizu_mtkloader_vectors
    msr     vbar_el1, x9
    isb

    adrp    x9, mz_xnu_fp
    add     x9, x9, :lo12:mz_xnu_fp
    str     x25, [x9, #0]
    str     x26, [x9, #8]
    mrs     x10, tcr_el1
    str     x10, [x9, #16]
    mrs     x10, ttbr1_el1
    str     x10, [x9, #24]

    adr     x9, _start
    sub     x9, x9, #0x8000
    mov     sp, x9

    mov     x0, x19
    mov     x1, x20
    mov     x2, x21
    mov     x3, x22
    mov     x4, x23
    mov     x5, x24
    bl      meizu_xnu_returned
1:
    wfe
    b       1b

/*
 * Clean and invalidate every data/unified cache level up to PoC by set/way.
 */
.balign 4
meizu_dcache_clean_all:
    mrs     x0, clidr_el1
    and     w3, w0, #0x07000000
    lsr     w3, w3, #23             /* LoC * 2 */
    cbz     w3, 5f
    mov     w10, #0                 /* level * 2 */
1:
    add     w2, w10, w10, lsr #1    /* level * 3 */
    lsr     w1, w0, w2
    and     w1, w1, #7
    cmp     w1, #2
    b.lt    4f
    msr     csselr_el1, x10
    isb
    mrs     x1, ccsidr_el1
    and     w2, w1, #7
    add     w2, w2, #4              /* log2(line size) */
    ubfx    w4, w1, #3, #10         /* ways - 1 */
    clz     w5, w4
    ubfx    w7, w1, #13, #15        /* sets - 1 */
2:
    mov     w9, w4
3:
    lsl     w6, w9, w5
    orr     w11, w10, w6
    lsl     w6, w7, w2
    orr     w11, w11, w6
    dc      cisw, x11
    subs    w9, w9, #1
    b.ge    3b
    subs    w7, w7, #1
    b.ge    2b
4:
    add     w10, w10, #2
    cmp     w3, w10
    b.gt    1b
5:
    dsb     sy
    isb
    ret

/*
 * meizu_dcache_clean_range(uint64_t va, uint64_t len)
 */
.balign 4
meizu_dcache_clean_range:
    add     x1, x0, x1
    bic     x0, x0, #63
1:
    cmp     x0, x1
    b.hs    2f
    dc      civac, x0
    add     x0, x0, #64
    b       1b
2:
    dsb     sy
    ret

/*
 * meizu_chain_stub(dtb, dst, src, len, entry)
 *
 * Position-independent trampoline copied to MZ_CHAIN_STUB_PA before copying
 * stock Android Image from (_start + 0x40000) down to 0x40080000.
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
 * PSCI SYSTEM_RESET (keeps DRAM in self-refresh through ATF when supported).
 */
.balign 4
meizu_psci_system_reset:
    ldr     x0, =0x84000009
    smc     #0
    ret

/*
 * meizu_psci_cpu_on(mpidr, entry_pa, ctx):
 * Tries PSCI CPU_ON SMC64 (0xC4000003) first; if ATF answers NOT_SUPPORTED (-1),
 * falls back to SMC32 (0x84000003), matching MX6 stock DTB's cpu_on = <0x84000003>.
 */
.balign 4
meizu_psci_cpu_on:
    mov     x4, x0
    mov     x5, x1
    mov     x6, x2
    ldr     x0, =0xc4000003
    mov     x1, x4
    mov     x2, x5
    mov     x3, x6
    smc     #0
    cmn     x0, #1                  /* RET_NOT_SUPPORTED (-1)? */
    b.ne    1f
    ldr     x0, =0x84000003
    mov     x1, x4
    mov     x2, x5
    mov     x3, x6
    smc     #0
1:
    ret

/*
 * Exception vector table (16 x 0x80 bytes, 2 KiB aligned).
 */
.macro MZ_VEC off
    .balign 0x80
    mov     x0, #\off
    b       mz_fault_common
.endm

mz_fault_common:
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
    bl      meizu_loader_fault
3:
    wfe
    b       3b

    .balign 0x800
meizu_mtkloader_vectors:
    MZ_VEC 0x000
    MZ_VEC 0x080
    MZ_VEC 0x100
    MZ_VEC 0x180
    MZ_VEC 0x200
    MZ_VEC 0x280
    MZ_VEC 0x300
    MZ_VEC 0x380
    MZ_VEC 0x400
    MZ_VEC 0x480
    MZ_VEC 0x500
    MZ_VEC 0x580
    MZ_VEC 0x600
    MZ_VEC 0x680
    MZ_VEC 0x700
    MZ_VEC 0x780
