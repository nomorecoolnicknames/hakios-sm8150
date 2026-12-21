/*
 * pro7_panfrost_prewarm_logic.h — Pure Freestanding C11 Logic for Meizu PRO 7
 * Panfrost Midgard v5 (Mali-T880 MP2, GPU_ID=0x0880) SpringBoard & Video
 * Shader Pre-Warmer, GLSL ES 1.00 Safety Verifier, Timing/Budget Evaluator,
 * RFC 8259 JSON Formatter, and Staged Boot-Arg Preset Invariant Validator.
 *
 * Target: Meizu PRO 7 Standard (M1792L, MT6757CD / Helio P25, 8x Cortex-A53
 *         ARMv8.0-A, ARM Mali-T880 MP2 Midgard v5, GPU_PROD_ID=0x0880).
 *
 * Guarantees:
 *   - Pure freestanding C11 (ONLY <stdbool.h>, <stddef.h>, <stdint.h>).
 *   - Zero heap allocation, zero libc, zero libm.
 *   - All 8 embedded GLSL ES 1.00 VS/FS pairs avoid Midgard v5 FP16 derivative
 *     hazards (PIPE_SHADER_CAP_FP16_DERIVATIVES == false on arch < 6) and
 *     sub-dword UBO hazards (PIPE_SHADER_CAP_FP16_CONST_BUFFERS == false).
 */

#ifndef PRO7_PANFROST_PREWARM_LOGIC_H
#define PRO7_PANFROST_PREWARM_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Target Constants & Schema Identifiers
 * ========================================================================= */

#define PRO7_PREWARM_SCHEMA_VERSION   "p7w4_10.panfrost_prewarm.v1"
#define PRO7_PREWARM_TOOL_VERSION     "1.0.0"
#define PRO7_PREWARM_TARGET           "pro7s"
#define PRO7_PREWARM_DEVICE           "Meizu PRO 7 Standard (M1792L)"
#define PRO7_PREWARM_SOC              "MT6757CD (Helio P25, 8x Cortex-A53, ARMv8.0-A)"
#define PRO7_PREWARM_GPU_NAME         "ARM Mali-T880 MP2 (Midgard v5)"

#define PRO7_MALI_EXPECTED_GPU_ID     0x0880ULL
#define PRO7_MALI_EXPECTED_SHADER_MSK 0x3ULL
#define PRO7_MALI_PAN_ARCH            5U

#define PRO7_PREWARM_SHADER_COUNT     8U
#define PRO7_PREWARM_FB_WIDTH         64U
#define PRO7_PREWARM_FB_HEIGHT        64U
#define PRO7_PREWARM_FB_PIXELS        (PRO7_PREWARM_FB_WIDTH * PRO7_PREWARM_FB_HEIGHT)
#define PRO7_PREWARM_FB_BYTES         (PRO7_PREWARM_FB_PIXELS * 4U)
#define PRO7_PREWARM_TEX_SIZE         16U

#define PRO7_PREWARM_MAX_SHADER_BYTES 8192U
#define PRO7_PREWARM_MAX_ERR_MSG      192U
#define PRO7_PREWARM_MAX_STR          96U

/* Overall pre-warm total budgets (ms) for 8 shaders on 8x A53 + Mali-T880 MP2 */
#define PRO7_PREWARM_TOTAL_PASS_MS    600U
#define PRO7_PREWARM_TOTAL_WARN_MS    1500U
#define PRO7_PREWARM_TOTAL_FAIL_MS    4000U

/* =========================================================================
 * 2. Verdict & GLSL Safety Error Bitmasks
 * ========================================================================= */

typedef enum pro7_verdict {
	PRO7_VERDICT_PASS = 0,
	PRO7_VERDICT_WARN = 1,
	PRO7_VERDICT_FAIL = 2,
	PRO7_VERDICT_SKIP = 3
} pro7_verdict_t;

typedef enum pro7_shader_stage {
	PRO7_STAGE_VERTEX   = 0,
	PRO7_STAGE_FRAGMENT = 1
} pro7_shader_stage_t;

enum {
	PRO7_GLSL_OK                     = 0U,
	PRO7_GLSL_ERR_NULL_OR_EMPTY      = (1U << 0),
	PRO7_GLSL_ERR_TOO_LARGE          = (1U << 1),
	PRO7_GLSL_ERR_UNBALANCED_BRACES  = (1U << 2),
	PRO7_GLSL_ERR_UNBALANCED_PARENS  = (1U << 3),
	PRO7_GLSL_ERR_UNBALANCED_BRACK   = (1U << 4),
	PRO7_GLSL_ERR_MISSING_MAIN       = (1U << 5),
	PRO7_GLSL_ERR_MISSING_OUTPUT     = (1U << 6), /* gl_Position / gl_FragColor */
	PRO7_GLSL_ERR_MISSING_PRECISION  = (1U << 7), /* FS must declare float precision */
	PRO7_GLSL_ERR_MIDGARD_DERIV_HAZ  = (1U << 8), /* dFdx/dFdy/fwidth/OES_std_deriv */
	PRO7_GLSL_ERR_NON_GLES2_SYNTAX   = (1U << 9), /* #version 300/layout/etc. */
	PRO7_GLSL_ERR_FP16_SUBDWORD_HAZ  = (1U << 10),/* half/half4/float16_t */
	PRO7_GLSL_ERR_UNBOUNDED_LOOP     = (1U << 11),/* while (...) GPU hang hazard */
	PRO7_GLSL_ERR_VARYING_MISMATCH   = (1U << 12) /* FS varying absent from VS */
};

/* =========================================================================
 * 3. Shader Archetype Descriptor & Embedded GLES2/GLSL 100 Corpus (8 Pairs)
 * ========================================================================= */

typedef enum pro7_shader_id {
	PRO7_SHADER_SOLID_RGBA        = 0,
	PRO7_SHADER_TEXTURED_QUAD     = 1,
	PRO7_SHADER_ROUNDED_RECT_SDF  = 2,
	PRO7_SHADER_BLUR_QRES_SEP     = 3,
	PRO7_SHADER_VIDEO_NV12_420F   = 4,
	PRO7_SHADER_PORTER_DUFF_PREM  = 5,
	PRO7_SHADER_COLOR_MATRIX_TINT = 6,
	PRO7_SHADER_GRADIENT_WALL     = 7
} pro7_shader_id_t;

typedef struct pro7_shader_archetype {
	uint32_t    id;
	const char *key;
	const char *name;
	const char *category;
	const char *midgard_note;
	const char *vertex_src;
	const char *fragment_src;
	uint32_t    texture_units;
	uint32_t    budget_pass_ms;
	uint32_t    budget_warn_ms;
	uint32_t    budget_fail_ms;
	uint32_t    min_nonzero_pixels;
	bool        is_video_archetype;
	bool        matches_a53_fast_blur;
} pro7_shader_archetype_t;

/* Shared Vertex Shaders (strict GLSL ES 1.00, highp clip/UV coordinates) */
static const char PRO7_VS_POS_ONLY[] =
	"precision highp float;\n"
	"attribute vec2 a_pos;\n"
	"uniform mat4 u_mvp;\n"
	"void main() {\n"
	"    gl_Position = u_mvp * vec4(a_pos, 0.0, 1.0);\n"
	"}\n";

static const char PRO7_VS_POS_UV[] =
	"precision highp float;\n"
	"attribute vec2 a_pos;\n"
	"attribute vec2 a_uv;\n"
	"uniform mat4 u_mvp;\n"
	"uniform vec4 u_uv_xform;\n"
	"varying vec2 v_uv;\n"
	"void main() {\n"
	"    v_uv = a_uv * u_uv_xform.xy + u_uv_xform.zw;\n"
	"    gl_Position = u_mvp * vec4(a_pos, 0.0, 1.0);\n"
	"}\n";

/* 1. Solid RGBA Fill (CALayer background) */
static const char PRO7_FS_SOLID_RGBA[] =
	"precision mediump float;\n"
	"uniform vec4 u_color;\n"
	"void main() {\n"
	"    gl_FragColor = vec4(u_color.rgb * u_color.a, u_color.a);\n"
	"}\n";

/* 2. Textured Quad (UIImageView / SpringBoard app icons) */
static const char PRO7_FS_TEXTURED_QUAD[] =
	"precision highp float;\n"
	"uniform sampler2D u_tex0;\n"
	"uniform float u_opacity;\n"
	"varying vec2 v_uv;\n"
	"void main() {\n"
	"    vec4 c = texture2D(u_tex0, v_uv);\n"
	"    gl_FragColor = vec4(c.rgb * u_opacity, c.a * u_opacity);\n"
	"}\n";

/* 3. Rounded-Rect SDF Antialiasing (analytical pixel AA, ZERO dFdx/dFdy/fwidth) */
static const char PRO7_FS_ROUNDED_RECT_SDF[] =
	"precision highp float;\n"
	"uniform sampler2D u_tex0;\n"
	"uniform vec4 u_rect_params;\n"
	"uniform vec4 u_color;\n"
	"varying vec2 v_uv;\n"
	"void main() {\n"
	"    vec2 p = (v_uv - vec2(0.5)) * (u_rect_params.xy * 2.0);\n"
	"    vec2 b = max(u_rect_params.xy - vec2(u_rect_params.z), vec2(0.0));\n"
	"    vec2 q = abs(p) - b;\n"
	"    float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - u_rect_params.z;\n"
	"    float aa = max(u_rect_params.w, 0.5);\n"
	"    float mask = 1.0 - smoothstep(-aa, aa, d);\n"
	"    vec4 tex = texture2D(u_tex0, v_uv);\n"
	"    vec4 outc = mix(u_color, tex, u_color.a);\n"
	"    gl_FragColor = vec4(outc.rgb * mask, outc.a * mask);\n"
	"}\n";

/* 4. Separable 1/4-Res Gaussian Blur H+V (CABackdropLayer matching libpro7_a53_boost.dylib) */
static const char PRO7_FS_BLUR_QRES_SEP[] =
	"precision highp float;\n"
	"uniform sampler2D u_tex0;\n"
	"uniform vec4 u_blur_params;\n"
	"varying vec2 v_uv;\n"
	"void main() {\n"
	"    vec2 step1 = u_blur_params.xy * (1.38461538 * u_blur_params.z);\n"
	"    vec2 step2 = u_blur_params.xy * (3.23076923 * u_blur_params.z);\n"
	"    vec4 sum = texture2D(u_tex0, v_uv) * 0.22702703;\n"
	"    sum += (texture2D(u_tex0, v_uv + step1) + texture2D(u_tex0, v_uv - step1)) * 0.31621622;\n"
	"    sum += (texture2D(u_tex0, v_uv + step2) + texture2D(u_tex0, v_uv - step2)) * 0.07027027;\n"
	"    float luma = dot(sum.rgb, vec3(0.2126, 0.7152, 0.0722));\n"
	"    vec3 sat = mix(vec3(luma), sum.rgb, u_blur_params.w);\n"
	"    gl_FragColor = vec4(clamp(sat, 0.0, 1.0), sum.a);\n"
	"}\n";

/* 5. Bi-Planar NV12 '420f' Y+UV -> RGB BT.601/BT.709 Video Plane Compositor (VDEC) */
static const char PRO7_FS_VIDEO_NV12_420F[] =
	"precision highp float;\n"
	"uniform sampler2D u_tex_y;\n"
	"uniform sampler2D u_tex_uv;\n"
	"uniform mat3 u_yuv_matrix;\n"
	"uniform vec3 u_yuv_offset;\n"
	"uniform float u_opacity;\n"
	"varying vec2 v_uv;\n"
	"void main() {\n"
	"    float y = texture2D(u_tex_y, v_uv).r;\n"
	"    vec2 uv = texture2D(u_tex_uv, v_uv).rg;\n"
	"    vec3 yuv = vec3(y, uv.x, uv.y) + u_yuv_offset;\n"
	"    vec3 rgb = clamp(u_yuv_matrix * yuv, 0.0, 1.0);\n"
	"    gl_FragColor = vec4(rgb * u_opacity, u_opacity);\n"
	"}\n";

/* 6. Porter-Duff Premultiplied Alpha Composite (SrcOver / DstOver / Plus / Clear) */
static const char PRO7_FS_PORTER_DUFF_PREM[] =
	"precision highp float;\n"
	"uniform sampler2D u_tex_src;\n"
	"uniform sampler2D u_tex_dst;\n"
	"uniform vec4 u_pd_factors;\n"
	"uniform float u_opacity;\n"
	"varying vec2 v_uv;\n"
	"void main() {\n"
	"    vec4 s = texture2D(u_tex_src, v_uv) * u_opacity;\n"
	"    vec4 d = texture2D(u_tex_dst, v_uv);\n"
	"    float fa = u_pd_factors.x + u_pd_factors.z * (1.0 - d.a);\n"
	"    float fb = u_pd_factors.y + u_pd_factors.w * (1.0 - s.a);\n"
	"    vec4 outc = s * fa + d * fb;\n"
	"    gl_FragColor = clamp(outc, 0.0, 1.0);\n"
	"}\n";

/* 7. Color-Matrix / Tint / Dimming Overlay (Lock Screen & Dark Mode) */
static const char PRO7_FS_COLOR_MATRIX_TINT[] =
	"precision highp float;\n"
	"uniform sampler2D u_tex0;\n"
	"uniform mat4 u_color_matrix;\n"
	"uniform vec4 u_color_bias;\n"
	"uniform vec4 u_tint_color;\n"
	"uniform float u_dim_factor;\n"
	"varying vec2 v_uv;\n"
	"void main() {\n"
	"    vec4 c = texture2D(u_tex0, v_uv);\n"
	"    vec4 m = u_color_matrix * c + u_color_bias;\n"
	"    vec3 tinted = mix(m.rgb, u_tint_color.rgb, u_tint_color.a) * u_dim_factor;\n"
	"    gl_FragColor = vec4(clamp(tinted, 0.0, 1.0), clamp(m.a, 0.0, 1.0));\n"
	"}\n";

/* 8. Gradient Wallpaper Shader (Zero-Texture Lock/Home Backdrop + 8-bit AMOLED Dither) */
static const char PRO7_FS_GRADIENT_WALL[] =
	"precision highp float;\n"
	"uniform vec4 u_stop_top;\n"
	"uniform vec4 u_stop_mid;\n"
	"uniform vec4 u_stop_bot;\n"
	"uniform vec4 u_grad_params;\n"
	"varying vec2 v_uv;\n"
	"void main() {\n"
	"    float t = clamp(dot(v_uv, u_grad_params.xy), 0.0, 1.0);\n"
	"    float midp = clamp(u_grad_params.z, 0.05, 0.95);\n"
	"    vec3 c1 = mix(u_stop_top.rgb, u_stop_mid.rgb, clamp(t / midp, 0.0, 1.0));\n"
	"    vec3 c2 = mix(u_stop_mid.rgb, u_stop_bot.rgb, clamp((t - midp) / (1.0 - midp), 0.0, 1.0));\n"
	"    vec3 col = mix(c1, c2, step(midp, t));\n"
	"    float dither = fract(sin(dot(v_uv, vec2(12.9898, 78.233))) * 43758.5453) - 0.5;\n"
	"    col = clamp(col + vec3(dither * u_grad_params.w), 0.0, 1.0);\n"
	"    gl_FragColor = vec4(col, 1.0);\n"
	"}\n";

static const pro7_shader_archetype_t PRO7_PREWARM_SHADERS[PRO7_PREWARM_SHADER_COUNT] = {
	{
		PRO7_SHADER_SOLID_RGBA,
		"ca_solid_rgba",
		"Solid RGBA Fill (CALayer Background)",
		"CoreAnimation",
		"1 ALU op, uniform promoted to Midgard v5 reg, zero derivatives",
		PRO7_VS_POS_ONLY,
		PRO7_FS_SOLID_RGBA,
		0U,
		40U, 120U, 400U,
		4096U,
		false,
		false
	},
	{
		PRO7_SHADER_TEXTURED_QUAD,
		"ca_textured_quad",
		"Textured Quad (UIImageView / App Icons)",
		"CoreAnimation",
		"highp v_uv avoids 1080x1920 icon shimmer, single TEX pipe op",
		PRO7_VS_POS_UV,
		PRO7_FS_TEXTURED_QUAD,
		1U,
		50U, 150U, 500U,
		4096U,
		false,
		false
	},
	{
		PRO7_SHADER_ROUNDED_RECT_SDF,
		"ca_rounded_rect_sdf",
		"Rounded-Rect SDF Antialiasing (Icons, Dock, CC Tiles)",
		"CoreAnimation",
		"Analytical pixel-width AA; zero dFdx/dFdy/fwidth (no Midgard FP16 deriv hazard)",
		PRO7_VS_POS_UV,
		PRO7_FS_ROUNDED_RECT_SDF,
		1U,
		80U, 220U, 600U,
		2048U,
		false,
		false
	},
	{
		PRO7_SHADER_BLUR_QRES_SEP,
		"ca_separable_blur_qres",
		"Separable 1/4-Res Gaussian Blur H+V (CABackdropLayer)",
		"CABackdropLayer",
		"5-tap bilinear 9-tap Gaussian matching libpro7_a53_boost.dylib (scale<=0.5, r<=8)",
		PRO7_VS_POS_UV,
		PRO7_FS_BLUR_QRES_SEP,
		1U,
		90U, 240U, 650U,
		4096U,
		false,
		true
	},
	{
		PRO7_SHADER_VIDEO_NV12_420F,
		"video_nv12_420f_bt601_709",
		"Bi-Planar NV12 '420f' Y+UV -> RGB BT.601/BT.709 (VDEC)",
		"Video",
		"Zero-copy IOSurface Y+UV planes, selectable BT.601/BT.709 3x3 matrix + range offset",
		PRO7_VS_POS_UV,
		PRO7_FS_VIDEO_NV12_420F,
		2U,
		80U, 220U, 600U,
		4096U,
		true,
		false
	},
	{
		PRO7_SHADER_PORTER_DUFF_PREM,
		"ca_porter_duff_premul",
		"Porter-Duff Premultiplied Alpha Composite",
		"Compositor",
		"Branchless parameterized SrcOver/DstOver/Plus/Clear vector MAD chain",
		PRO7_VS_POS_UV,
		PRO7_FS_PORTER_DUFF_PREM,
		2U,
		65U, 180U, 550U,
		4096U,
		false,
		false
	},
	{
		PRO7_SHADER_COLOR_MATRIX_TINT,
		"ca_color_matrix_tint",
		"Color-Matrix / Tint / Dimming Overlay (Lock Screen & Dark Mode)",
		"LockScreen",
		"Single 4x4 matrix multiply + tint mix + dim factor, zero branching",
		PRO7_VS_POS_UV,
		PRO7_FS_COLOR_MATRIX_TINT,
		1U,
		65U, 180U, 550U,
		4096U,
		false,
		false
	},
	{
		PRO7_SHADER_GRADIENT_WALL,
		"sb_gradient_wallpaper",
		"Gradient Wallpaper Shader (Zero-Texture Lock/Home Backdrop)",
		"SpringBoard",
		"Zero texture fetches, 3-stop smooth gradient + AMOLED 8-bit anti-banding dither",
		PRO7_VS_POS_UV,
		PRO7_FS_GRADIENT_WALL,
		0U,
		60U, 160U, 500U,
		4096U,
		false,
		false
	}
};

/* =========================================================================
 * 4. Freestanding String & Character Helpers (Zero libc)
 * ========================================================================= */

static inline size_t
pro7_pw_strlen(const char *s)
{
	size_t n = 0U;
	if (s == NULL) {
		return 0U;
	}
	while (s[n] != '\0') {
		n++;
	}
	return n;
}

static inline bool
pro7_pw_streq(const char *a, const char *b)
{
	size_t i = 0U;
	if (a == NULL || b == NULL) {
		return false;
	}
	while (a[i] != '\0' && b[i] != '\0') {
		if (a[i] != b[i]) {
			return false;
		}
		i++;
	}
	return a[i] == b[i];
}

static inline bool
pro7_pw_strneq(const char *a, const char *b, size_t n)
{
	size_t i;
	if (a == NULL || b == NULL) {
		return false;
	}
	for (i = 0U; i < n; i++) {
		if (a[i] != b[i]) {
			return false;
		}
		if (a[i] == '\0') {
			return true;
		}
	}
	return true;
}

static inline void
pro7_pw_copy_str(char *dst, size_t cap, const char *src)
{
	size_t i = 0U;
	if (dst == NULL || cap == 0U) {
		return;
	}
	if (src == NULL) {
		dst[0] = '\0';
		return;
	}
	while (i + 1U < cap && src[i] != '\0') {
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
}

static inline bool
pro7_pw_is_ident_char(char c)
{
	return (c >= 'a' && c <= 'z') ||
	       (c >= 'A' && c <= 'Z') ||
	       (c >= '0' && c <= '9') ||
	       c == '_';
}

static inline bool
pro7_pw_is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

static inline const pro7_shader_archetype_t *
pro7_prewarm_get_shader(uint32_t idx)
{
	if (idx >= PRO7_PREWARM_SHADER_COUNT) {
		return NULL;
	}
	return &PRO7_PREWARM_SHADERS[idx];
}

static inline const pro7_shader_archetype_t *
pro7_prewarm_find_shader(const char *key)
{
	uint32_t i;
	if (key == NULL || key[0] == '\0') {
		return NULL;
	}
	for (i = 0U; i < PRO7_PREWARM_SHADER_COUNT; i++) {
		if (pro7_pw_streq(PRO7_PREWARM_SHADERS[i].key, key)) {
			return &PRO7_PREWARM_SHADERS[i];
		}
	}
	return NULL;
}

static inline const char *
pro7_verdict_str(pro7_verdict_t v)
{
	switch (v) {
	case PRO7_VERDICT_PASS: return "PASS";
	case PRO7_VERDICT_WARN: return "WARN";
	case PRO7_VERDICT_FAIL: return "FAIL";
	case PRO7_VERDICT_SKIP: return "SKIP";
	default:                return "UNKNOWN";
	}
}

/* =========================================================================
 * 5. GLSL ES 1.00 Syntax, Precision & Midgard v5 Safety Verifier
 * ========================================================================= */

typedef struct pro7_glsl_stage_audit {
	bool     valid;
	uint32_t error_mask;
	uint32_t byte_len;
	uint32_t line_count;
	uint32_t uniform_count;
	uint32_t varying_count;
	uint32_t tex_fetch_count;
	bool     has_precision_float;
	bool     has_main;
	bool     has_stage_output;
} pro7_glsl_stage_audit_t;

typedef struct pro7_glsl_pair_audit {
	bool                   valid;
	uint32_t               combined_error_mask;
	pro7_glsl_stage_audit_t vs;
	pro7_glsl_stage_audit_t fs;
} pro7_glsl_pair_audit_t;

/* Strip C/GLSL line and block comments into caller's scratch buffer (no heap). */
static inline size_t
pro7_glsl_strip_comments(const char *src, char *out, size_t out_cap)
{
	size_t i = 0U;
	size_t o = 0U;
	if (src == NULL || out == NULL || out_cap == 0U) {
		return 0U;
	}
	while (src[i] != '\0' && o + 1U < out_cap) {
		if (src[i] == '/' && src[i + 1U] == '/') {
			i += 2U;
			while (src[i] != '\0' && src[i] != '\n') {
				i++;
			}
			if (src[i] == '\n' && o + 1U < out_cap) {
				out[o++] = '\n';
				i++;
			}
		} else if (src[i] == '/' && src[i + 1U] == '*') {
			i += 2U;
			while (src[i] != '\0') {
				if (src[i] == '*' && src[i + 1U] == '/') {
					i += 2U;
					break;
				}
				if (src[i] == '\n' && o + 1U < out_cap) {
					out[o++] = '\n';
				}
				i++;
			}
			if (o + 1U < out_cap) {
				out[o++] = ' ';
			}
		} else {
			out[o++] = src[i++];
		}
	}
	out[o] = '\0';
	return o;
}

/* Count identifier-bounded occurrences of `tok` in comment-stripped source. */
static inline uint32_t
pro7_glsl_count_token(const char *s, const char *tok)
{
	size_t tlen = pro7_pw_strlen(tok);
	size_t i = 0U;
	uint32_t count = 0U;
	if (s == NULL || tok == NULL || tlen == 0U) {
		return 0U;
	}
	while (s[i] != '\0') {
		if (pro7_pw_strneq(&s[i], tok, tlen)) {
			bool left_ok = (i == 0U) || !pro7_pw_is_ident_char(s[i - 1U]);
			bool right_ok = !pro7_pw_is_ident_char(s[i + tlen]);
			if (left_ok && right_ok) {
				count++;
				i += tlen;
				continue;
			}
		}
		i++;
	}
	return count;
}

/* Check substring presence (for preprocessor directives like #version 300). */
static inline bool
pro7_glsl_contains_substr(const char *s, const char *sub)
{
	size_t slen = pro7_pw_strlen(sub);
	size_t i = 0U;
	if (s == NULL || sub == NULL || slen == 0U) {
		return false;
	}
	while (s[i] != '\0') {
		if (pro7_pw_strneq(&s[i], sub, slen)) {
			return true;
		}
		i++;
	}
	return false;
}

/* Check for `void main(...)` with arbitrary whitespace. */
static inline bool
pro7_glsl_has_void_main(const char *s)
{
	size_t i = 0U;
	if (s == NULL) {
		return false;
	}
	while (s[i] != '\0') {
		if (pro7_pw_strneq(&s[i], "void", 4U) &&
		    (i == 0U || !pro7_pw_is_ident_char(s[i - 1U])) &&
		    pro7_pw_is_space(s[i + 4U])) {
			size_t j = i + 4U;
			while (pro7_pw_is_space(s[j])) {
				j++;
			}
			if (pro7_pw_strneq(&s[j], "main", 4U) &&
			    !pro7_pw_is_ident_char(s[j + 4U])) {
				size_t k = j + 4U;
				while (pro7_pw_is_space(s[k])) {
					k++;
				}
				if (s[k] == '(') {
					return true;
				}
			}
		}
		i++;
	}
	return false;
}

/* Check for `precision (lowp|mediump|highp) float;` with arbitrary whitespace. */
static inline bool
pro7_glsl_has_precision_float(const char *s)
{
	size_t i = 0U;
	if (s == NULL) {
		return false;
	}
	while (s[i] != '\0') {
		if (pro7_pw_strneq(&s[i], "precision", 9U) &&
		    (i == 0U || !pro7_pw_is_ident_char(s[i - 1U])) &&
		    pro7_pw_is_space(s[i + 9U])) {
			size_t j = i + 9U;
			while (pro7_pw_is_space(s[j])) {
				j++;
			}
			if (pro7_pw_strneq(&s[j], "lowp", 4U) && pro7_pw_is_space(s[j + 4U])) {
				j += 4U;
			} else if (pro7_pw_strneq(&s[j], "mediump", 7U) && pro7_pw_is_space(s[j + 7U])) {
				j += 7U;
			} else if (pro7_pw_strneq(&s[j], "highp", 5U) && pro7_pw_is_space(s[j + 5U])) {
				j += 5U;
			} else {
				i++;
				continue;
			}
			while (pro7_pw_is_space(s[j])) {
				j++;
			}
			if (pro7_pw_strneq(&s[j], "float", 5U) && !pro7_pw_is_ident_char(s[j + 5U])) {
				size_t k = j + 5U;
				while (pro7_pw_is_space(s[k])) {
					k++;
				}
				if (s[k] == ';') {
					return true;
				}
			}
		}
		i++;
	}
	return false;
}

/* Check if a varying identifier declared in FS appears as a varying in VS. */
static inline bool
pro7_glsl_vs_declares_varying(const char *vs_clean, const char *name, size_t name_len)
{
	size_t i = 0U;
	if (vs_clean == NULL || name == NULL || name_len == 0U) {
		return false;
	}
	while (vs_clean[i] != '\0') {
		if (pro7_pw_strneq(&vs_clean[i], "varying", 7U) &&
		    (i == 0U || !pro7_pw_is_ident_char(vs_clean[i - 1U])) &&
		    pro7_pw_is_space(vs_clean[i + 7U])) {
			size_t j = i + 7U;
			/* Scan until ';' looking for exact identifier `name` */
			while (vs_clean[j] != '\0' && vs_clean[j] != ';') {
				if (pro7_pw_strneq(&vs_clean[j], name, name_len)) {
					bool l_ok = !pro7_pw_is_ident_char(vs_clean[j - 1U]);
					bool r_ok = !pro7_pw_is_ident_char(vs_clean[j + name_len]);
					if (l_ok && r_ok) {
						return true;
					}
				}
				j++;
			}
			i = j;
		}
		if (vs_clean[i] != '\0') {
			i++;
		}
	}
	return false;
}

/* Validate every FS `varying <qual?> <type> <name>;` exists in VS. */
static inline bool
pro7_glsl_check_varyings_match(const char *vs_clean, const char *fs_clean)
{
	size_t i = 0U;
	if (vs_clean == NULL || fs_clean == NULL) {
		return false;
	}
	while (fs_clean[i] != '\0') {
		if (pro7_pw_strneq(&fs_clean[i], "varying", 7U) &&
		    (i == 0U || !pro7_pw_is_ident_char(fs_clean[i - 1U])) &&
		    pro7_pw_is_space(fs_clean[i + 7U])) {
			size_t j = i + 7U;
			size_t last_tok_start = 0U;
			size_t last_tok_len = 0U;
			while (fs_clean[j] != '\0' && fs_clean[j] != ';') {
				if (pro7_pw_is_ident_char(fs_clean[j])) {
					size_t s = j;
					while (pro7_pw_is_ident_char(fs_clean[j])) {
						j++;
					}
					last_tok_start = s;
					last_tok_len = j - s;
				} else {
					j++;
				}
			}
			if (last_tok_len == 0U) {
				return false;
			}
			if (!pro7_glsl_vs_declares_varying(vs_clean,
			                                   &fs_clean[last_tok_start],
			                                   last_tok_len)) {
				return false;
			}
			i = j;
		}
		if (fs_clean[i] != '\0') {
			i++;
		}
	}
	return true;
}

static inline void
pro7_glsl_validate_source(const char *src,
                          pro7_shader_stage_t stage,
                          pro7_glsl_stage_audit_t *out)
{
	char clean[PRO7_PREWARM_MAX_SHADER_BYTES + 1U];
	size_t len;
	size_t i;
	int32_t braces = 0;
	int32_t parens = 0;
	int32_t bracks = 0;

	if (out == NULL) {
		return;
	}
	out->valid = false;
	out->error_mask = PRO7_GLSL_OK;
	out->byte_len = 0U;
	out->line_count = 0U;
	out->uniform_count = 0U;
	out->varying_count = 0U;
	out->tex_fetch_count = 0U;
	out->has_precision_float = false;
	out->has_main = false;
	out->has_stage_output = false;

	if (src == NULL || src[0] == '\0') {
		out->error_mask |= PRO7_GLSL_ERR_NULL_OR_EMPTY;
		return;
	}
	len = pro7_pw_strlen(src);
	if (len > PRO7_PREWARM_MAX_SHADER_BYTES) {
		out->byte_len = (uint32_t)len;
		out->error_mask |= PRO7_GLSL_ERR_TOO_LARGE;
		return;
	}
	out->byte_len = (uint32_t)len;
	out->line_count = 1U;
	for (i = 0U; i < len; i++) {
		if (src[i] == '\n') {
			out->line_count++;
		}
	}

	(void)pro7_glsl_strip_comments(src, clean, sizeof(clean));

	/* Bracket / brace / paren balance */
	for (i = 0U; clean[i] != '\0'; i++) {
		char c = clean[i];
		if (c == '{') {
			braces++;
		} else if (c == '}') {
			braces--;
			if (braces < 0) {
				out->error_mask |= PRO7_GLSL_ERR_UNBALANCED_BRACES;
			}
		} else if (c == '(') {
			parens++;
		} else if (c == ')') {
			parens--;
			if (parens < 0) {
				out->error_mask |= PRO7_GLSL_ERR_UNBALANCED_PARENS;
			}
		} else if (c == '[') {
			bracks++;
		} else if (c == ']') {
			bracks--;
			if (bracks < 0) {
				out->error_mask |= PRO7_GLSL_ERR_UNBALANCED_BRACK;
			}
		}
	}
	if (braces != 0) {
		out->error_mask |= PRO7_GLSL_ERR_UNBALANCED_BRACES;
	}
	if (parens != 0) {
		out->error_mask |= PRO7_GLSL_ERR_UNBALANCED_PARENS;
	}
	if (bracks != 0) {
		out->error_mask |= PRO7_GLSL_ERR_UNBALANCED_BRACK;
	}

	/* Entry point & required stage output */
	out->has_main = pro7_glsl_has_void_main(clean);
	if (!out->has_main) {
		out->error_mask |= PRO7_GLSL_ERR_MISSING_MAIN;
	}

	if (stage == PRO7_STAGE_VERTEX) {
		out->has_stage_output = (pro7_glsl_count_token(clean, "gl_Position") > 0U);
	} else {
		out->has_stage_output = (pro7_glsl_count_token(clean, "gl_FragColor") > 0U);
	}
	if (!out->has_stage_output) {
		out->error_mask |= PRO7_GLSL_ERR_MISSING_OUTPUT;
	}

	out->has_precision_float = pro7_glsl_has_precision_float(clean);
	if (stage == PRO7_STAGE_FRAGMENT && !out->has_precision_float) {
		out->error_mask |= PRO7_GLSL_ERR_MISSING_PRECISION;
	}

	/* Midgard v5 FP16 derivatives hazard (PIPE_SHADER_CAP_FP16_DERIVATIVES == false) */
	if (pro7_glsl_count_token(clean, "dFdx") > 0U ||
	    pro7_glsl_count_token(clean, "dFdy") > 0U ||
	    pro7_glsl_count_token(clean, "fwidth") > 0U ||
	    pro7_glsl_contains_substr(clean, "GL_OES_standard_derivatives")) {
		out->error_mask |= PRO7_GLSL_ERR_MIDGARD_DERIV_HAZ;
	}

	/* Non-GLES2 / GLSL 300+ / Desktop syntax check */
	if (pro7_glsl_contains_substr(clean, "#version 300") ||
	    pro7_glsl_contains_substr(clean, "#version 330") ||
	    pro7_glsl_contains_substr(clean, "#version 130") ||
	    pro7_glsl_contains_substr(clean, "#version 140") ||
	    pro7_glsl_contains_substr(clean, "#version 150") ||
	    pro7_glsl_contains_substr(clean, "#version 4") ||
	    pro7_glsl_count_token(clean, "layout") > 0U) {
		out->error_mask |= PRO7_GLSL_ERR_NON_GLES2_SYNTAX;
	}

	/* FP16 / sub-dword hazard tokens */
	if (pro7_glsl_count_token(clean, "half") > 0U ||
	    pro7_glsl_count_token(clean, "half2") > 0U ||
	    pro7_glsl_count_token(clean, "half3") > 0U ||
	    pro7_glsl_count_token(clean, "half4") > 0U ||
	    pro7_glsl_count_token(clean, "float16_t") > 0U) {
		out->error_mask |= PRO7_GLSL_ERR_FP16_SUBDWORD_HAZ;
	}

	/* Unbounded loop GPU-watchdog hazard */
	if (pro7_glsl_count_token(clean, "while") > 0U) {
		out->error_mask |= PRO7_GLSL_ERR_UNBOUNDED_LOOP;
	}

	out->uniform_count   = pro7_glsl_count_token(clean, "uniform");
	out->varying_count   = pro7_glsl_count_token(clean, "varying");
	out->tex_fetch_count = pro7_glsl_count_token(clean, "texture2D");
	out->valid           = (out->error_mask == PRO7_GLSL_OK);
}

static inline void
pro7_glsl_validate_pair(const char *vs_src,
                        const char *fs_src,
                        pro7_glsl_pair_audit_t *out)
{
	char vs_clean[PRO7_PREWARM_MAX_SHADER_BYTES + 1U];
	char fs_clean[PRO7_PREWARM_MAX_SHADER_BYTES + 1U];

	if (out == NULL) {
		return;
	}
	pro7_glsl_validate_source(vs_src, PRO7_STAGE_VERTEX, &out->vs);
	pro7_glsl_validate_source(fs_src, PRO7_STAGE_FRAGMENT, &out->fs);
	out->combined_error_mask = out->vs.error_mask | out->fs.error_mask;

	if (out->vs.valid && out->fs.valid && out->fs.varying_count > 0U) {
		(void)pro7_glsl_strip_comments(vs_src, vs_clean, sizeof(vs_clean));
		(void)pro7_glsl_strip_comments(fs_src, fs_clean, sizeof(fs_clean));
		if (!pro7_glsl_check_varyings_match(vs_clean, fs_clean)) {
			out->fs.error_mask |= PRO7_GLSL_ERR_VARYING_MISMATCH;
			out->fs.valid = false;
			out->combined_error_mask |= PRO7_GLSL_ERR_VARYING_MISMATCH;
		}
	}

	out->valid = (out->combined_error_mask == PRO7_GLSL_OK);
}

/* =========================================================================
 * 6. Pre-Warm Execution Metrics & Budget Evaluator
 * ========================================================================= */

typedef struct pro7_shader_run_result {
	uint32_t       id;
	bool           executed;
	bool           glsl_valid;
	uint32_t       glsl_error_mask;
	bool           compile_vs_ok;
	bool           compile_fs_ok;
	bool           link_ok;
	bool           draw_ok;
	uint64_t       compile_vs_us;
	uint64_t       compile_fs_us;
	uint64_t       link_us;
	uint64_t       draw_finish_us;
	uint64_t       total_us;
	uint32_t       nonzero_pixels;
	uint32_t       total_pixels;
	uint8_t        center_rgba[4];
	pro7_verdict_t verdict;
	char           error_msg[PRO7_PREWARM_MAX_ERR_MSG];
} pro7_shader_run_result_t;

typedef struct pro7_mali_probe_info {
	bool     iokit_loaded;
	bool     service_present;
	bool     get_param_ok;
	uint64_t gpu_id;
	uint64_t gpu_rev;
	uint64_t shader_present;
	bool     gpu_id_matches_0880;
} pro7_mali_probe_info_t;

typedef struct pro7_osmesa_probe_info {
	bool loaded;
	bool context_created;
	bool has_rwa_finish;
	char lib_path[PRO7_PREWARM_MAX_STR];
	char gl_vendor[PRO7_PREWARM_MAX_STR];
	char gl_renderer[PRO7_PREWARM_MAX_STR];
	char gl_version[PRO7_PREWARM_MAX_STR];
} pro7_osmesa_probe_info_t;

typedef struct pro7_prewarm_report {
	bool                     dry_run;
	pro7_mali_probe_info_t   mali;
	pro7_osmesa_probe_info_t osmesa;
	pro7_shader_run_result_t shaders[PRO7_PREWARM_SHADER_COUNT];
	uint32_t                 attempted_count;
	uint32_t                 pass_count;
	uint32_t                 warn_count;
	uint32_t                 fail_count;
	uint32_t                 skip_count;
	uint64_t                 total_compile_us;
	uint64_t                 total_link_us;
	uint64_t                 total_draw_us;
	uint64_t                 total_elapsed_us;
	uint64_t                 max_shader_us;
	uint32_t                 slowest_shader_idx;
	pro7_verdict_t           overall_verdict;
} pro7_prewarm_report_t;

static inline void
pro7_prewarm_report_init(pro7_prewarm_report_t *rep, bool dry_run)
{
	uint32_t i;
	if (rep == NULL) {
		return;
	}
	rep->dry_run = dry_run;

	rep->mali.iokit_loaded = false;
	rep->mali.service_present = false;
	rep->mali.get_param_ok = false;
	rep->mali.gpu_id = 0ULL;
	rep->mali.gpu_rev = 0ULL;
	rep->mali.shader_present = 0ULL;
	rep->mali.gpu_id_matches_0880 = false;

	rep->osmesa.loaded = false;
	rep->osmesa.context_created = false;
	rep->osmesa.has_rwa_finish = false;
	rep->osmesa.lib_path[0] = '\0';
	rep->osmesa.gl_vendor[0] = '\0';
	rep->osmesa.gl_renderer[0] = '\0';
	rep->osmesa.gl_version[0] = '\0';

	for (i = 0U; i < PRO7_PREWARM_SHADER_COUNT; i++) {
		rep->shaders[i].id = i;
		rep->shaders[i].executed = false;
		rep->shaders[i].glsl_valid = false;
		rep->shaders[i].glsl_error_mask = 0U;
		rep->shaders[i].compile_vs_ok = false;
		rep->shaders[i].compile_fs_ok = false;
		rep->shaders[i].link_ok = false;
		rep->shaders[i].draw_ok = false;
		rep->shaders[i].compile_vs_us = 0ULL;
		rep->shaders[i].compile_fs_us = 0ULL;
		rep->shaders[i].link_us = 0ULL;
		rep->shaders[i].draw_finish_us = 0ULL;
		rep->shaders[i].total_us = 0ULL;
		rep->shaders[i].nonzero_pixels = 0U;
		rep->shaders[i].total_pixels = PRO7_PREWARM_FB_PIXELS;
		rep->shaders[i].center_rgba[0] = 0U;
		rep->shaders[i].center_rgba[1] = 0U;
		rep->shaders[i].center_rgba[2] = 0U;
		rep->shaders[i].center_rgba[3] = 0U;
		rep->shaders[i].verdict = PRO7_VERDICT_SKIP;
		rep->shaders[i].error_msg[0] = '\0';
	}

	rep->attempted_count = 0U;
	rep->pass_count = 0U;
	rep->warn_count = 0U;
	rep->fail_count = 0U;
	rep->skip_count = PRO7_PREWARM_SHADER_COUNT;
	rep->total_compile_us = 0ULL;
	rep->total_link_us = 0ULL;
	rep->total_draw_us = 0ULL;
	rep->total_elapsed_us = 0ULL;
	rep->max_shader_us = 0ULL;
	rep->slowest_shader_idx = 0U;
	rep->overall_verdict = PRO7_VERDICT_FAIL;
}

static inline pro7_verdict_t
pro7_prewarm_eval_shader(const pro7_shader_archetype_t *arch,
                         pro7_shader_run_result_t *res)
{
	uint64_t fail_us;
	uint64_t warn_us;

	if (arch == NULL || res == NULL) {
		return PRO7_VERDICT_FAIL;
	}
	if (!res->executed) {
		res->verdict = PRO7_VERDICT_SKIP;
		return res->verdict;
	}

	res->total_us = res->compile_vs_us + res->compile_fs_us +
	                res->link_us + res->draw_finish_us;

	if (!res->glsl_valid) {
		res->verdict = PRO7_VERDICT_FAIL;
		if (res->error_msg[0] == '\0') {
			pro7_pw_copy_str(res->error_msg, sizeof(res->error_msg),
			                 "GLSL Midgard v5 safety validation failed");
		}
		return res->verdict;
	}
	if (!res->compile_vs_ok) {
		res->verdict = PRO7_VERDICT_FAIL;
		if (res->error_msg[0] == '\0') {
			pro7_pw_copy_str(res->error_msg, sizeof(res->error_msg),
			                 "Vertex shader compile failed");
		}
		return res->verdict;
	}
	if (!res->compile_fs_ok) {
		res->verdict = PRO7_VERDICT_FAIL;
		if (res->error_msg[0] == '\0') {
			pro7_pw_copy_str(res->error_msg, sizeof(res->error_msg),
			                 "Fragment shader compile failed");
		}
		return res->verdict;
	}
	if (!res->link_ok) {
		res->verdict = PRO7_VERDICT_FAIL;
		if (res->error_msg[0] == '\0') {
			pro7_pw_copy_str(res->error_msg, sizeof(res->error_msg),
			                 "Program link failed");
		}
		return res->verdict;
	}
	if (!res->draw_ok) {
		res->verdict = PRO7_VERDICT_FAIL;
		if (res->error_msg[0] == '\0') {
			pro7_pw_copy_str(res->error_msg, sizeof(res->error_msg),
			                 "Offscreen 64x64 draw/glFinish failed");
		}
		return res->verdict;
	}
	if (res->nonzero_pixels < arch->min_nonzero_pixels) {
		res->verdict = PRO7_VERDICT_FAIL;
		if (res->error_msg[0] == '\0') {
			pro7_pw_copy_str(res->error_msg, sizeof(res->error_msg),
			                 "Offscreen 64x64 framebuffer below non-zero pixel threshold");
		}
		return res->verdict;
	}

	fail_us = (uint64_t)arch->budget_fail_ms * 1000ULL;
	warn_us = (uint64_t)arch->budget_warn_ms * 1000ULL;
	if (res->total_us > fail_us) {
		res->verdict = PRO7_VERDICT_FAIL;
		if (res->error_msg[0] == '\0') {
			pro7_pw_copy_str(res->error_msg, sizeof(res->error_msg),
			                 "Shader compile+draw exceeded fail budget");
		}
	} else if (res->total_us > warn_us) {
		res->verdict = PRO7_VERDICT_WARN;
	} else {
		res->verdict = PRO7_VERDICT_PASS;
	}
	return res->verdict;
}

static inline pro7_verdict_t
pro7_prewarm_eval_report(pro7_prewarm_report_t *rep)
{
	uint32_t i;

	if (rep == NULL) {
		return PRO7_VERDICT_FAIL;
	}

	rep->attempted_count = 0U;
	rep->pass_count = 0U;
	rep->warn_count = 0U;
	rep->fail_count = 0U;
	rep->skip_count = 0U;
	rep->total_compile_us = 0ULL;
	rep->total_link_us = 0ULL;
	rep->total_draw_us = 0ULL;
	rep->total_elapsed_us = 0ULL;
	rep->max_shader_us = 0ULL;
	rep->slowest_shader_idx = 0U;

	rep->mali.gpu_id_matches_0880 =
		(rep->mali.get_param_ok && rep->mali.gpu_id == PRO7_MALI_EXPECTED_GPU_ID);

	for (i = 0U; i < PRO7_PREWARM_SHADER_COUNT; i++) {
		pro7_verdict_t v = pro7_prewarm_eval_shader(&PRO7_PREWARM_SHADERS[i],
		                                            &rep->shaders[i]);
		if (v == PRO7_VERDICT_SKIP) {
			rep->skip_count++;
			continue;
		}
		rep->attempted_count++;
		rep->total_compile_us += rep->shaders[i].compile_vs_us + rep->shaders[i].compile_fs_us;
		rep->total_link_us    += rep->shaders[i].link_us;
		rep->total_draw_us    += rep->shaders[i].draw_finish_us;
		rep->total_elapsed_us += rep->shaders[i].total_us;
		if (rep->shaders[i].total_us >= rep->max_shader_us) {
			rep->max_shader_us = rep->shaders[i].total_us;
			rep->slowest_shader_idx = i;
		}
		if (v == PRO7_VERDICT_PASS) {
			rep->pass_count++;
		} else if (v == PRO7_VERDICT_WARN) {
			rep->warn_count++;
		} else {
			rep->fail_count++;
		}
	}

	/* If RedwoodMali IOKit service IS present and returned a GPU_ID, enforce == 0x0880 */
	if (rep->mali.service_present && rep->mali.get_param_ok && !rep->mali.gpu_id_matches_0880) {
		rep->overall_verdict = PRO7_VERDICT_FAIL;
		return rep->overall_verdict;
	}

	if (rep->attempted_count == 0U || rep->fail_count > 0U ||
	    rep->total_elapsed_us > (uint64_t)PRO7_PREWARM_TOTAL_FAIL_MS * 1000ULL) {
		rep->overall_verdict = PRO7_VERDICT_FAIL;
	} else if (rep->warn_count > 0U ||
	           rep->total_elapsed_us > (uint64_t)PRO7_PREWARM_TOTAL_WARN_MS * 1000ULL) {
		rep->overall_verdict = PRO7_VERDICT_WARN;
	} else {
		rep->overall_verdict = PRO7_VERDICT_PASS;
	}
	return rep->overall_verdict;
}

/* =========================================================================
 * 7. Framebuffer Pixel Counter Helper (Freestanding)
 * ========================================================================= */

static inline uint32_t
pro7_count_nonzero_rgba(const uint8_t *rgba, uint32_t pixel_count)
{
	uint32_t i;
	uint32_t nz = 0U;
	if (rgba == NULL) {
		return 0U;
	}
	for (i = 0U; i < pixel_count; i++) {
		const uint8_t *p = &rgba[i * 4U];
		if ((p[0] | p[1] | p[2] | p[3]) != 0U) {
			nz++;
		}
	}
	return nz;
}

/* =========================================================================
 * 8. Freestanding Safe Buffer Writer & RFC 8259 JSON Formatter
 * ========================================================================= */

typedef struct pro7_sbuf {
	char  *buf;
	size_t cap;
	size_t len;
	bool   truncated;
} pro7_sbuf_t;

static inline void
pro7_sb_init(pro7_sbuf_t *sb, char *buf, size_t cap)
{
	sb->buf = buf;
	sb->cap = cap;
	sb->len = 0U;
	sb->truncated = false;
	if (buf != NULL && cap > 0U) {
		buf[0] = '\0';
	}
}

static inline void
pro7_sb_putc(pro7_sbuf_t *sb, char c)
{
	if (sb->buf == NULL || sb->cap == 0U) {
		sb->truncated = true;
		return;
	}
	if (sb->len + 1U < sb->cap) {
		sb->buf[sb->len++] = c;
		sb->buf[sb->len] = '\0';
	} else {
		sb->truncated = true;
	}
}

static inline void
pro7_sb_puts(pro7_sbuf_t *sb, const char *s)
{
	size_t i = 0U;
	if (s == NULL) {
		return;
	}
	while (s[i] != '\0') {
		pro7_sb_putc(sb, s[i]);
		i++;
	}
}

static inline void
pro7_sb_put_u64(pro7_sbuf_t *sb, uint64_t v)
{
	char tmp[24];
	size_t n = 0U;
	if (v == 0ULL) {
		pro7_sb_putc(sb, '0');
		return;
	}
	while (v > 0ULL && n < sizeof(tmp)) {
		tmp[n++] = (char)('0' + (v % 10ULL));
		v /= 10ULL;
	}
	while (n > 0U) {
		pro7_sb_putc(sb, tmp[--n]);
	}
}

static inline void
pro7_sb_put_hex64(pro7_sbuf_t *sb, uint64_t v, uint32_t min_digits)
{
	static const char HEX[] = "0123456789abcdef";
	char tmp[16];
	uint32_t n = 0U;
	pro7_sb_puts(sb, "0x");
	do {
		tmp[n++] = HEX[v & 0xFULL];
		v >>= 4U;
	} while ((v > 0ULL || n < min_digits) && n < 16U);
	while (n > 0U) {
		pro7_sb_putc(sb, tmp[--n]);
	}
}

static inline void
pro7_sb_put_bool(pro7_sbuf_t *sb, bool b)
{
	pro7_sb_puts(sb, b ? "true" : "false");
}

static inline void
pro7_sb_put_json_escaped(pro7_sbuf_t *sb, const char *s)
{
	static const char HEX[] = "0123456789abcdef";
	size_t i = 0U;
	pro7_sb_putc(sb, '"');
	if (s != NULL) {
		while (s[i] != '\0') {
			unsigned char ch = (unsigned char)s[i];
			switch (ch) {
			case '"':  pro7_sb_puts(sb, "\\\""); break;
			case '\\': pro7_sb_puts(sb, "\\\\"); break;
			case '\b': pro7_sb_puts(sb, "\\b");  break;
			case '\f': pro7_sb_puts(sb, "\\f");  break;
			case '\n': pro7_sb_puts(sb, "\\n");  break;
			case '\r': pro7_sb_puts(sb, "\\r");  break;
			case '\t': pro7_sb_puts(sb, "\\t");  break;
			default:
				if (ch < 0x20U) {
					pro7_sb_puts(sb, "\\u00");
					pro7_sb_putc(sb, HEX[(ch >> 4U) & 0xFU]);
					pro7_sb_putc(sb, HEX[ch & 0xFU]);
				} else {
					pro7_sb_putc(sb, (char)ch);
				}
				break;
			}
			i++;
		}
	}
	pro7_sb_putc(sb, '"');
}

static inline bool
pro7_prewarm_format_json(const pro7_prewarm_report_t *rep,
                         char *buf,
                         size_t cap,
                         size_t *out_len)
{
	pro7_sbuf_t sb;
	uint32_t i;

	if (rep == NULL || buf == NULL || cap == 0U) {
		return false;
	}
	pro7_sb_init(&sb, buf, cap);

	pro7_sb_puts(&sb, "{\n");
	pro7_sb_puts(&sb, "  \"schema_version\": ");
	pro7_sb_put_json_escaped(&sb, PRO7_PREWARM_SCHEMA_VERSION);
	pro7_sb_puts(&sb, ",\n  \"tool_version\": ");
	pro7_sb_put_json_escaped(&sb, PRO7_PREWARM_TOOL_VERSION);
	pro7_sb_puts(&sb, ",\n  \"target\": ");
	pro7_sb_put_json_escaped(&sb, PRO7_PREWARM_TARGET);
	pro7_sb_puts(&sb, ",\n  \"device\": ");
	pro7_sb_put_json_escaped(&sb, PRO7_PREWARM_DEVICE);
	pro7_sb_puts(&sb, ",\n  \"soc\": ");
	pro7_sb_put_json_escaped(&sb, PRO7_PREWARM_SOC);
	pro7_sb_puts(&sb, ",\n  \"dry_run\": ");
	pro7_sb_put_bool(&sb, rep->dry_run);

	/* GPU / RedwoodMali block */
	pro7_sb_puts(&sb, ",\n  \"gpu\": {\n");
	pro7_sb_puts(&sb, "    \"name\": ");
	pro7_sb_put_json_escaped(&sb, PRO7_PREWARM_GPU_NAME);
	pro7_sb_puts(&sb, ",\n    \"pan_arch\": ");
	pro7_sb_put_u64(&sb, PRO7_MALI_PAN_ARCH);
	pro7_sb_puts(&sb, ",\n    \"expected_gpu_id\": \"0x0880\"");
	pro7_sb_puts(&sb, ",\n    \"iokit_loaded\": ");
	pro7_sb_put_bool(&sb, rep->mali.iokit_loaded);
	pro7_sb_puts(&sb, ",\n    \"redwood_mali_present\": ");
	pro7_sb_put_bool(&sb, rep->mali.service_present);
	pro7_sb_puts(&sb, ",\n    \"get_param_ok\": ");
	pro7_sb_put_bool(&sb, rep->mali.get_param_ok);
	pro7_sb_puts(&sb, ",\n    \"gpu_id_hex\": \"");
	pro7_sb_put_hex64(&sb, rep->mali.gpu_id, 4U);
	pro7_sb_puts(&sb, "\",\n    \"gpu_id_dec\": ");
	pro7_sb_put_u64(&sb, rep->mali.gpu_id);
	pro7_sb_puts(&sb, ",\n    \"gpu_id_matches_0880\": ");
	pro7_sb_put_bool(&sb, rep->mali.gpu_id_matches_0880);
	pro7_sb_puts(&sb, ",\n    \"shader_present_hex\": \"");
	pro7_sb_put_hex64(&sb, rep->mali.shader_present, 1U);
	pro7_sb_puts(&sb, "\"\n  }");

	/* OSMesa block */
	pro7_sb_puts(&sb, ",\n  \"osmesa\": {\n");
	pro7_sb_puts(&sb, "    \"loaded\": ");
	pro7_sb_put_bool(&sb, rep->osmesa.loaded);
	pro7_sb_puts(&sb, ",\n    \"context_created\": ");
	pro7_sb_put_bool(&sb, rep->osmesa.context_created);
	pro7_sb_puts(&sb, ",\n    \"has_rwa_finish\": ");
	pro7_sb_put_bool(&sb, rep->osmesa.has_rwa_finish);
	pro7_sb_puts(&sb, ",\n    \"lib_path\": ");
	pro7_sb_put_json_escaped(&sb, rep->osmesa.lib_path);
	pro7_sb_puts(&sb, ",\n    \"gl_vendor\": ");
	pro7_sb_put_json_escaped(&sb, rep->osmesa.gl_vendor);
	pro7_sb_puts(&sb, ",\n    \"gl_renderer\": ");
	pro7_sb_put_json_escaped(&sb, rep->osmesa.gl_renderer);
	pro7_sb_puts(&sb, ",\n    \"gl_version\": ");
	pro7_sb_put_json_escaped(&sb, rep->osmesa.gl_version);
	pro7_sb_puts(&sb, "\n  }");

	/* Summary block */
	pro7_sb_puts(&sb, ",\n  \"summary\": {\n");
	pro7_sb_puts(&sb, "    \"overall\": ");
	pro7_sb_put_json_escaped(&sb, pro7_verdict_str(rep->overall_verdict));
	pro7_sb_puts(&sb, ",\n    \"corpus_total\": ");
	pro7_sb_put_u64(&sb, PRO7_PREWARM_SHADER_COUNT);
	pro7_sb_puts(&sb, ",\n    \"attempted\": ");
	pro7_sb_put_u64(&sb, rep->attempted_count);
	pro7_sb_puts(&sb, ",\n    \"pass\": ");
	pro7_sb_put_u64(&sb, rep->pass_count);
	pro7_sb_puts(&sb, ",\n    \"warn\": ");
	pro7_sb_put_u64(&sb, rep->warn_count);
	pro7_sb_puts(&sb, ",\n    \"fail\": ");
	pro7_sb_put_u64(&sb, rep->fail_count);
	pro7_sb_puts(&sb, ",\n    \"skip\": ");
	pro7_sb_put_u64(&sb, rep->skip_count);
	pro7_sb_puts(&sb, ",\n    \"total_compile_us\": ");
	pro7_sb_put_u64(&sb, rep->total_compile_us);
	pro7_sb_puts(&sb, ",\n    \"total_link_us\": ");
	pro7_sb_put_u64(&sb, rep->total_link_us);
	pro7_sb_puts(&sb, ",\n    \"total_draw_us\": ");
	pro7_sb_put_u64(&sb, rep->total_draw_us);
	pro7_sb_puts(&sb, ",\n    \"total_elapsed_us\": ");
	pro7_sb_put_u64(&sb, rep->total_elapsed_us);
	pro7_sb_puts(&sb, ",\n    \"max_shader_us\": ");
	pro7_sb_put_u64(&sb, rep->max_shader_us);
	pro7_sb_puts(&sb, ",\n    \"slowest_shader\": ");
	pro7_sb_put_json_escaped(&sb, PRO7_PREWARM_SHADERS[rep->slowest_shader_idx].key);
	pro7_sb_puts(&sb, ",\n    \"budget_pass_ms\": ");
	pro7_sb_put_u64(&sb, PRO7_PREWARM_TOTAL_PASS_MS);
	pro7_sb_puts(&sb, ",\n    \"budget_warn_ms\": ");
	pro7_sb_put_u64(&sb, PRO7_PREWARM_TOTAL_WARN_MS);
	pro7_sb_puts(&sb, ",\n    \"budget_fail_ms\": ");
	pro7_sb_put_u64(&sb, PRO7_PREWARM_TOTAL_FAIL_MS);
	pro7_sb_puts(&sb, "\n  }");

	/* Shaders array */
	pro7_sb_puts(&sb, ",\n  \"shaders\": [\n");
	for (i = 0U; i < PRO7_PREWARM_SHADER_COUNT; i++) {
		const pro7_shader_archetype_t *arch = &PRO7_PREWARM_SHADERS[i];
		const pro7_shader_run_result_t *r = &rep->shaders[i];

		pro7_sb_puts(&sb, "    {\n");
		pro7_sb_puts(&sb, "      \"id\": ");
		pro7_sb_put_u64(&sb, arch->id);
		pro7_sb_puts(&sb, ",\n      \"key\": ");
		pro7_sb_put_json_escaped(&sb, arch->key);
		pro7_sb_puts(&sb, ",\n      \"name\": ");
		pro7_sb_put_json_escaped(&sb, arch->name);
		pro7_sb_puts(&sb, ",\n      \"category\": ");
		pro7_sb_put_json_escaped(&sb, arch->category);
		pro7_sb_puts(&sb, ",\n      \"verdict\": ");
		pro7_sb_put_json_escaped(&sb, pro7_verdict_str(r->verdict));
		pro7_sb_puts(&sb, ",\n      \"executed\": ");
		pro7_sb_put_bool(&sb, r->executed);
		pro7_sb_puts(&sb, ",\n      \"glsl_valid\": ");
		pro7_sb_put_bool(&sb, r->glsl_valid);
		pro7_sb_puts(&sb, ",\n      \"glsl_error_mask\": ");
		pro7_sb_put_u64(&sb, r->glsl_error_mask);
		pro7_sb_puts(&sb, ",\n      \"compile_vs_ok\": ");
		pro7_sb_put_bool(&sb, r->compile_vs_ok);
		pro7_sb_puts(&sb, ",\n      \"compile_fs_ok\": ");
		pro7_sb_put_bool(&sb, r->compile_fs_ok);
		pro7_sb_puts(&sb, ",\n      \"link_ok\": ");
		pro7_sb_put_bool(&sb, r->link_ok);
		pro7_sb_puts(&sb, ",\n      \"draw_ok\": ");
		pro7_sb_put_bool(&sb, r->draw_ok);
		pro7_sb_puts(&sb, ",\n      \"compile_vs_us\": ");
		pro7_sb_put_u64(&sb, r->compile_vs_us);
		pro7_sb_puts(&sb, ",\n      \"compile_fs_us\": ");
		pro7_sb_put_u64(&sb, r->compile_fs_us);
		pro7_sb_puts(&sb, ",\n      \"link_us\": ");
		pro7_sb_put_u64(&sb, r->link_us);
		pro7_sb_puts(&sb, ",\n      \"draw_finish_us\": ");
		pro7_sb_put_u64(&sb, r->draw_finish_us);
		pro7_sb_puts(&sb, ",\n      \"total_us\": ");
		pro7_sb_put_u64(&sb, r->total_us);
		pro7_sb_puts(&sb, ",\n      \"nonzero_pixels\": ");
		pro7_sb_put_u64(&sb, r->nonzero_pixels);
		pro7_sb_puts(&sb, ",\n      \"total_pixels\": ");
		pro7_sb_put_u64(&sb, r->total_pixels);
		pro7_sb_puts(&sb, ",\n      \"center_rgba\": [");
		pro7_sb_put_u64(&sb, r->center_rgba[0]);
		pro7_sb_puts(&sb, ", ");
		pro7_sb_put_u64(&sb, r->center_rgba[1]);
		pro7_sb_puts(&sb, ", ");
		pro7_sb_put_u64(&sb, r->center_rgba[2]);
		pro7_sb_puts(&sb, ", ");
		pro7_sb_put_u64(&sb, r->center_rgba[3]);
		pro7_sb_puts(&sb, "],\n      \"error\": ");
		pro7_sb_put_json_escaped(&sb, r->error_msg);
		pro7_sb_puts(&sb, "\n    }");
		if (i + 1U < PRO7_PREWARM_SHADER_COUNT) {
			pro7_sb_putc(&sb, ',');
		}
		pro7_sb_putc(&sb, '\n');
	}
	pro7_sb_puts(&sb, "  ]\n}\n");

	if (out_len != NULL) {
		*out_len = sb.len;
	}
	return !sb.truncated;
}

static inline bool
pro7_prewarm_format_text(const pro7_prewarm_report_t *rep,
                         char *buf,
                         size_t cap,
                         size_t *out_len)
{
	pro7_sbuf_t sb;
	uint32_t i;

	if (rep == NULL || buf == NULL || cap == 0U) {
		return false;
	}
	pro7_sb_init(&sb, buf, cap);

	pro7_sb_puts(&sb, "=== Meizu PRO 7 Panfrost Midgard v5 Shader Pre-Warmer (v");
	pro7_sb_puts(&sb, PRO7_PREWARM_TOOL_VERSION);
	pro7_sb_puts(&sb, ") ===\n");
	pro7_sb_puts(&sb, "Target  : ");
	pro7_sb_puts(&sb, PRO7_PREWARM_DEVICE);
	pro7_sb_puts(&sb, " | ");
	pro7_sb_puts(&sb, PRO7_PREWARM_GPU_NAME);
	pro7_sb_puts(&sb, "\nMode    : ");
	pro7_sb_puts(&sb, rep->dry_run ? "DRY-RUN (no GPU required)" : "LIVE (OSMesa + RedwoodMali)");
	pro7_sb_puts(&sb, "\nGPU     : RedwoodMali=");
	pro7_sb_puts(&sb, rep->mali.service_present ? "ONLINE" : "ABSENT");
	pro7_sb_puts(&sb, " GPU_ID=");
	pro7_sb_put_hex64(&sb, rep->mali.gpu_id, 4U);
	pro7_sb_puts(&sb, " SHADER_PRESENT=");
	pro7_sb_put_hex64(&sb, rep->mali.shader_present, 1U);
	pro7_sb_puts(&sb, "\nOSMesa  : loaded=");
	pro7_sb_put_bool(&sb, rep->osmesa.loaded);
	pro7_sb_puts(&sb, " rwa_finish=");
	pro7_sb_put_bool(&sb, rep->osmesa.has_rwa_finish);
	pro7_sb_puts(&sb, " renderer=");
	pro7_sb_puts(&sb, rep->osmesa.gl_renderer[0] ? rep->osmesa.gl_renderer : "none");
	pro7_sb_puts(&sb, "\nSummary : OVERALL=");
	pro7_sb_puts(&sb, pro7_verdict_str(rep->overall_verdict));
	pro7_sb_puts(&sb, " PASS=");
	pro7_sb_put_u64(&sb, rep->pass_count);
	pro7_sb_puts(&sb, " WARN=");
	pro7_sb_put_u64(&sb, rep->warn_count);
	pro7_sb_puts(&sb, " FAIL=");
	pro7_sb_put_u64(&sb, rep->fail_count);
	pro7_sb_puts(&sb, " SKIP=");
	pro7_sb_put_u64(&sb, rep->skip_count);
	pro7_sb_puts(&sb, " total_us=");
	pro7_sb_put_u64(&sb, rep->total_elapsed_us);
	pro7_sb_puts(&sb, "\n--------------------------------------------------------------------------------\n");

	for (i = 0U; i < PRO7_PREWARM_SHADER_COUNT; i++) {
		const pro7_shader_archetype_t *arch = &PRO7_PREWARM_SHADERS[i];
		const pro7_shader_run_result_t *r = &rep->shaders[i];

		pro7_sb_puts(&sb, "[");
		pro7_sb_put_u64(&sb, i + 1U);
		pro7_sb_puts(&sb, "] ");
		pro7_sb_puts(&sb, pro7_verdict_str(r->verdict));
		pro7_sb_puts(&sb, "  ");
		pro7_sb_puts(&sb, arch->key);
		pro7_sb_puts(&sb, "  total_us=");
		pro7_sb_put_u64(&sb, r->total_us);
		pro7_sb_puts(&sb, "  nz_px=");
		pro7_sb_put_u64(&sb, r->nonzero_pixels);
		pro7_sb_puts(&sb, "/");
		pro7_sb_put_u64(&sb, r->total_pixels);
		if (r->error_msg[0] != '\0') {
			pro7_sb_puts(&sb, "  err=");
			pro7_sb_puts(&sb, r->error_msg);
		}
		pro7_sb_putc(&sb, '\n');
	}
	pro7_sb_puts(&sb, "--------------------------------------------------------------------------------\n");

	if (out_len != NULL) {
		*out_len = sb.len;
	}
	return !sb.truncated;
}

/* =========================================================================
 * 9. Staged Boot-Arg Preset Invariant Checker (Freestanding)
 * ========================================================================= */

typedef struct pro7_bootargs_parsed {
	bool has_vayu_ruca_scoped;
	uint32_t vayu_ruca_scoped;
	bool has_meizu_clks_fix;
	uint32_t meizu_clks_fix;
	bool has_meizu_mali;
	uint32_t meizu_mali;
	bool has_meizu_mali_sync;
	uint32_t meizu_mali_sync;
	bool has_rwm_async;
	uint32_t rwm_async;
	bool has_rwm_finish;
	uint32_t rwm_finish;
	bool has_pro7_a53_fast_blur;
	uint32_t pro7_a53_fast_blur;
	bool has_meizu_a53_tune;
	uint32_t meizu_a53_tune;
	bool has_meizu_vcodec;
	uint32_t meizu_vcodec;
	bool has_meizu_emmc_ro;
	uint32_t meizu_emmc_ro;
	bool has_meizu_cam;
	uint32_t meizu_cam;
	bool has_meizu_ccci;
	uint32_t meizu_ccci;
	uint32_t token_count;
} pro7_bootargs_parsed_t;

static inline bool
pro7_parse_u32_slice(const char *s, size_t len, uint32_t *out)
{
	size_t i;
	uint32_t v = 0U;
	if (s == NULL || len == 0U || out == NULL) {
		return false;
	}
	for (i = 0U; i < len; i++) {
		if (s[i] < '0' || s[i] > '9') {
			return false;
		}
		if (v > 429496729U) {
			return false;
		}
		v = v * 10U + (uint32_t)(s[i] - '0');
	}
	*out = v;
	return true;
}

static inline void
pro7_parse_bootargs_str(const char *cmdline, pro7_bootargs_parsed_t *out)
{
	size_t i = 0U;
	if (out == NULL) {
		return;
	}
	out->has_vayu_ruca_scoped = false;
	out->vayu_ruca_scoped = 0U;
	out->has_meizu_clks_fix = false;
	out->meizu_clks_fix = 0U;
	out->has_meizu_mali = false;
	out->meizu_mali = 0U;
	out->has_meizu_mali_sync = false;
	out->meizu_mali_sync = 0U;
	out->has_rwm_async = false;
	out->rwm_async = 0U;
	out->has_rwm_finish = false;
	out->rwm_finish = 0U;
	out->has_pro7_a53_fast_blur = false;
	out->pro7_a53_fast_blur = 0U;
	out->has_meizu_a53_tune = false;
	out->meizu_a53_tune = 0U;
	out->has_meizu_vcodec = false;
	out->meizu_vcodec = 0U;
	out->has_meizu_emmc_ro = false;
	out->meizu_emmc_ro = 0U;
	out->has_meizu_cam = false;
	out->meizu_cam = 0U;
	out->has_meizu_ccci = false;
	out->meizu_ccci = 0U;
	out->token_count = 0U;

	if (cmdline == NULL) {
		return;
	}

	while (cmdline[i] != '\0') {
		size_t start;
		size_t end;
		size_t eq;
		while (pro7_pw_is_space(cmdline[i])) {
			i++;
		}
		if (cmdline[i] == '\0') {
			break;
		}
		start = i;
		eq = 0U;
		while (cmdline[i] != '\0' && !pro7_pw_is_space(cmdline[i])) {
			if (cmdline[i] == '=' && eq == 0U) {
				eq = i;
			}
			i++;
		}
		end = i;
		out->token_count++;

		if (eq > start && eq + 1U < end) {
			const char *k = &cmdline[start];
			size_t klen = eq - start;
			const char *v = &cmdline[eq + 1U];
			size_t vlen = end - (eq + 1U);
			uint32_t num = 0U;
			if (!pro7_parse_u32_slice(v, vlen, &num)) {
				continue;
			}
			if (klen == 16U && pro7_pw_strneq(k, "vayu_ruca_scoped", 16U)) {
				out->has_vayu_ruca_scoped = true;
				out->vayu_ruca_scoped = num;
			} else if (klen == 14U && pro7_pw_strneq(k, "meizu_clks_fix", 14U)) {
				out->has_meizu_clks_fix = true;
				out->meizu_clks_fix = num;
			} else if (klen == 10U && pro7_pw_strneq(k, "meizu_mali", 10U)) {
				out->has_meizu_mali = true;
				out->meizu_mali = num;
			} else if (klen == 15U && pro7_pw_strneq(k, "meizu_mali_sync", 15U)) {
				out->has_meizu_mali_sync = true;
				out->meizu_mali_sync = num;
			} else if (klen == 9U && pro7_pw_strneq(k, "rwm_async", 9U)) {
				out->has_rwm_async = true;
				out->rwm_async = num;
			} else if (klen == 10U && pro7_pw_strneq(k, "rwm_finish", 10U)) {
				out->has_rwm_finish = true;
				out->rwm_finish = num;
			} else if (klen == 18U && pro7_pw_strneq(k, "pro7_a53_fast_blur", 18U)) {
				out->has_pro7_a53_fast_blur = true;
				out->pro7_a53_fast_blur = num;
			} else if (klen == 14U && pro7_pw_strneq(k, "meizu_a53_tune", 14U)) {
				out->has_meizu_a53_tune = true;
				out->meizu_a53_tune = num;
			} else if (klen == 12U && pro7_pw_strneq(k, "meizu_vcodec", 12U)) {
				out->has_meizu_vcodec = true;
				out->meizu_vcodec = num;
			} else if (klen == 13U && pro7_pw_strneq(k, "meizu_emmc_ro", 13U)) {
				out->has_meizu_emmc_ro = true;
				out->meizu_emmc_ro = num;
			} else if (klen == 9U && pro7_pw_strneq(k, "meizu_cam", 9U)) {
				out->has_meizu_cam = true;
				out->meizu_cam = num;
			} else if (klen == 10U && pro7_pw_strneq(k, "meizu_ccci", 10U)) {
				out->has_meizu_ccci = true;
				out->meizu_ccci = num;
			}
		}
	}
}

/* Validate mandatory PRO 7 safety invariants for stage 1..6. */
static inline bool
pro7_preset_validate_stage_bootargs(uint32_t stage, const char *cmdline)
{
	pro7_bootargs_parsed_t p;
	if (stage < 1U || stage > 6U || cmdline == NULL) {
		return false;
	}
	pro7_parse_bootargs_str(cmdline, &p);

	/* Every stage must keep eMMC read-only (RAM-COW) */
	if (!p.has_meizu_emmc_ro || p.meizu_emmc_ro != 1U) {
		return false;
	}

	/* Stage 1: zero MMIO hardware writes */
	if (stage == 1U) {
		if (p.has_meizu_clks_fix && p.meizu_clks_fix != 0U) {
			return false;
		}
		if (p.has_meizu_mali && p.meizu_mali != 0U) {
			return false;
		}
		return true;
	}

	/* Stage >= 2: clock-gate & bus-protect pre-flight required */
	if (!p.has_meizu_clks_fix || p.meizu_clks_fix != 1U) {
		return false;
	}

	/* Stage >= 3 (SpringBoard): strict RUCA=2 + A53 fluency & fast blur */
	if (stage >= 3U) {
		if (!p.has_vayu_ruca_scoped || p.vayu_ruca_scoped != 2U) {
			return false;
		}
		if (!p.has_meizu_a53_tune || p.meizu_a53_tune != 1U) {
			return false;
		}
		if (!p.has_pro7_a53_fast_blur || p.pro7_a53_fast_blur != 1U) {
			return false;
		}
	}

	/* Stage >= 4 (Panfrost Mali-T880): mandatory synchronous fence invariants */
	if (stage >= 4U) {
		if (!p.has_meizu_mali || p.meizu_mali != 1U) {
			return false;
		}
		if (!p.has_meizu_mali_sync || p.meizu_mali_sync != 1U) {
			return false;
		}
		if (!p.has_rwm_async || p.rwm_async != 0U) {
			return false;
		}
		if (!p.has_rwm_finish || p.rwm_finish != 1U) {
			return false;
		}
	} else {
		/* Stages 2..3 must keep Mali off */
		if (p.has_meizu_mali && p.meizu_mali != 0U) {
			return false;
		}
	}

	/* Stage >= 5: HW video codec enabled */
	if (stage >= 5U) {
		if (!p.has_meizu_vcodec || p.meizu_vcodec != 1U) {
			return false;
		}
	} else {
		if (p.has_meizu_vcodec && p.meizu_vcodec != 0U) {
			return false;
		}
	}

	/* Safety invariant across all 6 presets: cam & cellular remain 0 unless single-var run */
	if ((p.has_meizu_cam && p.meizu_cam != 0U) ||
	    (p.has_meizu_ccci && p.meizu_ccci != 0U)) {
		return false;
	}

	return true;
}

#ifdef __cplusplus
}
#endif

#endif /* PRO7_PANFROST_PREWARM_LOGIC_H */
