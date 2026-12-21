/*
 * test_p7w4_10_prewarm.c — Host C11 ASan/UBSan Verification Suite for P7W4-10
 * (Meizu PRO 7 Panfrost Midgard v5 SpringBoard & Video Shader Pre-Warmer +
 * Staged Boot Presets).
 *
 * Validates:
 *   1. All 8 embedded GLSL ES 1.00 VS/FS archetypes (metadata, syntax, varying
 *      matching, texture fetch contracts, and Midgard v5 zero-derivative rules).
 *   2. Negative Midgard v5 hazard rejection (dFdx/dFdy/fwidth/OES_std_deriv,
 *      missing precision, missing outputs, unbalanced braces/parens/brackets,
 *      GLSL 300/layout, half4/float16_t, while loops, varying mismatch, comments).
 *   3. Timing/budget evaluator (PASS/WARN/FAIL, blank-frame rejection, GPU_ID
 *      0x0880 enforcement, slowest-shader tracking).
 *   4. RFC 8259 JSON escaping, truncation safety, full JSON & text report output.
 *   5. Live `pro7_springboard_vcodec_presets.json` 6-stage catalog invariants
 *      (`vayu_ruca_scoped=2`, `meizu_clks_fix=1`, `meizu_mali_sync=1`,
 *      `rwm_async=0`, `rwm_finish=1`, `pro7_a53_fast_blur=1`, `meizu_a53_tune=1`,
 *      `meizu_cam=0`, `meizu_ccci=0`, strict 1->6 progression).
 *   6. Optional end-to-end execution check of `pro7_panfrost_sb_prewarm --dry-run --json`
 *      when binary path is provided in argv[2].
 */

#define _POSIX_C_SOURCE 200809L

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

#include "pro7_panfrost_prewarm_logic.h"

static uint32_t g_checks = 0U;
static uint32_t g_fails  = 0U;

#define CHECK(cond, msg)                                                      \
	do {                                                                  \
		g_checks++;                                                   \
		if (!(cond)) {                                                \
			g_fails++;                                            \
			(void)fprintf(stderr, "FAIL [%u] line %d: %s\n",      \
			              g_checks, __LINE__, (msg));             \
		}                                                             \
	} while (0)

/* =========================================================================
 * 1. Validate All 8 Embedded GLSL ES 1.00 Archetypes & Midgard v5 Tuning
 * ========================================================================= */

static void
test_shader_corpus(void)
{
	uint32_t i, j;
	uint32_t video_count = 0U;
	uint32_t blur_count = 0U;

	CHECK(PRO7_PREWARM_SHADER_COUNT == 8U, "corpus must contain exactly 8 archetypes");
	CHECK(pro7_prewarm_get_shader(8U) == NULL, "out-of-bounds shader lookup returns NULL");
	CHECK(pro7_prewarm_find_shader(NULL) == NULL, "NULL key lookup returns NULL");
	CHECK(pro7_prewarm_find_shader("nonexistent") == NULL, "unknown key returns NULL");

	for (i = 0U; i < PRO7_PREWARM_SHADER_COUNT; i++) {
		const pro7_shader_archetype_t *a = pro7_prewarm_get_shader(i);
		pro7_glsl_pair_audit_t audit;

		CHECK(a != NULL, "archetype pointer non-NULL");
		if (a == NULL) {
			continue;
		}
		CHECK(a->id == i, "archetype id matches index");
		CHECK(a->key != NULL && a->key[0] != '\0', "archetype key non-empty");
		CHECK(a->name != NULL && a->name[0] != '\0', "archetype name non-empty");
		CHECK(a->category != NULL && a->category[0] != '\0', "archetype category non-empty");
		CHECK(a->midgard_note != NULL && a->midgard_note[0] != '\0', "midgard note non-empty");
		CHECK(pro7_prewarm_find_shader(a->key) == a, "find_shader resolves exact archetype");
		CHECK(a->budget_pass_ms > 0U && a->budget_pass_ms < a->budget_warn_ms &&
		      a->budget_warn_ms < a->budget_fail_ms, "budgets strictly increasing");
		CHECK(a->min_nonzero_pixels > 0U && a->min_nonzero_pixels <= PRO7_PREWARM_FB_PIXELS,
		      "min_nonzero_pixels in (0, 4096]");

		/* Unique keys */
		for (j = i + 1U; j < PRO7_PREWARM_SHADER_COUNT; j++) {
			CHECK(!pro7_pw_streq(a->key, PRO7_PREWARM_SHADERS[j].key),
			      "archetype keys are unique");
		}

		/* Full VS+FS GLSL ES 1.00 + Midgard v5 safety validation */
		pro7_glsl_validate_pair(a->vertex_src, a->fragment_src, &audit);
		CHECK(audit.valid, "embedded shader pair passes GLSL ES 1.00 & Midgard v5 audit");
		CHECK(audit.combined_error_mask == PRO7_GLSL_OK, "zero combined GLSL error flags");
		CHECK(audit.vs.valid && audit.vs.has_main && audit.vs.has_stage_output,
		      "VS has main() and gl_Position");
		CHECK(audit.fs.valid && audit.fs.has_main && audit.fs.has_stage_output &&
		      audit.fs.has_precision_float,
		      "FS has precision float, main(), and gl_FragColor");
		CHECK(audit.fs.uniform_count >= 1U, "FS declares at least 1 uniform");

		if (a->texture_units == 0U) {
			CHECK(audit.fs.tex_fetch_count == 0U, "zero-texture shader does 0 texture2D fetches");
		} else {
			CHECK(audit.fs.tex_fetch_count >= a->texture_units,
			      "textured shader fetches at least texture_units times");
		}
		if (a->is_video_archetype) {
			video_count++;
		}
		if (a->matches_a53_fast_blur) {
			blur_count++;
		}
	}

	CHECK(video_count == 1U, "exactly 1 NV12 video compositor archetype");
	CHECK(blur_count == 1U, "exactly 1 CABackdropLayer fast-blur archetype");

	/* Archetype-specific domain contract checks */
	{
		pro7_glsl_stage_audit_t blur_fs;
		pro7_glsl_validate_source(PRO7_PREWARM_SHADERS[PRO7_SHADER_BLUR_QRES_SEP].fragment_src,
		                          PRO7_STAGE_FRAGMENT, &blur_fs);
		CHECK(blur_fs.tex_fetch_count == 5U, "separable blur uses 5 bilinear taps (9-tap Gaussian)");
		CHECK(strstr(PRO7_PREWARM_SHADERS[PRO7_SHADER_BLUR_QRES_SEP].fragment_src, "u_blur_params") != NULL,
		      "blur exposes u_blur_params");
	}
	{
		const char *nv12 = PRO7_PREWARM_SHADERS[PRO7_SHADER_VIDEO_NV12_420F].fragment_src;
		CHECK(strstr(nv12, "u_tex_y") != NULL && strstr(nv12, "u_tex_uv") != NULL,
		      "NV12 shader binds bi-planar u_tex_y + u_tex_uv");
		CHECK(strstr(nv12, "u_yuv_matrix") != NULL && strstr(nv12, "u_yuv_offset") != NULL,
		      "NV12 shader supports BT.601/BT.709 matrix + range offset");
	}
	{
		const char *sdf = PRO7_PREWARM_SHADERS[PRO7_SHADER_ROUNDED_RECT_SDF].fragment_src;
		CHECK(strstr(sdf, "smoothstep") != NULL, "SDF uses analytical smoothstep AA");
		CHECK(strstr(sdf, "fwidth") == NULL && strstr(sdf, "dFdx") == NULL && strstr(sdf, "dFdy") == NULL,
		      "SDF contains zero derivative intrinsics");
	}
	{
		const char *pd = PRO7_PREWARM_SHADERS[PRO7_SHADER_PORTER_DUFF_PREM].fragment_src;
		CHECK(strstr(pd, "u_tex_src") != NULL && strstr(pd, "u_tex_dst") != NULL &&
		      strstr(pd, "u_pd_factors") != NULL,
		      "Porter-Duff binds src, dst, and parameterized factors");
	}
	{
		const char *cm = PRO7_PREWARM_SHADERS[PRO7_SHADER_COLOR_MATRIX_TINT].fragment_src;
		CHECK(strstr(cm, "u_color_matrix") != NULL && strstr(cm, "u_tint_color") != NULL &&
		      strstr(cm, "u_dim_factor") != NULL,
		      "Color-matrix shader binds matrix, tint, and dimming factor");
	}
	{
		const char *gw = PRO7_PREWARM_SHADERS[PRO7_SHADER_GRADIENT_WALL].fragment_src;
		CHECK(PRO7_PREWARM_SHADERS[PRO7_SHADER_GRADIENT_WALL].texture_units == 0U,
		      "Gradient wallpaper is zero-texture");
		CHECK(strstr(gw, "u_stop_top") != NULL && strstr(gw, "u_stop_mid") != NULL &&
		      strstr(gw, "u_stop_bot") != NULL,
		      "Gradient wallpaper defines 3 color stops");
	}
}

/* =========================================================================
 * 2. Midgard v5 Hazard & GLSL Syntax Negative Tests
 * ========================================================================= */

static void
test_glsl_midgard_safety_rules(void)
{
	pro7_glsl_stage_audit_t st;
	pro7_glsl_pair_audit_t pr;

	/* NULL / empty */
	pro7_glsl_validate_source(NULL, PRO7_STAGE_FRAGMENT, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_NULL_OR_EMPTY) != 0U, "reject NULL shader");
	pro7_glsl_validate_source("", PRO7_STAGE_VERTEX, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_NULL_OR_EMPTY) != 0U, "reject empty shader");

	/* Midgard v5 FP16 derivatives hazard */
	pro7_glsl_validate_source(
		"precision mediump float;\n"
		"varying vec2 v_uv;\n"
		"void main() { float w = fwidth(v_uv.x); gl_FragColor = vec4(w); }\n",
		PRO7_STAGE_FRAGMENT, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_MIDGARD_DERIV_HAZ) != 0U,
	      "reject fwidth() Midgard v5 derivative hazard");

	pro7_glsl_validate_source(
		"precision mediump float;\n"
		"varying vec2 v_uv;\n"
		"void main() { gl_FragColor = vec4(dFdx(v_uv.x), dFdy(v_uv.y), 0.0, 1.0); }\n",
		PRO7_STAGE_FRAGMENT, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_MIDGARD_DERIV_HAZ) != 0U,
	      "reject dFdx/dFdy Midgard v5 derivative hazard");

	pro7_glsl_validate_source(
		"#extension GL_OES_standard_derivatives : enable\n"
		"precision highp float;\n"
		"void main() { gl_FragColor = vec4(1.0); }\n",
		PRO7_STAGE_FRAGMENT, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_MIDGARD_DERIV_HAZ) != 0U,
	      "reject GL_OES_standard_derivatives extension");

	/* Commented-out derivative tokens must NOT trigger false positives */
	pro7_glsl_validate_source(
		"// Do not use dFdx or fwidth on Midgard v5\n"
		"/* Avoid GL_OES_standard_derivatives and while (1) */\n"
		"precision highp float;\n"
		"void main() { gl_FragColor = vec4(1.0); }\n",
		PRO7_STAGE_FRAGMENT, &st);
	CHECK(st.valid && st.error_mask == PRO7_GLSL_OK,
	      "comments mentioning dFdx/fwidth/while do not cause false positives");

	/* Missing precision in FS */
	pro7_glsl_validate_source(
		"void main() { gl_FragColor = vec4(1.0); }\n",
		PRO7_STAGE_FRAGMENT, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_MISSING_PRECISION) != 0U,
	      "reject FS missing precision float");

	/* Missing gl_Position / gl_FragColor / main */
	pro7_glsl_validate_source("precision highp float; void main() { }\n", PRO7_STAGE_VERTEX, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_MISSING_OUTPUT) != 0U,
	      "reject VS missing gl_Position");
	pro7_glsl_validate_source("precision highp float; void helper() { gl_FragColor = vec4(1.0); }\n",
	                          PRO7_STAGE_FRAGMENT, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_MISSING_MAIN) != 0U,
	      "reject shader missing void main()");

	/* Unbalanced delimiters */
	pro7_glsl_validate_source("precision highp float; void main() { gl_FragColor = vec4(1.0); \n",
	                          PRO7_STAGE_FRAGMENT, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_UNBALANCED_BRACES) != 0U,
	      "reject unbalanced braces");
	pro7_glsl_validate_source("precision highp float; void main() { gl_FragColor = vec4(1.0; }\n",
	                          PRO7_STAGE_FRAGMENT, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_UNBALANCED_PARENS) != 0U,
	      "reject unbalanced parens");
	pro7_glsl_validate_source("precision highp float; void main() { vec4 a[2; gl_FragColor = a[0]; }\n",
	                          PRO7_STAGE_FRAGMENT, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_UNBALANCED_BRACK) != 0U,
	      "reject unbalanced brackets");

	/* Non-GLES2 / GLSL 300 syntax */
	pro7_glsl_validate_source(
		"#version 300 es\n"
		"precision highp float;\n"
		"layout(location = 0) out vec4 fragColor;\n"
		"void main() { gl_FragColor = vec4(1.0); }\n",
		PRO7_STAGE_FRAGMENT, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_NON_GLES2_SYNTAX) != 0U,
	      "reject GLSL 300 es / layout()");

	/* Sub-dword FP16 hazard */
	pro7_glsl_validate_source(
		"precision highp float;\n"
		"void main() { half4 c = half4(1.0); gl_FragColor = vec4(c); }\n",
		PRO7_STAGE_FRAGMENT, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_FP16_SUBDWORD_HAZ) != 0U,
	      "reject half4 sub-dword hazard");

	/* Unbounded loop hazard */
	pro7_glsl_validate_source(
		"precision highp float;\n"
		"void main() { while (true) {} gl_FragColor = vec4(1.0); }\n",
		PRO7_STAGE_FRAGMENT, &st);
	CHECK(!st.valid && (st.error_mask & PRO7_GLSL_ERR_UNBOUNDED_LOOP) != 0U,
	      "reject while() unbounded loop hazard");

	/* VS/FS varying mismatch */
	pro7_glsl_validate_pair(
		PRO7_VS_POS_ONLY,
		PRO7_FS_TEXTURED_QUAD,
		&pr);
	CHECK(!pr.valid && (pr.combined_error_mask & PRO7_GLSL_ERR_VARYING_MISMATCH) != 0U,
	      "reject FS varying v_uv absent from VS");
}

/* =========================================================================
 * 3. Timing / Budget Evaluator & GPU_ID Enforcement Tests
 * ========================================================================= */

static void
fill_passing_report(pro7_prewarm_report_t *rep)
{
	uint32_t i;
	pro7_prewarm_report_init(rep, false);
	rep->mali.iokit_loaded = true;
	rep->mali.service_present = true;
	rep->mali.get_param_ok = true;
	rep->mali.gpu_id = 0x0880ULL;
	rep->mali.shader_present = 0x3ULL;
	rep->osmesa.loaded = true;
	rep->osmesa.context_created = true;
	rep->osmesa.has_rwa_finish = true;
	pro7_pw_copy_str(rep->osmesa.lib_path, sizeof(rep->osmesa.lib_path), "/redwood/lib/libOSMesa.8.dylib");
	pro7_pw_copy_str(rep->osmesa.gl_vendor, sizeof(rep->osmesa.gl_vendor), "Mesa");
	pro7_pw_copy_str(rep->osmesa.gl_renderer, sizeof(rep->osmesa.gl_renderer), "Mali-T880 (Panfrost)");
	pro7_pw_copy_str(rep->osmesa.gl_version, sizeof(rep->osmesa.gl_version), "OpenGL ES 2.0 Mesa 25.0.7");

	for (i = 0U; i < PRO7_PREWARM_SHADER_COUNT; i++) {
		pro7_shader_run_result_t *r = &rep->shaders[i];
		r->executed = true;
		r->glsl_valid = true;
		r->compile_vs_ok = true;
		r->compile_fs_ok = true;
		r->link_ok = true;
		r->draw_ok = true;
		r->compile_vs_us = 2500ULL + i * 200ULL;
		r->compile_fs_us = 4000ULL + i * 500ULL;
		r->link_us = 1800ULL + i * 150ULL;
		r->draw_finish_us = 1200ULL + i * 100ULL;
		r->nonzero_pixels = 4096U;
		r->center_rgba[0] = 120U;
		r->center_rgba[1] = 180U;
		r->center_rgba[2] = 220U;
		r->center_rgba[3] = 255U;
	}
}

static void
test_timing_and_budgets(void)
{
	pro7_prewarm_report_t rep;

	/* Nominal all-pass */
	fill_passing_report(&rep);
	CHECK(pro7_prewarm_eval_report(&rep) == PRO7_VERDICT_PASS, "nominal 8-shader run is PASS");
	CHECK(rep.attempted_count == 8U && rep.pass_count == 8U &&
	      rep.warn_count == 0U && rep.fail_count == 0U && rep.skip_count == 0U,
	      "exact counts 8/8 PASS");
	CHECK(rep.mali.gpu_id_matches_0880, "GPU_ID 0x0880 recognized");
	CHECK(rep.slowest_shader_idx == 7U, "slowest shader index tracked accurately");

	/* Warn budget threshold */
	fill_passing_report(&rep);
	rep.shaders[3].compile_fs_us = 250000ULL; /* > 240 ms warn, < 650 ms fail */
	CHECK(pro7_prewarm_eval_report(&rep) == PRO7_VERDICT_WARN, "over warn budget yields WARN");
	CHECK(rep.shaders[3].verdict == PRO7_VERDICT_WARN && rep.warn_count == 1U, "shader 3 WARN");
	CHECK(rep.slowest_shader_idx == 3U, "slowest shader updated to 3");

	/* Fail budget threshold */
	fill_passing_report(&rep);
	rep.shaders[0].compile_fs_us = 450000ULL; /* > 400 ms fail */
	CHECK(pro7_prewarm_eval_report(&rep) == PRO7_VERDICT_FAIL, "over fail budget yields FAIL");
	CHECK(rep.shaders[0].verdict == PRO7_VERDICT_FAIL && rep.fail_count == 1U, "shader 0 FAIL");

	/* Blank framebuffer rejection */
	fill_passing_report(&rep);
	rep.shaders[4].nonzero_pixels = 0U;
	CHECK(pro7_prewarm_eval_report(&rep) == PRO7_VERDICT_FAIL, "blank NV12 output yields FAIL");
	CHECK(rep.shaders[4].verdict == PRO7_VERDICT_FAIL, "shader 4 marked FAIL on 0 pixels");

	/* Link failure */
	fill_passing_report(&rep);
	rep.shaders[2].link_ok = false;
	CHECK(pro7_prewarm_eval_report(&rep) == PRO7_VERDICT_FAIL, "link failure yields FAIL");

	/* Wrong Mali GPU_ID when RedwoodMali IS present */
	fill_passing_report(&rep);
	rep.mali.gpu_id = 0x0860ULL;
	CHECK(pro7_prewarm_eval_report(&rep) == PRO7_VERDICT_FAIL, "wrong GPU_ID 0x0860 fails check");
	CHECK(!rep.mali.gpu_id_matches_0880, "gpu_id_matches_0880 is false for 0x0860");

	/* Softpipe (RedwoodMali absent) still PASSES when all 8 shaders succeed */
	fill_passing_report(&rep);
	rep.mali.service_present = false;
	rep.mali.get_param_ok = false;
	rep.mali.gpu_id = 0ULL;
	CHECK(pro7_prewarm_eval_report(&rep) == PRO7_VERDICT_PASS, "softpipe without RedwoodMali still PASS");

	/* Pixel counter helper */
	{
		uint8_t px[16] = {
			0, 0, 0, 0,
			1, 0, 0, 0,
			0, 0, 0, 255,
			0, 0, 0, 0
		};
		CHECK(pro7_count_nonzero_rgba(px, 4U) == 2U, "pro7_count_nonzero_rgba counts 2 non-zero pixels");
		CHECK(pro7_count_nonzero_rgba(NULL, 4U) == 0U, "pro7_count_nonzero_rgba handles NULL");
	}
}

/* =========================================================================
 * 4. JSON Escaping & Report Formatter Tests
 * ========================================================================= */

static void
test_json_and_text_formatting(void)
{
	pro7_prewarm_report_t rep;
	char buf[32768];
	char small_buf[32];
	size_t out_len = 0U;
	pro7_sbuf_t sb;

	/* Escaper test */
	pro7_sb_init(&sb, buf, sizeof(buf));
	pro7_sb_put_json_escaped(&sb, "a\"b\\c\nd\te\x01");
	CHECK(!sb.truncated, "escape fits buffer");
	CHECK(strcmp(buf, "\"a\\\"b\\\\c\\nd\\te\\u0001\"") == 0,
	      "RFC 8259 JSON escaping handles quotes, slashes, newlines, tabs, control chars");

	/* Full JSON report */
	fill_passing_report(&rep);
	(void)pro7_prewarm_eval_report(&rep);
	CHECK(pro7_prewarm_format_json(&rep, buf, sizeof(buf), &out_len), "full JSON report fits");
	CHECK(out_len > 1500U && buf[0] == '{' && buf[out_len - 2U] == '}',
	      "JSON starts with '{' and ends with '}'");
	CHECK(strstr(buf, "\"schema_version\": \"p7w4_10.panfrost_prewarm.v1\"") != NULL,
	      "JSON contains schema_version");
	CHECK(strstr(buf, "\"gpu_id_hex\": \"0x0880\"") != NULL, "JSON contains 0x0880");
	CHECK(strstr(buf, "\"ca_separable_blur_qres\"") != NULL, "JSON contains blur shader");
	CHECK(strstr(buf, "\"video_nv12_420f_bt601_709\"") != NULL, "JSON contains NV12 video shader");
	CHECK(strstr(buf, "\"overall\": \"PASS\"") != NULL, "JSON reports PASS");

	/* Truncation safety under ASan */
	CHECK(!pro7_prewarm_format_json(&rep, small_buf, sizeof(small_buf), &out_len),
	      "tiny buffer cleanly reports truncation without OOB write");
	CHECK(out_len == sizeof(small_buf) - 1U && small_buf[sizeof(small_buf) - 1U] == '\0',
	      "truncated buffer stays NUL-terminated");

	/* Human text report */
	CHECK(pro7_prewarm_format_text(&rep, buf, sizeof(buf), &out_len), "text report fits");
	CHECK(strstr(buf, "OVERALL=PASS") != NULL, "text report contains OVERALL=PASS");
	CHECK(strstr(buf, "GPU_ID=0x0880") != NULL, "text report contains GPU_ID=0x0880");
}

/* =========================================================================
 * 5. Staged Boot-Arg Preset JSON Invariants Verification
 * ========================================================================= */

static bool
extract_json_string_after(const char *haystack, const char *key, char *out, size_t out_cap)
{
	const char *p = strstr(haystack, key);
	const char *q;
	size_t n = 0U;
	if (p == NULL) {
		return false;
	}
	p += strlen(key);
	while (*p == ' ' || *p == ':' || *p == '\t') {
		p++;
	}
	if (*p != '"') {
		return false;
	}
	p++;
	q = p;
	while (*q != '\0' && *q != '"') {
		if (*q == '\\' && q[1] != '\0') {
			q += 2;
		} else {
			q++;
		}
	}
	if (*q != '"') {
		return false;
	}
	while (p < q && n + 1U < out_cap) {
		out[n++] = *p++;
	}
	out[n] = '\0';
	return true;
}

static void
test_presets_json_invariants(const char *json_path)
{
	static const char *STAGE_IDS[6] = {
		"stage1_hello",
		"stage2_usb_emmc",
		"stage3_sb_softpipe",
		"stage4_sb_panfrost_mali",
		"stage5_sb_vcodec_hw",
		"stage6_full_daily_pro7"
	};
	FILE *fp;
	long sz;
	char *data;
	size_t nread;
	uint32_t s;
	const char *prev_pos = NULL;

	/* Negative validator tests */
	CHECK(!pro7_preset_validate_stage_bootargs(3U, "meizu_emmc_ro=1 meizu_clks_fix=1 vayu_ruca_scoped=1 meizu_a53_tune=1 pro7_a53_fast_blur=1"),
	      "reject vayu_ruca_scoped=1 (must be 2)");
	CHECK(!pro7_preset_validate_stage_bootargs(4U, "meizu_emmc_ro=1 meizu_clks_fix=1 vayu_ruca_scoped=2 meizu_a53_tune=1 pro7_a53_fast_blur=1 meizu_mali=1 meizu_mali_sync=1 rwm_async=1 rwm_finish=1"),
	      "reject rwm_async=1 in Stage 4");
	CHECK(!pro7_preset_validate_stage_bootargs(4U, "meizu_emmc_ro=1 meizu_clks_fix=1 vayu_ruca_scoped=2 meizu_a53_tune=1 pro7_a53_fast_blur=1 meizu_mali=1 meizu_mali_sync=0 rwm_async=0 rwm_finish=1"),
	      "reject meizu_mali_sync=0 in Stage 4");
	CHECK(!pro7_preset_validate_stage_bootargs(6U, "meizu_emmc_ro=1 meizu_clks_fix=1 vayu_ruca_scoped=2 meizu_a53_tune=1 pro7_a53_fast_blur=1 meizu_mali=1 meizu_mali_sync=1 rwm_async=0 rwm_finish=1 meizu_vcodec=1 meizu_cam=1"),
	      "reject meizu_cam=1 in shared preset");

	fp = fopen(json_path, "rb");
	CHECK(fp != NULL, "open pro7_springboard_vcodec_presets.json");
	if (fp == NULL) {
		return;
	}
	CHECK(fseek(fp, 0, SEEK_END) == 0, "seek end of presets JSON");
	sz = ftell(fp);
	CHECK(sz > 1000L && sz < 262144L, "presets JSON size reasonable");
	rewind(fp);
	data = (char *)malloc((size_t)sz + 1U);
	CHECK(data != NULL, "allocate buffer for presets JSON");
	if (data == NULL) {
		(void)fclose(fp);
		return;
	}
	nread = fread(data, 1U, (size_t)sz, fp);
	(void)fclose(fp);
	data[nread] = '\0';
	CHECK(nread == (size_t)sz, "read full presets JSON");

	CHECK(strstr(data, "\"schema_version\": \"p7w4_10.pro7_staged_presets.v1\"") != NULL,
	      "presets JSON has expected schema_version");
	CHECK(strstr(data, "\"gpu_id\": \"0x0880\"") != NULL,
	      "presets JSON specifies Mali-T880 0x0880");
	CHECK(strstr(data, "/redwood/bin/pro7_panfrost_sb_prewarm") != NULL,
	      "presets JSON integrates pro7_panfrost_sb_prewarm");

	/* Validate every stage 1..6 in strict ascending order */
	for (s = 0U; s < 6U; s++) {
		char id_needle[64];
		char cmdline[2048];
		const char *pos;
		(void)snprintf(id_needle, sizeof(id_needle), "\"id\": \"%s\"", STAGE_IDS[s]);
		pos = strstr(data, id_needle);
		CHECK(pos != NULL, "stage ID present in presets JSON");
		if (pos == NULL) {
			continue;
		}
		if (prev_pos != NULL) {
			CHECK(pos > prev_pos, "stages appear in strict 1->6 order");
		}
		prev_pos = pos;

		CHECK(extract_json_string_after(pos, "\"boot_args_cmdline\"", cmdline, sizeof(cmdline)),
		      "extract boot_args_cmdline for stage");
		CHECK(pro7_preset_validate_stage_bootargs(s + 1U, cmdline),
		      "stage boot_args_cmdline passes all mandatory PRO 7 invariants");

		if (s + 1U >= 3U) {
			CHECK(strstr(cmdline, "vayu_ruca_scoped=2") != NULL, "stage >=3 enforces vayu_ruca_scoped=2");
			CHECK(strstr(cmdline, "pro7_a53_fast_blur=1") != NULL, "stage >=3 enforces pro7_a53_fast_blur=1");
			CHECK(strstr(cmdline, "meizu_a53_tune=1") != NULL, "stage >=3 enforces meizu_a53_tune=1");
		}
		if (s + 1U >= 4U) {
			CHECK(strstr(cmdline, "meizu_mali_sync=1") != NULL, "stage >=4 enforces meizu_mali_sync=1");
			CHECK(strstr(cmdline, "rwm_async=0") != NULL, "stage >=4 enforces rwm_async=0");
			CHECK(strstr(cmdline, "rwm_finish=1") != NULL, "stage >=4 enforces rwm_finish=1");
		}
		if (s + 1U >= 5U) {
			CHECK(strstr(cmdline, "meizu_vcodec=1") != NULL &&
			      strstr(cmdline, "meizu_vdec=1") != NULL &&
			      strstr(cmdline, "meizu_venc=1") != NULL,
			      "stage >=5 enables VDEC/VENC HW video");
		}
		if (s + 1U == 6U) {
			CHECK(strstr(cmdline, "meizu_rear_amoled=1") != NULL, "stage 6 enables Rear AMOLED");
			CHECK(strstr(cmdline, "meizu_fb_vsync=1") != NULL, "stage 6 enables 60Hz VSYNC");
			CHECK(strstr(cmdline, "meizu_touch_boost=1") != NULL, "stage 6 enables touch boost");
		}
	}

	free(data);
}

/* =========================================================================
 * 6. End-to-End Dry-Run CLI Check (`pro7_panfrost_sb_prewarm --dry-run --json`)
 * ========================================================================= */

static void
test_cli_dry_run_binary(const char *bin_path)
{
	char cmd[512];
	char buf[32768];
	size_t total = 0U;
	size_t n;
	FILE *pp;
	int st;

	if (bin_path == NULL || bin_path[0] == '\0') {
		return;
	}
	(void)snprintf(cmd, sizeof(cmd), "%s --dry-run --json", bin_path);
	pp = popen(cmd, "r");
	CHECK(pp != NULL, "spawn pro7_panfrost_sb_prewarm --dry-run --json");
	if (pp == NULL) {
		return;
	}
	while ((n = fread(buf + total, 1U, sizeof(buf) - 1U - total, pp)) > 0U) {
		total += n;
		if (total >= sizeof(buf) - 1U) {
			break;
		}
	}
	buf[total] = '\0';
	st = pclose(pp);

	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "dry-run --json exits 0");
	CHECK(total > 2000U, "dry-run JSON payload non-trivial");
	CHECK(strstr(buf, "\"dry_run\": true") != NULL, "dry-run JSON marks dry_run=true");
	CHECK(strstr(buf, "\"overall\": \"PASS\"") != NULL, "dry-run JSON reports overall PASS");
	CHECK(strstr(buf, "\"pass\": 8") != NULL, "dry-run JSON reports 8/8 shaders PASS");
	CHECK(strstr(buf, "\"gpu_id_hex\": \"0x0880\"") != NULL, "dry-run JSON reports 0x0880");
}

int
main(int argc, char **argv)
{
	const char *presets_path = "pro7_springboard_vcodec_presets.json";
	const char *bin_path = NULL;

	if (argc >= 2 && argv[1][0] != '\0') {
		presets_path = argv[1];
	}
	if (argc >= 3 && argv[2][0] != '\0') {
		bin_path = argv[2];
	}

	test_shader_corpus();
	test_glsl_midgard_safety_rules();
	test_timing_and_budgets();
	test_json_and_text_formatting();
	test_presets_json_invariants(presets_path);
	test_cli_dry_run_binary(bin_path);

	(void)printf("P7W4-10 test suite: %u checks, %u failures\n", g_checks, g_fails);
	return (g_fails == 0U) ? 0 : 1;
}
