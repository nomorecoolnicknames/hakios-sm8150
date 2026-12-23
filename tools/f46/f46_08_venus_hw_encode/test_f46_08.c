/*
 * F46-08 Host C11 ASan+UBSan Verification Suite for SM8150 Venus VPU5 M2 HW Encode.
 *
 * Build & run (GCC 11 & Clang 14):
 *   gcc -std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -Wshadow -fsanitize=address,undefined \
 *       test_f46_08.c -o test_f46_08_gcc && ./test_f46_08_gcc
 *   clang -std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -Wshadow -fsanitize=address,undefined \
 *       test_f46_08.c -o test_f46_08_clang && setarch $(uname -m) -R ./test_f46_08_clang
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vayu_venus_m2_f46_logic.h"

static uint32_t g_pass = 0u;
static uint32_t g_fail = 0u;

#define CHECK(cond) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
	} \
} while (0)

static void
test_constants_and_guards(void)
{
	/* Exact vayu-r-oss vidc_hfi_helper.h & vidc_hfi.h constants. */
	CHECK(VAYU_HFI_VPU5_CMD_SYS_SESSION_INIT == 0x00010007u);
	CHECK(VAYU_HFI_VPU5_CMD_SESSION_SET_PROPERTY == 0x00011001u);
	CHECK(VAYU_HFI_VPU5_CMD_SESSION_SET_BUFFERS == 0x00011002u);
	CHECK(VAYU_HFI_VPU5_CMD_SESSION_LOAD_RESOURCES == 0x00211001u);
	CHECK(VAYU_HFI_VPU5_CMD_SESSION_START == 0x00211002u);
	CHECK(VAYU_HFI_VPU5_CMD_SESSION_EMPTY_BUFFER == 0x00211004u);
	CHECK(VAYU_HFI_VPU5_CMD_SESSION_FILL_BUFFER == 0x00211005u);
	CHECK(VAYU_HFI_VPU5_CMD_SESSION_GET_PROPERTY == 0x00211009u);

	CHECK(VAYU_HFI_VPU5_PROP_PARAM_BUFFER_COUNT_ACTUAL == 0x00201001u);
	CHECK(VAYU_HFI_VPU5_PROP_PARAM_BUFFER_SIZE_MINIMUM == 0x0020100cu);
	CHECK(VAYU_HFI_VPU5_PROP_CONFIG_BUFFER_REQUIREMENTS == 0x00202001u);
	CHECK(VAYU_HFI_VPU5_PROP_PARAM_WORK_MODE == 0x00001015u);
	CHECK(VAYU_HFI_VPU5_PROP_PARAM_WORK_ROUTE == 0x00001017u);
	CHECK(VAYU_HFI_VPU5_PROP_CONFIG_VENC_TARGET_BITRATE == 0x02006001u);
	CHECK(VAYU_HFI_VPU5_PROP_CONFIG_VENC_IDR_PERIOD == 0x02006002u);
	CHECK(VAYU_HFI_VPU5_PROP_CONFIG_VENC_INTRA_PERIOD == 0x02006003u);
	CHECK(VAYU_HFI_VPU5_PROP_CONFIG_VENC_REQ_SYNC_FRAME == 0x02006004u);
	CHECK(VAYU_HFI_VPU5_PROP_CONFIG_VENC_SYNC_SEQ_HDR == 0x02006008u);
	CHECK(VAYU_HFI_VPU5_ALL_LAYER_ID == 0xffu);

	/* Unsupported SM8150 VPU5 properties/commands caught statically & at runtime. */
	CHECK(vayu_hfi_vpu5_prop_is_unsupported(0x02006007u));
	CHECK(vayu_hfi_vpu5_prop_is_unsupported(0x00001002u));
	CHECK(!vayu_hfi_vpu5_prop_is_unsupported(VAYU_HFI_VPU5_PROP_CONFIG_VENC_TARGET_BITRATE));
	CHECK(!vayu_hfi_vpu5_prop_is_unsupported(VAYU_HFI_VPU5_PROP_PARAM_BUFFER_COUNT_ACTUAL));
	CHECK(!vayu_hfi_vpu5_prop_is_unsupported(VAYU_HFI_VPU5_PROP_PARAM_WORK_ROUTE));

	CHECK(vayu_hfi_vpu5_cmd_is_unsupported(VAYU_HFI_VPU5_CMD_SYS_PING));
	CHECK(!vayu_hfi_vpu5_cmd_is_unsupported(VAYU_HFI_VPU5_CMD_SYS_INIT));
	CHECK(!vayu_hfi_vpu5_cmd_is_unsupported(VAYU_HFI_VPU5_CMD_SYS_SESSION_INIT));

	/* Dynamic buffer mode: SET_BUFFERS allowed ONLY for internal scratch/persist. */
	CHECK(!vayu_hfi_vpu5_buf_type_uses_set_buffers(VAYU_HFI_VPU5_BUF_INPUT));
	CHECK(!vayu_hfi_vpu5_buf_type_uses_set_buffers(VAYU_HFI_VPU5_BUF_OUTPUT));
	CHECK(!vayu_hfi_vpu5_buf_type_uses_set_buffers(VAYU_HFI_VPU5_BUF_OUTPUT2));
	CHECK(!vayu_hfi_vpu5_buf_type_uses_set_buffers(VAYU_HFI_VPU5_BUF_INTERNAL_RECON));
	CHECK(vayu_hfi_vpu5_buf_type_uses_set_buffers(VAYU_HFI_VPU5_BUF_INTERNAL_PERSIST));
	CHECK(vayu_hfi_vpu5_buf_type_uses_set_buffers(VAYU_HFI_VPU5_BUF_INTERNAL_PERSIST_1));
	CHECK(vayu_hfi_vpu5_buf_type_uses_set_buffers(VAYU_HFI_VPU5_BUF_INTERNAL_SCRATCH));
	CHECK(vayu_hfi_vpu5_buf_type_uses_set_buffers(VAYU_HFI_VPU5_BUF_INTERNAL_SCRATCH_1));
	CHECK(vayu_hfi_vpu5_buf_type_uses_set_buffers(VAYU_HFI_VPU5_BUF_INTERNAL_SCRATCH_2));

	/* Human-readable decoders. */
	CHECK(strcmp(vayu_hfi_vpu5_err_name(0x1004u), "HFI_ERR_SESSION_INVALID_SESSION_ID") == 0);
	CHECK(strcmp(vayu_hfi_vpu5_err_name(0x1007u), "HFI_ERR_SESSION_UNSUPPORTED_PROPERTY") == 0);
	CHECK(strcmp(vayu_hfi_vpu5_err_name(0x1010u), "HFI_ERR_SESSION_UNSUPPORT_BUFFERTYPE") == 0);
	CHECK(strcmp(vayu_hfi_vpu5_err_name(0x1011u), "HFI_ERR_SESSION_BUFFERCOUNT_TOOSMALL") == 0);
	CHECK(strcmp(vayu_hfi_vpu5_msg_name(VAYU_HFI_VPU5_MSG_EVENT_NOTIFY), "MSG_EVENT_NOTIFY") == 0);
	CHECK(strcmp(vayu_hfi_vpu5_event_name(VAYU_HFI_VPU5_EVENT_SESSION_ERROR), "EVT_SESSION_ERROR") == 0);
	CHECK(strcmp(vayu_hfi_vpu5_stage_name(VAYU_HFI_STAGE_LOAD_RESOURCES), "LOAD_RESOURCES") == 0);
}

static void
test_packet_builders(void)
{
	uint32_t pkt[32];
	uint32_t sz;
	const uint32_t sid = 0x5e551001u;

	/* SYS_UBWC_CONFIG */
	{
		struct vayu_hfi_vpu5_ubwc_cfg u = { 0x5u, 8u, 32u, 16u, 0u, { 0u, 0u } };
		memset(pkt, 0xaa, sizeof(pkt));
		sz = vayu_hfi_vpu5_sys_ubwc_config(pkt, 32u, &u);
		CHECK(sz == 44u);
		CHECK(pkt[0] == 44u && pkt[1] == VAYU_HFI_VPU5_CMD_SYS_SET_PROPERTY);
		CHECK(pkt[2] == 1u && pkt[3] == VAYU_HFI_VPU5_PROP_SYS_UBWC_CONFIG);
		CHECK(pkt[4] == 0x5u && pkt[5] == 8u && pkt[6] == 32u && pkt[7] == 16u);
		CHECK(vayu_hfi_vpu5_sys_ubwc_config(pkt, 10u, &u) == 0u);
		CHECK(vayu_hfi_vpu5_sys_ubwc_config(NULL, 32u, &u) == 0u);
	}

	/* SYS_SESSION_INIT */
	memset(pkt, 0, sizeof(pkt));
	sz = vayu_hfi_vpu5_session_init(pkt, 32u, sid, VAYU_HFI_VPU5_DOMAIN_ENC, VAYU_HFI_VPU5_CODEC_HEVC);
	CHECK(sz == 20u);
	CHECK(pkt[0] == 20u && pkt[1] == 0x00010007u && pkt[2] == sid);
	CHECK(pkt[3] == 1u && pkt[4] == 0x2000u);
	CHECK(vayu_hfi_vpu5_session_init(pkt, 4u, sid, 1u, 0x2000u) == 0u);
	CHECK(vayu_hfi_vpu5_session_init(pkt, 32u, 0u, 1u, 0x2000u) == 0u);
	CHECK(vayu_hfi_vpu5_session_init(pkt, 32u, sid, 99u, 0x2000u) == 0u);
	CHECK(vayu_hfi_vpu5_session_init(pkt, 32u, sid, 1u, 0x1234u) == 0u);

	/* Banned properties rejected by vayu_hfi_vpu5_session_set_prop */
	{
		const uint32_t dummy[2] = { 8000000u, 0xffu };
		CHECK(vayu_hfi_vpu5_session_set_prop(pkt, 32u, sid, 0x02006007u, dummy, 2u) == 0u);
		CHECK(vayu_hfi_vpu5_session_set_prop(pkt, 32u, sid, 0x00001002u, dummy, 2u) == 0u);
	}

	/* FRAME_SIZE */
	sz = vayu_hfi_vpu5_session_frame_size(pkt, 32u, sid, VAYU_HFI_VPU5_BUF_INPUT, 1280u, 720u);
	CHECK(sz == 32u);
	CHECK(pkt[0] == 32u && pkt[1] == 0x00011001u && pkt[2] == sid && pkt[3] == 1u);
	CHECK(pkt[4] == 0x00001001u && pkt[5] == 1u && pkt[6] == 1280u && pkt[7] == 720u);
	CHECK(vayu_hfi_vpu5_session_frame_size(pkt, 32u, sid, 1u, 127u, 720u) == 0u);

	/* WORK_ROUTE & WORK_MODE */
	sz = vayu_hfi_vpu5_session_work_route(pkt, 32u, sid, VAYU_HFI_VPU5_WORK_ROUTE_2);
	CHECK(sz == 24u && pkt[4] == 0x00001017u && pkt[5] == 2u);
	CHECK(vayu_hfi_vpu5_session_work_route(pkt, 32u, sid, 3u) == 0u);

	sz = vayu_hfi_vpu5_session_work_mode(pkt, 32u, sid, VAYU_HFI_VPU5_WORK_MODE_2);
	CHECK(sz == 24u && pkt[4] == 0x00001015u && pkt[5] == 2u);
	CHECK(vayu_hfi_vpu5_session_work_mode(pkt, 32u, sid, 0u) == 0u);

	/* TARGET_BITRATE: verify layer_id == 0xFF (MSM_VIDC_ALL_LAYER_ID) */
	sz = vayu_hfi_vpu5_session_target_bitrate(pkt, 32u, sid, 8000000u);
	CHECK(sz == 28u && pkt[4] == 0x02006001u && pkt[5] == 8000000u && pkt[6] == 0xffu);
	CHECK(vayu_hfi_vpu5_session_target_bitrate(pkt, 32u, sid, 0u) == 0u);

	/* PROFILE_LEVEL: both HEVC Main L5.1 and H.264 High L5.1 */
	sz = vayu_hfi_vpu5_session_profile_level(pkt, 32u, sid, VAYU_HFI_VPU5_CODEC_HEVC);
	CHECK(sz == 28u && pkt[4] == 0x00001005u && pkt[5] == 0x1u && pkt[6] == 0x100u);
	sz = vayu_hfi_vpu5_session_profile_level(pkt, 32u, sid, VAYU_HFI_VPU5_CODEC_H264);
	CHECK(sz == 28u && pkt[4] == 0x00001005u && pkt[5] == 0x4u && pkt[6] == 0x8000u);

	/* IDR_PERIOD, INTRA_PERIOD, REQUEST_SYNC_FRAME (0 payload words = 20 bytes) */
	sz = vayu_hfi_vpu5_session_idr_period(pkt, 32u, sid, 1u);
	CHECK(sz == 24u && pkt[4] == 0x02006002u && pkt[5] == 1u);
	sz = vayu_hfi_vpu5_session_intra_period(pkt, 32u, sid, 29u, 0u);
	CHECK(sz == 28u && pkt[4] == 0x02006003u && pkt[5] == 29u && pkt[6] == 0u);
	sz = vayu_hfi_vpu5_session_request_sync_frame(pkt, 32u, sid);
	CHECK(sz == 20u && pkt[0] == 20u && pkt[4] == 0x02006004u);

	/* BUFFER_COUNT_ACTUAL (32 bytes, 0x00201001) & BUFFER_SIZE_MINIMUM (28 bytes, 0x0020100c) */
	sz = vayu_hfi_vpu5_session_buffer_count_actual(pkt, 32u, sid, VAYU_HFI_VPU5_BUF_INPUT, 4u, 2u);
	CHECK(sz == 32u && pkt[4] == 0x00201001u && pkt[5] == 1u && pkt[6] == 4u && pkt[7] == 2u);
	CHECK(vayu_hfi_vpu5_session_buffer_count_actual(pkt, 32u, sid, 1u, 2u, 4u) == 0u); /* actual < min_host */

	sz = vayu_hfi_vpu5_session_buffer_size_minimum(pkt, 32u, sid, VAYU_HFI_VPU5_BUF_OUTPUT, 0x200000u);
	CHECK(sz == 28u && pkt[4] == 0x0020100cu && pkt[5] == 2u && pkt[6] == 0x200000u);
	CHECK(vayu_hfi_vpu5_session_buffer_size_minimum(pkt, 32u, sid, 2u, 0u) == 0u);

	/* SET_BUFFERS internal only (36 bytes = 9 words); INPUT/OUTPUT rejected! */
	sz = vayu_hfi_vpu5_session_set_internal_buffer(pkt, 32u, sid,
	    VAYU_HFI_VPU5_BUF_INTERNAL_SCRATCH, 0x100000u, 0x26000000u);
	CHECK(sz == 36u && pkt[0] == 36u && pkt[1] == 0x00011002u && pkt[2] == sid);
	CHECK(pkt[3] == 6u && pkt[4] == 0x100000u && pkt[5] == 0u && pkt[6] == 0x100000u);
	CHECK(pkt[7] == 1u && pkt[8] == 0x26000000u);
	CHECK(vayu_hfi_vpu5_session_set_internal_buffer(pkt, 32u, sid,
	    VAYU_HFI_VPU5_BUF_INPUT, 0x100000u, 0x26000000u) == 0u);
	CHECK(vayu_hfi_vpu5_session_set_internal_buffer(pkt, 32u, sid,
	    VAYU_HFI_VPU5_BUF_OUTPUT, 0x100000u, 0x26000000u) == 0u);

	/* ETB uncompressed (64 bytes, 16 words) */
	sz = vayu_hfi_vpu5_session_etb_uncompressed(pkt, 32u, sid,
	    0x0000000100008235ull, 0x20u, 1417216u, 1417216u, 0u, 7u, 0x25b00000u);
	CHECK(sz == 64u && pkt[0] == 64u && pkt[1] == 0x00211004u && pkt[2] == sid);
	CHECK(pkt[3] == 0u && pkt[4] == 1u && pkt[5] == 0x8235u && pkt[6] == 0x20u);
	CHECK(pkt[9] == 1417216u && pkt[10] == 1417216u && pkt[11] == 0u);
	CHECK(pkt[12] == 7u && pkt[13] == 0x25b00000u && pkt[14] == 0u && pkt[15] == 0u);
	/* Bounds check: filled_len > alloc_len rejected */
	CHECK(vayu_hfi_vpu5_session_etb_uncompressed(pkt, 32u, sid, 0u, 0u, 100u, 101u, 0u, 0u, 0x25b00000u) == 0u);

	/* ETB compressed (60 bytes, 15 words — fixes 56B missing extra_data_buffer bug!) */
	sz = vayu_hfi_vpu5_session_etb_compressed(pkt, 32u, sid,
	    0x0000000200000003ull, 0x1u, 16u, 4096u, 512u, 9u, 0x25c00000u);
	CHECK(sz == 60u && pkt[0] == 60u && pkt[1] == 0x00211004u && pkt[2] == sid);
	CHECK(pkt[3] == 2u && pkt[4] == 3u && pkt[5] == 1u);
	CHECK(pkt[8] == 16u && pkt[9] == 4096u && pkt[10] == 512u);
	CHECK(pkt[11] == 9u && pkt[12] == 0x25c00000u && pkt[13] == 0u && pkt[14] == 0u);
	CHECK(vayu_hfi_vpu5_session_etb_compressed(pkt, 14u, sid, 0u, 0u, 0u, 4096u, 100u, 0u, 0x25c00000u) == 0u);

	/* FTB (44 bytes, 11 words) */
	sz = vayu_hfi_vpu5_session_ftb(pkt, 32u, sid, 0u, 0x25d00000u, 0x100000u, 3u);
	CHECK(sz == 44u && pkt[0] == 44u && pkt[1] == 0x00211005u && pkt[2] == sid);
	CHECK(pkt[3] == 0u && pkt[4] == 0u && pkt[5] == 0x100000u && pkt[7] == 3u && pkt[8] == 0x25d00000u);
}

static void
test_buf_requirements_parser(void)
{
	/* 3 records: INPUT, OUTPUT, INTERNAL_SCRATCH (count_min=2, count_actual=0 edge case!) */
	const uint32_t words[24] = {
		/* [0] INPUT */
		VAYU_HFI_VPU5_BUF_INPUT, 1417216u, 1417216u, 4u, 4u, 4u, 1u, 4096u,
		/* [1] OUTPUT */
		VAYU_HFI_VPU5_BUF_OUTPUT, 1048576u, 1048576u, 4u, 4u, 4u, 1u, 4096u,
		/* [2] INTERNAL_SCRATCH with count_min=2, count_actual=0 (old driver skipped this!) */
		VAYU_HFI_VPU5_BUF_INTERNAL_SCRATCH, 2097152u, 2097152u, 2u, 2u, 0u, 1u, 4096u,
	};
	struct vayu_hfi_vpu5_buf_req r;
	uint32_t mh = 0u;

	CHECK(vayu_hfi_vpu5_parse_buf_req(words, 24u, 0u, &r));
	CHECK(r.type == VAYU_HFI_VPU5_BUF_INPUT && r.size == 1417216u && r.count_min == 4u && r.count_min_host == 4u);
	CHECK(vayu_hfi_vpu5_port_buf_count(&r, 2u, 8u, &mh) == 4u && mh == 4u);

	CHECK(vayu_hfi_vpu5_parse_buf_req(words, 24u, 2u, &r));
	CHECK(r.type == VAYU_HFI_VPU5_BUF_INTERNAL_SCRATCH && r.count_min == 2u && r.count_actual == 0u);
	CHECK(vayu_hfi_vpu5_internal_buf_count(&r, 8u) == 2u);

	/* Edge case: size > 0, both min & actual == 0 -> allocates 1 */
	r.count_min = 0u;
	r.count_actual = 0u;
	CHECK(vayu_hfi_vpu5_internal_buf_count(&r, 8u) == 1u);

	/* Edge case: size == 0 -> allocates 0 */
	r.size = 0u;
	CHECK(vayu_hfi_vpu5_internal_buf_count(&r, 8u) == 0u);

	/* Out-of-bounds index rejected */
	CHECK(!vayu_hfi_vpu5_parse_buf_req(words, 24u, 3u, &r));
	CHECK(!vayu_hfi_vpu5_parse_buf_req(words, 23u, 2u, &r));
}

static void
test_nv12_geometry_and_repack(void)
{
	struct vayu_venus_vpu5_nv12_geom g;

	/* 1280x720: 720 -> 736 (32-aligned!), uv_scanlines=368 */
	CHECK(vayu_venus_vpu5_nv12_geometry(1280u, 720u, &g));
	CHECK(g.y_stride == 1280u && g.y_scanlines == 736u);
	CHECK(g.uv_stride == 1280u && g.uv_scanlines == 368u);
	CHECK(g.uv_offset == 1280u * 736u);
	CHECK(g.total_bytes == ((1280u * 736u + 1280u * 368u + 4096u + 4095u) & ~4095u));
	CHECK(!vayu_venus_vpu5_nv12_is_direct(1280u, 1280u, 720u, &g));
	CHECK(vayu_venus_vpu5_nv12_is_direct(1280u, 1280u, 736u, &g));

	/* 540x1200 portrait: 540 -> 640 (128-aligned!), 1200 -> 1216 (32-aligned!) */
	CHECK(vayu_venus_vpu5_nv12_geometry(540u, 1200u, &g));
	CHECK(g.y_stride == 640u && g.y_scanlines == 1216u);
	CHECK(g.uv_stride == 640u && g.uv_scanlines == 608u);
	CHECK(g.uv_offset == 640u * 1216u);
	CHECK((g.total_bytes & 4095u) == 0u);

	/* 1920x1080: 1080 -> 1088 */
	CHECK(vayu_venus_vpu5_nv12_geometry(1920u, 1080u, &g));
	CHECK(g.y_stride == 1920u && g.y_scanlines == 1088u && g.uv_scanlines == 544u);

	/* 1080x2400 portrait: 1080 -> 1152, 2400 -> 2400 */
	CHECK(vayu_venus_vpu5_nv12_geometry(1080u, 2400u, &g));
	CHECK(g.y_stride == 1152u && g.y_scanlines == 2400u && g.uv_scanlines == 1200u);

	/* Invalid dimensions rejected */
	CHECK(!vayu_venus_vpu5_nv12_geometry(127u, 128u, &g));
	CHECK(!vayu_venus_vpu5_nv12_geometry(128u, 127u, &g));
	CHECK(!vayu_venus_vpu5_nv12_geometry(0u, 720u, &g));

	/* Repack 540x1200 packed NV12 -> 640x1216 Venus aligned layout and verify every region */
	CHECK(vayu_venus_vpu5_nv12_geometry(540u, 1200u, &g));
	{
		uint32_t src_sz = 540u * 1200u * 3u / 2u;
		uint8_t *src = (uint8_t *)malloc(src_sz);
		uint8_t *dst = (uint8_t *)malloc(g.total_bytes);
		CHECK(src != NULL && dst != NULL);
		if (src != NULL && dst != NULL) {
			for (uint32_t r = 0u; r < 1200u; r++) {
				for (uint32_t c = 0u; c < 540u; c++) {
					src[r * 540u + c] = (uint8_t)((r + c) & 0xffu);
				}
			}
			for (uint32_t r = 0u; r < 600u; r++) {
				for (uint32_t c = 0u; c < 540u; c++) {
					src[540u * 1200u + r * 540u + c] = (uint8_t)(0x40u + ((r ^ c) & 0x3fu));
				}
			}
			memset(dst, 0xee, g.total_bytes);
			CHECK(vayu_venus_vpu5_repack_nv12(dst, g.total_bytes, src, src_sz,
			    540u, 540u, 1200u, &g));
			/* Check Y pixels & right-edge replication & bottom scanline padding */
			CHECK(dst[0] == src[0]);
			CHECK(dst[539] == src[539]);
			CHECK(dst[540] == src[539]);
			CHECK(dst[639] == src[539]);
			CHECK(dst[1199u * g.y_stride + 539u] == src[1199u * 540u + 539u]);
			CHECK(dst[1200u * g.y_stride + 0u] == 16u);
			CHECK(dst[1215u * g.y_stride + 639u] == 16u);
			/* Check UV plane at exact uv_offset */
			CHECK(dst[g.uv_offset + 0u] == src[540u * 1200u + 0u]);
			CHECK(dst[g.uv_offset + 539u] == src[540u * 1200u + 539u]);
			CHECK(dst[g.uv_offset + 540u] == 128u);
			CHECK(dst[g.uv_offset + 600u * g.uv_stride] == 128u);
			CHECK(dst[g.total_bytes - 1u] == 0u);
			/* Short dst / short src rejected */
			CHECK(!vayu_venus_vpu5_repack_nv12(dst, g.total_bytes - 1u, src, src_sz,
			    540u, 540u, 1200u, &g));
			CHECK(!vayu_venus_vpu5_repack_nv12(dst, g.total_bytes, src, src_sz - 1u,
			    540u, 540u, 1200u, &g));
			/* Gradient fill */
			CHECK(vayu_venus_vpu5_fill_gradient_nv12(dst, g.total_bytes, 3u, &g));
			CHECK(dst[1200u * g.y_stride] == 16u);
			CHECK(dst[g.uv_offset] == (uint8_t)(128u + 3u));
			CHECK(dst[g.total_bytes - 1u] == 0u);
		}
		free(src);
		free(dst);
	}
}

static void
test_fsm_roundtrip_and_fault_isolation(void)
{
	struct vayu_venus_vpu5_m2_fsm fsm;

	/* 1. Full happy-path HEVC 1280x720 + multi-frame FTB/ETB/FBD + clean close + reuse for H.264 */
	vayu_venus_m2_fsm_init(&fsm);
	CHECK(fsm.core_ready && fsm.state == VAYU_M2_STATE_IDLE);
	CHECK(vayu_venus_m2_fsm_send_init(&fsm, 0x5e551001u, VAYU_HFI_VPU5_DOMAIN_ENC, VAYU_HFI_VPU5_CODEC_HEVC));
	CHECK(vayu_venus_m2_fsm_on_init_done(&fsm, 0x5e551001u, VAYU_HFI_VPU5_ERR_NONE));
	CHECK(vayu_venus_m2_fsm_set_prop(&fsm, VAYU_HFI_VPU5_PROP_PARAM_FRAME_SIZE));
	CHECK(vayu_venus_m2_fsm_set_prop(&fsm, VAYU_HFI_VPU5_PROP_PARAM_UNCOMP_FMT_SELECT));
	CHECK(vayu_venus_m2_fsm_set_prop(&fsm, VAYU_HFI_VPU5_PROP_CONFIG_FRAME_RATE));
	CHECK(vayu_venus_m2_fsm_set_prop(&fsm, VAYU_HFI_VPU5_PROP_PARAM_PROFILE_LEVEL_CURRENT));
	CHECK(vayu_venus_m2_fsm_set_prop(&fsm, VAYU_HFI_VPU5_PROP_PARAM_VENC_RATE_CONTROL));
	CHECK(vayu_venus_m2_fsm_set_prop(&fsm, VAYU_HFI_VPU5_PROP_CONFIG_VENC_TARGET_BITRATE));
	CHECK(vayu_venus_m2_fsm_set_prop(&fsm, VAYU_HFI_VPU5_PROP_CONFIG_VENC_SYNC_SEQ_HDR));
	CHECK(vayu_venus_m2_fsm_set_prop(&fsm, VAYU_HFI_VPU5_PROP_PARAM_WORK_ROUTE));
	CHECK(vayu_venus_m2_fsm_set_prop(&fsm, VAYU_HFI_VPU5_PROP_PARAM_WORK_MODE));
	CHECK(vayu_venus_m2_fsm_on_bufreqs(&fsm));
	CHECK(vayu_venus_m2_fsm_bind_buffers(&fsm, 4u, 4u, 2u, false));
	CHECK(vayu_venus_m2_fsm_load_and_start(&fsm, 0u, 0u));
	CHECK(fsm.state == VAYU_M2_STATE_STARTED);

	/* Prime all 4 FTBs, then encode 10 frames (requeuing 1 FTB per FBD). */
	for (uint32_t i = 0u; i < 4u; i++) {
		CHECK(vayu_venus_m2_fsm_queue_ftb(&fsm));
	}
	CHECK(!vayu_venus_m2_fsm_queue_ftb(&fsm)); /* 5th FTB rejected (pool full) */
	for (uint32_t fr = 0u; fr < 10u; fr++) {
		if (fr > 0u) {
			CHECK(vayu_venus_m2_fsm_queue_ftb(&fsm));
		}
		CHECK(vayu_venus_m2_fsm_queue_etb(&fsm));
		CHECK(vayu_venus_m2_fsm_on_fbd(&fsm, 0u, 18432u));
	}
	CHECK(fsm.frames_done == 10u && fsm.core_ready);
	vayu_venus_m2_fsm_close(&fsm);
	CHECK(fsm.state == VAYU_M2_STATE_IDLE && fsm.core_ready);

	/* 2. Inject i27-f45 Bug #1 (MAX_BITRATE 0x02006007): session aborts, core STAYS READY! */
	CHECK(vayu_venus_m2_fsm_send_init(&fsm, 0x5e551002u, VAYU_HFI_VPU5_DOMAIN_ENC, VAYU_HFI_VPU5_CODEC_H264));
	CHECK(vayu_venus_m2_fsm_on_init_done(&fsm, 0x5e551002u, 0u));
	CHECK(!vayu_venus_m2_fsm_set_prop(&fsm, VAYU_HFI_VPU5_PROP_CONFIG_VENC_MAX_BITRATE_DEAD));
	CHECK(fsm.state == VAYU_M2_STATE_ERROR_SESSION);
	CHECK(fsm.diag.sess_error && !fsm.diag.sys_fatal);
	CHECK(fsm.diag.error_type == VAYU_HFI_VPU5_ERR_SESS_UNSUPPORTED_PROP);
	CHECK(!vayu_hfi_vpu5_should_fault_core(&fsm.diag, false));
	CHECK(vayu_hfi_vpu5_should_fault_core(&fsm.diag, true)); /* SMMU fault DOES fault core */
	vayu_venus_m2_fsm_close(&fsm);
	CHECK(fsm.state == VAYU_M2_STATE_IDLE && fsm.core_ready);

	/* 3. Inject i27-f45 Bug #3 (static SET_BUFFERS on INPUT): rejected, core STAYS READY! */
	CHECK(vayu_venus_m2_fsm_send_init(&fsm, 0x5e551003u, VAYU_HFI_VPU5_DOMAIN_ENC, VAYU_HFI_VPU5_CODEC_H264));
	CHECK(vayu_venus_m2_fsm_on_init_done(&fsm, 0x5e551003u, 0u));
	CHECK(vayu_venus_m2_fsm_set_prop(&fsm, VAYU_HFI_VPU5_PROP_PARAM_FRAME_SIZE));
	CHECK(vayu_venus_m2_fsm_on_bufreqs(&fsm));
	CHECK(!vayu_venus_m2_fsm_bind_buffers(&fsm, 4u, 4u, 2u, true));
	CHECK(fsm.diag.error_type == VAYU_HFI_VPU5_ERR_SESS_UNSUPPORT_BUFTYPE);
	CHECK(!vayu_hfi_vpu5_should_fault_core(&fsm.diag, false));
	vayu_venus_m2_fsm_close(&fsm);
	CHECK(fsm.state == VAYU_M2_STATE_IDLE && fsm.core_ready);

	/* 4. Non-fatal scale warnings (0x1012/0x1013) ignored per vayu-r-oss hfi_response_handler.c */
	CHECK(vayu_venus_m2_fsm_send_init(&fsm, 0x5e551004u, VAYU_HFI_VPU5_DOMAIN_ENC, VAYU_HFI_VPU5_CODEC_HEVC));
	CHECK(vayu_venus_m2_fsm_on_init_done(&fsm, 0x5e551004u, 0u));
	CHECK(!vayu_venus_m2_fsm_on_event(&fsm, VAYU_HFI_VPU5_EVENT_SESSION_ERROR,
	    VAYU_HFI_VPU5_ERR_SESS_INVALID_SCALE, 0u));
	CHECK(fsm.state == VAYU_M2_STATE_OPEN && fsm.core_ready);

	/* 5. True HFI_EVENT_SYS_ERROR (1): DOES latch core_ready = false & ERROR_SYS! */
	CHECK(vayu_venus_m2_fsm_on_event(&fsm, VAYU_HFI_VPU5_EVENT_SYS_ERROR,
	    VAYU_HFI_VPU5_ERR_SYS_FATAL, 0xdeadbeefu));
	CHECK(fsm.state == VAYU_M2_STATE_ERROR_SYS && !fsm.core_ready);
	CHECK(vayu_hfi_vpu5_should_fault_core(&fsm.diag, false));
	vayu_venus_m2_fsm_close(&fsm);
	CHECK(fsm.state == VAYU_M2_STATE_ERROR_SYS && !fsm.core_ready);
	CHECK(!vayu_venus_m2_fsm_send_init(&fsm, 0x5e551005u, VAYU_HFI_VPU5_DOMAIN_ENC, VAYU_HFI_VPU5_CODEC_HEVC));
}

int
main(void)
{
	test_constants_and_guards();
	test_packet_builders();
	test_buf_requirements_parser();
	test_nv12_geometry_and_repack();
	test_fsm_roundtrip_and_fault_isolation();

	printf("test_f46_08: PASS=%u FAIL=%u\n", g_pass, g_fail);
	return g_fail == 0u ? 0 : 1;
}
