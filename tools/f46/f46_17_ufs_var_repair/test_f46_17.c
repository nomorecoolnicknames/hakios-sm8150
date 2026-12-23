/*
 * test_f46_17.c -- Host C11 unit test suite for F46-17 (`vayu_ufs_var_f46_logic.h`).
 *
 * Build & run (GCC + Clang, ASan/UBSan, 0 warnings):
 *   gcc   -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -O2 test_f46_17.c -o test_f46_17_gcc && ./test_f46_17_gcc
 *   clang -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -O2 test_f46_17.c -o test_f46_17_clang && ./test_f46_17_clang
 */
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include "vayu_ufs_var_f46_logic.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(expr) do { \
	if (expr) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #expr); \
	} \
} while (0)

static void
test_exact_geometry_constants(void)
{
	/* Verify exact byte/LBA geometry matching 11cc4e72 GPT + kern.bootargs */
	CHECK(VAYU_UFS_BLOCK_SIZE == 4096ULL);
	CHECK(VAYU_SDA33_DARWIN_START_LBA == 0x03548700ULL);
	CHECK(VAYU_SDA33_DARWIN_BLOCKS == 0x006000fbULL);
	CHECK(VAYU_SDA33_DARWIN_START_LBA + VAYU_SDA33_DARWIN_BLOCKS - 1ULL == 62162938ULL);

	CHECK(VAYU_UFS_VAR_REL_START == 0x00300000ULL);
	CHECK(VAYU_UFS_VAR_BLOCKS == 0x002f80f9ULL);
	CHECK(VAYU_UFS_VAR_BYTES == 12751704064ULL); /* ~11.876 GiB / 12,160.97 MiB */
	CHECK(VAYU_UFS_VAR_ABS_START == 59016960ULL);
	CHECK(VAYU_UFS_VAR_ABS_START + VAYU_UFS_VAR_BLOCKS - 1ULL == 62130168ULL);

	/* Partition contiguity & non-overlap on sda */
	CHECK(VAYU_SDA32_USERDATA_START_LBA + VAYU_SDA32_USERDATA_BLOCKS == VAYU_SDA35_MACOS_START_LBA);
	CHECK(VAYU_SDA35_MACOS_START_LBA + VAYU_SDA35_MACOS_BLOCKS == VAYU_SDA34_IOS27_START_LBA);
	CHECK(VAYU_SDA34_IOS27_START_LBA + VAYU_SDA34_IOS27_BLOCKS == VAYU_SDA33_DARWIN_START_LBA);

	/* Exact protected Tri-Boot absolute LBAs */
	CHECK(VAYU_IOS27_SLOT_ABS_START == 55854848ULL);
	CHECK(VAYU_IOS27_SLOT_ABS_START + VAYU_IOS27_SLOT_BLOCKS - 1ULL == 55871231ULL);
	CHECK(VAYU_MACOS_SLOT_ABS_START == 44861184ULL);
	CHECK(VAYU_MACOS_SLOT_ABS_START + VAYU_MACOS_SLOT_BLOCKS - 1ULL == 44877566ULL);
	CHECK(VAYU_MACOS_HKLAYOUT_ABS_START == 44877567ULL);
	CHECK(VAYU_DARWIN_HKLAYOUT_ABS_START == 57968383ULL);

	/* Exact internal sda33 packing around ufs_var */
	CHECK(VAYU_DARWIN_HKLAYOUT_REL_START + 1ULL == VAYU_DARWIN_WRITE_FIRST_REL);
	CHECK(VAYU_DARWIN_VARSTORE_S0_REL_START + VAYU_DARWIN_VARSTORE_TOTAL_BLOCKS == VAYU_UFS_VAR_REL_START);
	CHECK(VAYU_UFS_VAR_REL_START + VAYU_UFS_VAR_BLOCKS == VAYU_DARWIN_BOOT_TRIES_REL_START);
	CHECK(VAYU_DARWIN_BOOT_TRIES_REL_START + 1ULL == VAYU_DARWIN_STAGE_REL_START);
	CHECK(VAYU_DARWIN_STAGE_REL_START + VAYU_DARWIN_STAGE_BLOCKS == VAYU_DARWIN_STAGE_HEAD_REL_START);
	CHECK(VAYU_DARWIN_STAGE_HEAD_REL_START + 1ULL == VAYU_SDA33_DARWIN_BLOCKS);
}

static void
test_zero_overlap_proofs(void)
{
	/* Full ufs_var range is valid */
	CHECK(vayu_ufs_var_validate_write_range(VAYU_UFS_LUN_SDA,
	    VAYU_UFS_VAR_ABS_START, VAYU_UFS_VAR_BLOCKS) == VAYU_UFS_GUARD_OK);
	CHECK(vayu_ufs_var_validate_sda33_rel(
	    VAYU_UFS_VAR_REL_START, VAYU_UFS_VAR_BLOCKS) == VAYU_UFS_GUARD_OK);

	/* Single-block writes at first and last block of ufs_var are valid */
	CHECK(vayu_ufs_var_validate_sda33_rel(VAYU_UFS_VAR_REL_START, 1ULL) == VAYU_UFS_GUARD_OK);
	CHECK(vayu_ufs_var_validate_sda33_rel(
	    VAYU_UFS_VAR_REL_START + VAYU_UFS_VAR_BLOCKS - 1ULL, 1ULL) == VAYU_UFS_GUARD_OK);

	/* Explicit zero-overlap proofs against every protected Tri-Boot region */
	CHECK(!vayu_ufs_lba_overlap(VAYU_UFS_VAR_ABS_START, VAYU_UFS_VAR_BLOCKS,
	    VAYU_IOS27_SLOT_ABS_START, VAYU_IOS27_SLOT_BLOCKS));
	CHECK(!vayu_ufs_lba_overlap(VAYU_UFS_VAR_ABS_START, VAYU_UFS_VAR_BLOCKS,
	    VAYU_MACOS_SLOT_ABS_START, VAYU_MACOS_SLOT_BLOCKS));
	CHECK(!vayu_ufs_lba_overlap(VAYU_UFS_VAR_ABS_START, VAYU_UFS_VAR_BLOCKS,
	    VAYU_MACOS_HKLAYOUT_ABS_START, VAYU_MACOS_HKLAYOUT_BLOCKS));
	CHECK(!vayu_ufs_lba_overlap(VAYU_UFS_VAR_ABS_START, VAYU_UFS_VAR_BLOCKS,
	    VAYU_DARWIN_HKLAYOUT_ABS_START, VAYU_DARWIN_HKLAYOUT_BLOCKS));
	CHECK(!vayu_ufs_lba_overlap(VAYU_UFS_VAR_ABS_START, VAYU_UFS_VAR_BLOCKS,
	    VAYU_DARWIN_VARSTORE_ABS_START, VAYU_DARWIN_VARSTORE_TOTAL_BLOCKS));
	CHECK(!vayu_ufs_lba_overlap(VAYU_UFS_VAR_ABS_START, VAYU_UFS_VAR_BLOCKS,
	    VAYU_DARWIN_BOOT_TRIES_ABS_START, 1ULL));
	CHECK(!vayu_ufs_lba_overlap(VAYU_UFS_VAR_ABS_START, VAYU_UFS_VAR_BLOCKS,
	    VAYU_DARWIN_STAGE_ABS_START, VAYU_DARWIN_STAGE_BLOCKS));
	CHECK(!vayu_ufs_lba_overlap(VAYU_UFS_VAR_ABS_START, VAYU_UFS_VAR_BLOCKS,
	    VAYU_DARWIN_STAGE_HEAD_ABS_START, 1ULL));
}

static void
test_guard_rejections(void)
{
	uint64_t abs_tmp = 0ULL;

	/* Wrong LUN (sde49 boot partition on LUN 4) */
	CHECK(vayu_ufs_var_validate_write_range(VAYU_UFS_LUN_SDE_BOOT,
	    VAYU_UFS_VAR_ABS_START, 1ULL) == VAYU_UFS_GUARD_ERR_WRONG_LUN);
	CHECK(vayu_ufs_var_validate_write_range(1U,
	    VAYU_UFS_VAR_ABS_START, 1ULL) == VAYU_UFS_GUARD_ERR_WRONG_LUN);

	/* Empty & overflow attacks */
	CHECK(vayu_ufs_var_validate_write_range(VAYU_UFS_LUN_SDA,
	    VAYU_UFS_VAR_ABS_START, 0ULL) == VAYU_UFS_GUARD_ERR_EMPTY);
	CHECK(vayu_ufs_var_validate_write_range(VAYU_UFS_LUN_SDA,
	    UINT64_MAX - 10ULL, 20ULL) == VAYU_UFS_GUARD_ERR_OVERFLOW);
	CHECK(vayu_ufs_var_validate_write_range(VAYU_UFS_LUN_SDA,
	    VAYU_UFS_VAR_ABS_START, UINT64_MAX) == VAYU_UFS_GUARD_ERR_OVERFLOW);
	CHECK(!vayu_ufs_part_rel_to_abs(VAYU_SDA33_DARWIN_START_LBA, VAYU_SDA33_DARWIN_BLOCKS,
	    VAYU_UFS_VAR_REL_START, UINT64_MAX, &abs_tmp));

	/* Protected partitions & slots explicitly rejected */
	CHECK(vayu_ufs_var_validate_write_range(VAYU_UFS_LUN_SDA,
	    VAYU_SDA32_USERDATA_START_LBA, 1ULL) == VAYU_UFS_GUARD_ERR_OVERLAP_USERDATA);
	CHECK(vayu_ufs_var_validate_write_range(VAYU_UFS_LUN_SDA,
	    VAYU_MACOS_SLOT_ABS_START, 1ULL) == VAYU_UFS_GUARD_ERR_OVERLAP_MACOS);
	CHECK(vayu_ufs_var_validate_write_range(VAYU_UFS_LUN_SDA,
	    VAYU_MACOS_HKLAYOUT_ABS_START, 1ULL) == VAYU_UFS_GUARD_ERR_OVERLAP_MACOS);
	CHECK(vayu_ufs_var_validate_write_range(VAYU_UFS_LUN_SDA,
	    VAYU_IOS27_SLOT_ABS_START, 1ULL) == VAYU_UFS_GUARD_ERR_OVERLAP_IOS27);
	CHECK(vayu_ufs_var_validate_write_range(VAYU_UFS_LUN_SDA,
	    VAYU_DARWIN_HKLAYOUT_ABS_START, 1ULL) == VAYU_UFS_GUARD_ERR_OVERLAP_RO_SYS);
	CHECK(vayu_ufs_var_validate_sda33_rel(0ULL, 1ULL) == VAYU_UFS_GUARD_ERR_OVERLAP_RO_SYS);
	CHECK(vayu_ufs_var_validate_sda33_rel(
	    VAYU_DARWIN_VARSTORE_S1_REL_START, 1ULL) == VAYU_UFS_GUARD_ERR_OVERLAP_VARSTORE);

	/* Off-by-1 boundary checks around ufs_var */
	CHECK(vayu_ufs_var_validate_sda33_rel(
	    VAYU_UFS_VAR_REL_START - 1ULL, 1ULL) == VAYU_UFS_GUARD_ERR_OVERLAP_VARSTORE);
	CHECK(vayu_ufs_var_validate_sda33_rel(
	    VAYU_UFS_VAR_REL_START - 1ULL, 2ULL) == VAYU_UFS_GUARD_ERR_OVERLAP_VARSTORE);
	CHECK(vayu_ufs_var_validate_sda33_rel(
	    VAYU_UFS_VAR_REL_START, VAYU_UFS_VAR_BLOCKS + 1ULL) == VAYU_UFS_GUARD_ERR_OVERLAP_STAGE);
	CHECK(vayu_ufs_var_validate_sda33_rel(
	    VAYU_DARWIN_BOOT_TRIES_REL_START, 1ULL) == VAYU_UFS_GUARD_ERR_OVERLAP_STAGE);
	CHECK(vayu_ufs_var_validate_sda33_rel(
	    VAYU_DARWIN_STAGE_HEAD_REL_START, 1ULL) == VAYU_UFS_GUARD_ERR_OVERLAP_STAGE);

	/* Past end of darwin */
	CHECK(vayu_ufs_var_validate_write_range(VAYU_UFS_LUN_SDA,
	    VAYU_SDA33_DARWIN_START_LBA + VAYU_SDA33_DARWIN_BLOCKS, 1ULL) ==
	    VAYU_UFS_GUARD_ERR_OUTSIDE_UFS_VAR);
	/* GPT header at LBA 0 */
	CHECK(vayu_ufs_var_validate_write_range(VAYU_UFS_LUN_SDA, 0ULL, 6ULL) ==
	    VAYU_UFS_GUARD_ERR_OUTSIDE_UFS_VAR);
}

static void
test_vhb_classifier(void)
{
	/* Clean HFSX volume fitting inside ufs_var */
	CHECK(vayu_f46_vhb_classify(VAYU_HFSX_SIG_HFSX,
	    VAYU_HFSX_ATTR_UNMOUNTED | VAYU_HFSX_ATTR_JOURNALED,
	    4096U, (uint32_t)VAYU_UFS_VAR_BLOCKS, VAYU_UFS_VAR_BLOCKS) == VAYU_VHB_CLEAN);

	/* Dirty (unmounted bit clear) */
	CHECK(vayu_f46_vhb_classify(VAYU_HFSX_SIG_HFSX,
	    VAYU_HFSX_ATTR_JOURNALED,
	    4096U, (uint32_t)VAYU_UFS_VAR_BLOCKS, VAYU_UFS_VAR_BLOCKS) == VAYU_VHB_DIRTY);

	/* Inconsistent (matches 11cc4e72 current live state) */
	CHECK(vayu_f46_vhb_classify(VAYU_HFSX_SIG_HFSX,
	    VAYU_HFSX_ATTR_JOURNALED | VAYU_HFSX_ATTR_INCONSISTENT,
	    4096U, (uint32_t)VAYU_UFS_VAR_BLOCKS, VAYU_UFS_VAR_BLOCKS) == VAYU_VHB_INCONSISTENT);

	/* Reject bad signature, non-pow2 block size, oversized volume */
	CHECK(vayu_f46_vhb_classify(0x0000U, VAYU_HFSX_ATTR_UNMOUNTED, 4096U, 1000U, 1000ULL) ==
	    VAYU_VHB_INVALID);
	CHECK(vayu_f46_vhb_classify(VAYU_HFSX_SIG_HFSX, VAYU_HFSX_ATTR_UNMOUNTED, 3000U, 1000U, 1000ULL) ==
	    VAYU_VHB_INVALID);
	CHECK(vayu_f46_vhb_classify(VAYU_HFSX_SIG_HFSX, VAYU_HFSX_ATTR_UNMOUNTED,
	    4096U, (uint32_t)VAYU_UFS_VAR_BLOCKS + 1U, VAYU_UFS_VAR_BLOCKS) == VAYU_VHB_INVALID);
}

static void
test_fsck_state_machine(void)
{
	/* Default OFF (vayu_var_fsck_r=0): NEVER triggers -r rebuild */
	CHECK(vayu_f46_fsck_decide(false, VAYU_FSCK_STAGE_FY, 0, 0U) == VAYU_FSCK_ACT_MOUNT_RW);
	CHECK(vayu_f46_fsck_decide(false, VAYU_FSCK_STAGE_FY, 4, 0U) == VAYU_FSCK_ACT_MOUNT_RW);
	CHECK(vayu_f46_fsck_decide(false, VAYU_FSCK_STAGE_FY, 8, 0U) == VAYU_FSCK_ACT_FALLBACK_RAMFS);
	CHECK(vayu_f46_fsck_decide(false, VAYU_FSCK_STAGE_FY, -1, 0U) == VAYU_FSCK_ACT_FALLBACK_RAMFS);
	CHECK(vayu_f46_fsck_decide(false, VAYU_FSCK_STAGE_FY, 127, 0U) == VAYU_FSCK_ACT_FALLBACK_RAMFS);

	/* Opt-in ON (vayu_var_fsck_r=1): exit 8 triggers ONE rebuild -> verify -fn -> mount */
	CHECK(vayu_f46_fsck_decide(true, VAYU_FSCK_STAGE_FY, 0, 0U) == VAYU_FSCK_ACT_MOUNT_RW);
	CHECK(vayu_f46_fsck_decide(true, VAYU_FSCK_STAGE_FY, 8, 0U) == VAYU_FSCK_ACT_RUN_REBUILD);
	/* Budget exhausted: never loop on second exit 8 */
	CHECK(vayu_f46_fsck_decide(true, VAYU_FSCK_STAGE_FY, 8, 1U) == VAYU_FSCK_ACT_FALLBACK_RAMFS);
	/* Missing binary / signal crash never triggers rebuild */
	CHECK(vayu_f46_fsck_decide(true, VAYU_FSCK_STAGE_FY, 127, 0U) == VAYU_FSCK_ACT_FALLBACK_RAMFS);
	CHECK(vayu_f46_fsck_decide(true, VAYU_FSCK_STAGE_FY, -5, 0U) == VAYU_FSCK_ACT_FALLBACK_RAMFS);

	/* After rebuild: exit 0 -> verify -fn; exit 8 -> RAMFS fallback */
	CHECK(vayu_f46_fsck_decide(true, VAYU_FSCK_STAGE_REBUILD, 0, 1U) == VAYU_FSCK_ACT_RUN_VERIFY_N);
	CHECK(vayu_f46_fsck_decide(true, VAYU_FSCK_STAGE_REBUILD, 4, 1U) == VAYU_FSCK_ACT_RUN_VERIFY_N);
	CHECK(vayu_f46_fsck_decide(true, VAYU_FSCK_STAGE_REBUILD, 8, 1U) == VAYU_FSCK_ACT_FALLBACK_RAMFS);
	CHECK(vayu_f46_fsck_decide(true, VAYU_FSCK_STAGE_REBUILD, -5, 1U) == VAYU_FSCK_ACT_FALLBACK_RAMFS);

	/* After verify -fn: ONLY exit 0 allows RW mount */
	CHECK(vayu_f46_fsck_decide(true, VAYU_FSCK_STAGE_VERIFY_N, 0, 1U) == VAYU_FSCK_ACT_MOUNT_RW);
	CHECK(vayu_f46_fsck_decide(true, VAYU_FSCK_STAGE_VERIFY_N, 4, 1U) == VAYU_FSCK_ACT_FALLBACK_RAMFS);
	CHECK(vayu_f46_fsck_decide(true, VAYU_FSCK_STAGE_VERIFY_N, 8, 1U) == VAYU_FSCK_ACT_FALLBACK_RAMFS);
	CHECK(vayu_f46_fsck_decide(true, VAYU_FSCK_STAGE_VERIFY_N, 47, 1U) == VAYU_FSCK_ACT_FALLBACK_RAMFS);
}

static void
test_unmount_handshake_transitions(void)
{
	CHECK(vayu_f46_unmount_transition_valid(VAYU_VAR_UNMOUNT_NONE, VAYU_VAR_UNMOUNT_REGISTERED));
	CHECK(vayu_f46_unmount_transition_valid(VAYU_VAR_UNMOUNT_ASKED, VAYU_VAR_UNMOUNT_DONE));
	CHECK(vayu_f46_unmount_transition_valid(VAYU_VAR_UNMOUNT_ASKED, VAYU_VAR_UNMOUNT_FAILED));
	CHECK(!vayu_f46_unmount_transition_valid(VAYU_VAR_UNMOUNT_REGISTERED, VAYU_VAR_UNMOUNT_DONE));
	CHECK(!vayu_f46_unmount_transition_valid(VAYU_VAR_UNMOUNT_ASKED, VAYU_VAR_UNMOUNT_REGISTERED));
	CHECK(!vayu_f46_unmount_transition_valid(VAYU_VAR_UNMOUNT_NONE, VAYU_VAR_UNMOUNT_ASKED));
	CHECK(vayu_f46_unmount_transition_valid(VAYU_VAR_UNMOUNT_DONE, VAYU_VAR_UNMOUNT_NONE));
}

int
main(void)
{
	test_exact_geometry_constants();
	test_zero_overlap_proofs();
	test_guard_rejections();
	test_vhb_classifier();
	test_fsck_state_machine();
	test_unmount_handshake_transitions();

	printf("test_f46_17: %d passed, %d failed\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}
