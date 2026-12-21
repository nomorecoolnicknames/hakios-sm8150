/*
 * pro7_panfrost_sb_prewarm.c — Native iOS 16.5 ARMv8.0-A Panfrost Midgard v5
 * (Mali-T880 MP2, GPU_ID=0x0880) SpringBoard & Video Shader Pre-Warmer and
 * Live GPU Verifier (`/redwood/bin/pro7_panfrost_sb_prewarm`).
 *
 * Key Architecture Guarantees:
 *   - Links ONLY `/usr/lib/libSystem.B.dylib` (ZERO compile-time Mesa, GL,
 *     or private IOKit framework dependencies).
 *   - Dynamically loads `/redwood/lib/libOSMesa.8.dylib` via `dlopen`/`dlsym`,
 *     creates an offscreen 64x64 RGBA8 OSMesa context, compiles & links all 8
 *     SpringBoard/CoreAnimation/Video GLSL ES 1.00 shader archetypes, runs 1x
 *     64x64 draw + `glFinish()` (+ `rwa_finish()` if exported) per program,
 *     and verifies non-zero pixel writeback to prime the Midgard v5 compiler.
 *   - Dynamically probes `RedwoodMali` IOKit service (`kPanfrostGetParam` = 0x44,
 *     verifying `GPU_PROD_ID == 0x0880` and `SHADER_PRESENT == 0x3`) if present.
 *   - Supports `--dry-run --json` on both host Linux and target iOS without GPU.
 */

#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#include <mach/mach.h>
#endif

#include <dlfcn.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "pro7_panfrost_prewarm_logic.h"

/* =========================================================================
 * 1. Minimal Standard Khronos GLES2 & Mesa OSMesa ABI Definitions
 *    (Zero compile-time Mesa/GL headers required)
 * ========================================================================= */

typedef unsigned int   gl_enum_t;
typedef unsigned char  gl_boolean_t;
typedef unsigned int   gl_bitfield_t;
typedef int            gl_int_t;
typedef unsigned int   gl_uint_t;
typedef int            gl_sizei_t;
typedef float          gl_float_t;
typedef char           gl_char_t;
typedef void          *osmesa_ctx_t;

enum {
	P7_GL_NO_ERROR              = 0x0000U,
	P7_GL_TRIANGLE_STRIP        = 0x0005U,
	P7_GL_DEPTH_TEST            = 0x0B71U,
	P7_GL_BLEND                 = 0x0BE2U,
	P7_GL_CULL_FACE             = 0x0B44U,
	P7_GL_TEXTURE_2D            = 0x0DE1U,
	P7_GL_UNSIGNED_BYTE         = 0x1401U,
	P7_GL_FLOAT                 = 0x1406U,
	P7_GL_RGBA                  = 0x1908U,
	P7_OSMESA_RGBA              = 0x1908U,
	P7_GL_VENDOR                = 0x1F00U,
	P7_GL_RENDERER              = 0x1F01U,
	P7_GL_VERSION               = 0x1F02U,
	P7_GL_LINEAR                = 0x2601U,
	P7_GL_TEXTURE_MAG_FILTER    = 0x2800U,
	P7_GL_TEXTURE_MIN_FILTER    = 0x2801U,
	P7_GL_TEXTURE_WRAP_S        = 0x2802U,
	P7_GL_TEXTURE_WRAP_T        = 0x2803U,
	P7_GL_COLOR_BUFFER_BIT      = 0x4000U,
	P7_GL_CLAMP_TO_EDGE         = 0x812FU,
	P7_GL_TEXTURE0              = 0x84C0U,
	P7_GL_TEXTURE1              = 0x84C1U,
	P7_GL_FRAGMENT_SHADER       = 0x8B30U,
	P7_GL_VERTEX_SHADER         = 0x8B31U,
	P7_GL_COMPILE_STATUS        = 0x8B81U,
	P7_GL_LINK_STATUS           = 0x8B82U
};

/* RedwoodMali IOKit GET_PARAM ABI (matches mtk_mali_t880_iokit_glue.h) */
enum {
	P7_MALI_SEL_GET_PARAM       = 0x44U,
	P7_MALI_PARAM_GPU_PROD_ID   = 0U,
	P7_MALI_PARAM_GPU_REVISION  = 1U,
	P7_MALI_PARAM_SHADER_PRES   = 2U
};

struct p7_drm_panfrost_get_param {
	uint32_t param;
	uint32_t pad;
	uint64_t value;
};

/* Function pointer table resolved dynamically from libOSMesa.8.dylib */
typedef osmesa_ctx_t  (*pfn_osmesa_create_ext_t)(gl_enum_t, gl_int_t, gl_int_t, gl_int_t, osmesa_ctx_t);
typedef osmesa_ctx_t  (*pfn_osmesa_create_t)(gl_enum_t, osmesa_ctx_t);
typedef gl_boolean_t  (*pfn_osmesa_make_current_t)(osmesa_ctx_t, void *, gl_enum_t, gl_sizei_t, gl_sizei_t);
typedef void          (*pfn_osmesa_destroy_t)(osmesa_ctx_t);
typedef void         *(*pfn_osmesa_get_proc_t)(const char *);
typedef void          (*pfn_rwa_finish_t)(void);

typedef const unsigned char *(*pfn_gl_get_string_t)(gl_enum_t);
typedef gl_enum_t     (*pfn_gl_get_error_t)(void);
typedef void          (*pfn_gl_viewport_t)(gl_int_t, gl_int_t, gl_sizei_t, gl_sizei_t);
typedef void          (*pfn_gl_clear_color_t)(gl_float_t, gl_float_t, gl_float_t, gl_float_t);
typedef void          (*pfn_gl_clear_t)(gl_bitfield_t);
typedef void          (*pfn_gl_disable_t)(gl_enum_t);
typedef void          (*pfn_gl_finish_t)(void);
typedef gl_uint_t     (*pfn_gl_create_shader_t)(gl_enum_t);
typedef void          (*pfn_gl_shader_source_t)(gl_uint_t, gl_sizei_t, const gl_char_t *const *, const gl_int_t *);
typedef void          (*pfn_gl_compile_shader_t)(gl_uint_t);
typedef void          (*pfn_gl_get_shader_iv_t)(gl_uint_t, gl_enum_t, gl_int_t *);
typedef void          (*pfn_gl_get_shader_log_t)(gl_uint_t, gl_sizei_t, gl_sizei_t *, gl_char_t *);
typedef void          (*pfn_gl_delete_shader_t)(gl_uint_t);
typedef gl_uint_t     (*pfn_gl_create_program_t)(void);
typedef void          (*pfn_gl_attach_shader_t)(gl_uint_t, gl_uint_t);
typedef void          (*pfn_gl_bind_attrib_t)(gl_uint_t, gl_uint_t, const gl_char_t *);
typedef void          (*pfn_gl_link_program_t)(gl_uint_t);
typedef void          (*pfn_gl_get_program_iv_t)(gl_uint_t, gl_enum_t, gl_int_t *);
typedef void          (*pfn_gl_get_program_log_t)(gl_uint_t, gl_sizei_t, gl_sizei_t *, gl_char_t *);
typedef void          (*pfn_gl_use_program_t)(gl_uint_t);
typedef void          (*pfn_gl_delete_program_t)(gl_uint_t);
typedef gl_int_t      (*pfn_gl_get_uniform_loc_t)(gl_uint_t, const gl_char_t *);
typedef void          (*pfn_gl_uniform1f_t)(gl_int_t, gl_float_t);
typedef void          (*pfn_gl_uniform1i_t)(gl_int_t, gl_int_t);
typedef void          (*pfn_gl_uniform3fv_t)(gl_int_t, gl_sizei_t, const gl_float_t *);
typedef void          (*pfn_gl_uniform4fv_t)(gl_int_t, gl_sizei_t, const gl_float_t *);
typedef void          (*pfn_gl_uniform_mat3fv_t)(gl_int_t, gl_sizei_t, gl_boolean_t, const gl_float_t *);
typedef void          (*pfn_gl_uniform_mat4fv_t)(gl_int_t, gl_sizei_t, gl_boolean_t, const gl_float_t *);
typedef void          (*pfn_gl_gen_textures_t)(gl_sizei_t, gl_uint_t *);
typedef void          (*pfn_gl_bind_texture_t)(gl_enum_t, gl_uint_t);
typedef void          (*pfn_gl_tex_param_i_t)(gl_enum_t, gl_enum_t, gl_int_t);
typedef void          (*pfn_gl_tex_image_2d_t)(gl_enum_t, gl_int_t, gl_int_t, gl_sizei_t, gl_sizei_t, gl_int_t, gl_enum_t, gl_enum_t, const void *);
typedef void          (*pfn_gl_active_texture_t)(gl_enum_t);
typedef void          (*pfn_gl_delete_textures_t)(gl_sizei_t, const gl_uint_t *);
typedef void          (*pfn_gl_enable_va_t)(gl_uint_t);
typedef void          (*pfn_gl_disable_va_t)(gl_uint_t);
typedef void          (*pfn_gl_va_pointer_t)(gl_uint_t, gl_int_t, gl_enum_t, gl_boolean_t, gl_sizei_t, const void *);
typedef void          (*pfn_gl_draw_arrays_t)(gl_enum_t, gl_int_t, gl_sizei_t);

typedef struct gl_dispatch {
	void                     *dl;
	pfn_osmesa_create_ext_t   osmesa_create_ext;
	pfn_osmesa_create_t       osmesa_create;
	pfn_osmesa_make_current_t osmesa_make_current;
	pfn_osmesa_destroy_t      osmesa_destroy;
	pfn_osmesa_get_proc_t     osmesa_get_proc;
	pfn_rwa_finish_t          rwa_finish;

	pfn_gl_get_string_t       glGetString;
	pfn_gl_get_error_t        glGetError;
	pfn_gl_viewport_t         glViewport;
	pfn_gl_clear_color_t      glClearColor;
	pfn_gl_clear_t            glClear;
	pfn_gl_disable_t          glDisable;
	pfn_gl_finish_t           glFinish;
	pfn_gl_create_shader_t    glCreateShader;
	pfn_gl_shader_source_t    glShaderSource;
	pfn_gl_compile_shader_t   glCompileShader;
	pfn_gl_get_shader_iv_t    glGetShaderiv;
	pfn_gl_get_shader_log_t   glGetShaderInfoLog;
	pfn_gl_delete_shader_t    glDeleteShader;
	pfn_gl_create_program_t   glCreateProgram;
	pfn_gl_attach_shader_t    glAttachShader;
	pfn_gl_bind_attrib_t      glBindAttribLocation;
	pfn_gl_link_program_t     glLinkProgram;
	pfn_gl_get_program_iv_t   glGetProgramiv;
	pfn_gl_get_program_log_t  glGetProgramInfoLog;
	pfn_gl_use_program_t      glUseProgram;
	pfn_gl_delete_program_t   glDeleteProgram;
	pfn_gl_get_uniform_loc_t  glGetUniformLocation;
	pfn_gl_uniform1f_t        glUniform1f;
	pfn_gl_uniform1i_t        glUniform1i;
	pfn_gl_uniform3fv_t       glUniform3fv;
	pfn_gl_uniform4fv_t       glUniform4fv;
	pfn_gl_uniform_mat3fv_t   glUniformMatrix3fv;
	pfn_gl_uniform_mat4fv_t   glUniformMatrix4fv;
	pfn_gl_gen_textures_t     glGenTextures;
	pfn_gl_bind_texture_t     glBindTexture;
	pfn_gl_tex_param_i_t      glTexParameteri;
	pfn_gl_tex_image_2d_t     glTexImage2D;
	pfn_gl_active_texture_t   glActiveTexture;
	pfn_gl_delete_textures_t  glDeleteTextures;
	pfn_gl_enable_va_t        glEnableVertexAttribArray;
	pfn_gl_disable_va_t       glDisableVertexAttribArray;
	pfn_gl_va_pointer_t       glVertexAttribPointer;
	pfn_gl_draw_arrays_t      glDrawArrays;
} gl_dispatch_t;

/* =========================================================================
 * 2. Monotonic Clock Helper
 * ========================================================================= */

static uint64_t
now_us(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
		return 0ULL;
	}
	return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

/* =========================================================================
 * 3. Dynamic Symbol Resolution Helper (-Wpedantic Clean)
 * ========================================================================= */

static void *
resolve_gl_sym(void *dl, pfn_osmesa_get_proc_t get_proc, const char *name)
{
	void *sym = dlsym(dl, name);
	if (sym == NULL && get_proc != NULL) {
		sym = get_proc(name);
	}
	return sym;
}

#define LOAD_SYM(dst, dl, gp, name)                                     \
	do {                                                            \
		void *sym_ = resolve_gl_sym((dl), (gp), (name));        \
		memcpy(&(dst), &sym_, sizeof(sym_));                    \
	} while (0)

static bool
load_osmesa_dispatch(const char *lib_path, gl_dispatch_t *g, pro7_osmesa_probe_info_t *info)
{
	memset(g, 0, sizeof(*g));
	pro7_pw_copy_str(info->lib_path, sizeof(info->lib_path), lib_path);

	g->dl = dlopen(lib_path, RTLD_LAZY);
	if (g->dl == NULL) {
		return false;
	}
	info->loaded = true;

	LOAD_SYM(g->osmesa_get_proc,     g->dl, NULL, "OSMesaGetProcAddress");
	LOAD_SYM(g->osmesa_create_ext,   g->dl, g->osmesa_get_proc, "OSMesaCreateContextExt");
	LOAD_SYM(g->osmesa_create,       g->dl, g->osmesa_get_proc, "OSMesaCreateContext");
	LOAD_SYM(g->osmesa_make_current, g->dl, g->osmesa_get_proc, "OSMesaMakeCurrent");
	LOAD_SYM(g->osmesa_destroy,      g->dl, g->osmesa_get_proc, "OSMesaDestroyContext");
	LOAD_SYM(g->rwa_finish,          g->dl, g->osmesa_get_proc, "rwa_finish");
	info->has_rwa_finish = (g->rwa_finish != NULL);

	LOAD_SYM(g->glGetString,               g->dl, g->osmesa_get_proc, "glGetString");
	LOAD_SYM(g->glGetError,                g->dl, g->osmesa_get_proc, "glGetError");
	LOAD_SYM(g->glViewport,                g->dl, g->osmesa_get_proc, "glViewport");
	LOAD_SYM(g->glClearColor,              g->dl, g->osmesa_get_proc, "glClearColor");
	LOAD_SYM(g->glClear,                   g->dl, g->osmesa_get_proc, "glClear");
	LOAD_SYM(g->glDisable,                 g->dl, g->osmesa_get_proc, "glDisable");
	LOAD_SYM(g->glFinish,                  g->dl, g->osmesa_get_proc, "glFinish");
	LOAD_SYM(g->glCreateShader,            g->dl, g->osmesa_get_proc, "glCreateShader");
	LOAD_SYM(g->glShaderSource,            g->dl, g->osmesa_get_proc, "glShaderSource");
	LOAD_SYM(g->glCompileShader,           g->dl, g->osmesa_get_proc, "glCompileShader");
	LOAD_SYM(g->glGetShaderiv,             g->dl, g->osmesa_get_proc, "glGetShaderiv");
	LOAD_SYM(g->glGetShaderInfoLog,        g->dl, g->osmesa_get_proc, "glGetShaderInfoLog");
	LOAD_SYM(g->glDeleteShader,            g->dl, g->osmesa_get_proc, "glDeleteShader");
	LOAD_SYM(g->glCreateProgram,           g->dl, g->osmesa_get_proc, "glCreateProgram");
	LOAD_SYM(g->glAttachShader,            g->dl, g->osmesa_get_proc, "glAttachShader");
	LOAD_SYM(g->glBindAttribLocation,      g->dl, g->osmesa_get_proc, "glBindAttribLocation");
	LOAD_SYM(g->glLinkProgram,             g->dl, g->osmesa_get_proc, "glLinkProgram");
	LOAD_SYM(g->glGetProgramiv,            g->dl, g->osmesa_get_proc, "glGetProgramiv");
	LOAD_SYM(g->glGetProgramInfoLog,       g->dl, g->osmesa_get_proc, "glGetProgramInfoLog");
	LOAD_SYM(g->glUseProgram,              g->dl, g->osmesa_get_proc, "glUseProgram");
	LOAD_SYM(g->glDeleteProgram,           g->dl, g->osmesa_get_proc, "glDeleteProgram");
	LOAD_SYM(g->glGetUniformLocation,      g->dl, g->osmesa_get_proc, "glGetUniformLocation");
	LOAD_SYM(g->glUniform1f,               g->dl, g->osmesa_get_proc, "glUniform1f");
	LOAD_SYM(g->glUniform1i,               g->dl, g->osmesa_get_proc, "glUniform1i");
	LOAD_SYM(g->glUniform3fv,              g->dl, g->osmesa_get_proc, "glUniform3fv");
	LOAD_SYM(g->glUniform4fv,              g->dl, g->osmesa_get_proc, "glUniform4fv");
	LOAD_SYM(g->glUniformMatrix3fv,        g->dl, g->osmesa_get_proc, "glUniformMatrix3fv");
	LOAD_SYM(g->glUniformMatrix4fv,        g->dl, g->osmesa_get_proc, "glUniformMatrix4fv");
	LOAD_SYM(g->glGenTextures,             g->dl, g->osmesa_get_proc, "glGenTextures");
	LOAD_SYM(g->glBindTexture,             g->dl, g->osmesa_get_proc, "glBindTexture");
	LOAD_SYM(g->glTexParameteri,           g->dl, g->osmesa_get_proc, "glTexParameteri");
	LOAD_SYM(g->glTexImage2D,              g->dl, g->osmesa_get_proc, "glTexImage2D");
	LOAD_SYM(g->glActiveTexture,           g->dl, g->osmesa_get_proc, "glActiveTexture");
	LOAD_SYM(g->glDeleteTextures,          g->dl, g->osmesa_get_proc, "glDeleteTextures");
	LOAD_SYM(g->glEnableVertexAttribArray, g->dl, g->osmesa_get_proc, "glEnableVertexAttribArray");
	LOAD_SYM(g->glDisableVertexAttribArray,g->dl, g->osmesa_get_proc, "glDisableVertexAttribArray");
	LOAD_SYM(g->glVertexAttribPointer,     g->dl, g->osmesa_get_proc, "glVertexAttribPointer");
	LOAD_SYM(g->glDrawArrays,              g->dl, g->osmesa_get_proc, "glDrawArrays");

	return (g->osmesa_create_ext != NULL || g->osmesa_create != NULL) &&
	       g->osmesa_make_current != NULL &&
	       g->osmesa_destroy != NULL &&
	       g->glViewport != NULL &&
	       g->glClearColor != NULL &&
	       g->glClear != NULL &&
	       g->glFinish != NULL &&
	       g->glCreateShader != NULL &&
	       g->glShaderSource != NULL &&
	       g->glCompileShader != NULL &&
	       g->glGetShaderiv != NULL &&
	       g->glDeleteShader != NULL &&
	       g->glCreateProgram != NULL &&
	       g->glAttachShader != NULL &&
	       g->glBindAttribLocation != NULL &&
	       g->glLinkProgram != NULL &&
	       g->glGetProgramiv != NULL &&
	       g->glUseProgram != NULL &&
	       g->glDeleteProgram != NULL &&
	       g->glGetUniformLocation != NULL &&
	       g->glEnableVertexAttribArray != NULL &&
	       g->glVertexAttribPointer != NULL &&
	       g->glDrawArrays != NULL;
}

/* =========================================================================
 * 4. RedwoodMali IOKit Probe (dlopen, ZERO Private IOKit Linkage)
 * ========================================================================= */

static void
probe_redwood_mali_iokit(pro7_mali_probe_info_t *out)
{
#ifdef __APPLE__
	typedef uint32_t io_obj_t;
	typedef void *(*fn_matching_t)(const char *);
	typedef io_obj_t (*fn_get_svc_t)(mach_port_t, void *);
	typedef kern_return_t (*fn_open_t)(io_obj_t, mach_port_t, uint32_t, io_obj_t *);
	typedef kern_return_t (*fn_call_struct_t)(io_obj_t, uint32_t, const void *, size_t, void *, size_t *);
	typedef kern_return_t (*fn_close_t)(io_obj_t);
	typedef kern_return_t (*fn_release_t)(io_obj_t);

	void *handle;
	void *sym;
	fn_matching_t    p_matching    = NULL;
	fn_get_svc_t     p_get_svc     = NULL;
	fn_open_t        p_open        = NULL;
	fn_call_struct_t p_call_struct = NULL;
	fn_close_t       p_close       = NULL;
	fn_release_t     p_release     = NULL;
	void *match_dict;
	io_obj_t svc = 0U;
	io_obj_t conn = 0U;

	handle = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_LAZY);
	if (handle == NULL) {
		return;
	}
	out->iokit_loaded = true;

	sym = dlsym(handle, "IOServiceMatching");            memcpy(&p_matching,    &sym, sizeof(sym));
	sym = dlsym(handle, "IOServiceGetMatchingService");  memcpy(&p_get_svc,     &sym, sizeof(sym));
	sym = dlsym(handle, "IOServiceOpen");                memcpy(&p_open,        &sym, sizeof(sym));
	sym = dlsym(handle, "IOConnectCallStructMethod");    memcpy(&p_call_struct, &sym, sizeof(sym));
	sym = dlsym(handle, "IOServiceClose");               memcpy(&p_close,       &sym, sizeof(sym));
	sym = dlsym(handle, "IOObjectRelease");              memcpy(&p_release,     &sym, sizeof(sym));

	if (p_matching == NULL || p_get_svc == NULL || p_open == NULL ||
	    p_call_struct == NULL || p_close == NULL || p_release == NULL) {
		(void)dlclose(handle);
		return;
	}

	match_dict = p_matching("RedwoodMali");
	if (match_dict == NULL) {
		(void)dlclose(handle);
		return;
	}
	svc = p_get_svc(0U /* kIOMainPortDefault */, match_dict);
	if (svc == 0U) {
		(void)dlclose(handle);
		return;
	}
	out->service_present = true;

	if (p_open(svc, mach_task_self(), 0U, &conn) == KERN_SUCCESS && conn != 0U) {
		struct p7_drm_panfrost_get_param req;
		struct p7_drm_panfrost_get_param resp;
		size_t resp_sz;

		memset(&req, 0, sizeof(req));
		memset(&resp, 0, sizeof(resp));
		req.param = P7_MALI_PARAM_GPU_PROD_ID;
		resp_sz = sizeof(resp);
		if (p_call_struct(conn, P7_MALI_SEL_GET_PARAM, &req, sizeof(req),
		                  &resp, &resp_sz) == KERN_SUCCESS &&
		    resp_sz >= sizeof(resp)) {
			out->get_param_ok = true;
			out->gpu_id = resp.value;
		}

		memset(&req, 0, sizeof(req));
		memset(&resp, 0, sizeof(resp));
		req.param = P7_MALI_PARAM_GPU_REVISION;
		resp_sz = sizeof(resp);
		if (p_call_struct(conn, P7_MALI_SEL_GET_PARAM, &req, sizeof(req),
		                  &resp, &resp_sz) == KERN_SUCCESS &&
		    resp_sz >= sizeof(resp)) {
			out->gpu_rev = resp.value;
		}

		memset(&req, 0, sizeof(req));
		memset(&resp, 0, sizeof(resp));
		req.param = P7_MALI_PARAM_SHADER_PRES;
		resp_sz = sizeof(resp);
		if (p_call_struct(conn, P7_MALI_SEL_GET_PARAM, &req, sizeof(req),
		                  &resp, &resp_sz) == KERN_SUCCESS &&
		    resp_sz >= sizeof(resp)) {
			out->shader_present = resp.value;
		}

		(void)p_close(conn);
	}
	(void)p_release(svc);
	(void)dlclose(handle);
#else
	(void)out;
#endif
}

/* =========================================================================
 * 5. Live OSMesa Pre-Warm Execution for All 8 Archetypes
 * ========================================================================= */

static void
bind_archetype_uniforms(const gl_dispatch_t *g, uint32_t id, gl_uint_t prog)
{
	static const gl_float_t IDENT4[16] = {
		1.0f, 0.0f, 0.0f, 0.0f,
		0.0f, 1.0f, 0.0f, 0.0f,
		0.0f, 0.0f, 1.0f, 0.0f,
		0.0f, 0.0f, 0.0f, 1.0f
	};
	static const gl_float_t UV_XFORM[4] = { 1.0f, 1.0f, 0.0f, 0.0f };
	/* BT.709 full-range ('420f') YUV -> RGB column-major 3x3 matrix */
	static const gl_float_t BT709_MAT3[9] = {
		1.0000f,  1.0000f,  1.0000f,
		0.0000f, -0.1873f,  1.8556f,
		1.5748f, -0.4681f,  0.0000f
	};
	static const gl_float_t YUV_OFF_420F[3] = { 0.0f, -0.5f, -0.5f };

	gl_int_t loc;

	loc = g->glGetUniformLocation(prog, "u_mvp");
	if (loc >= 0 && g->glUniformMatrix4fv != NULL) {
		g->glUniformMatrix4fv(loc, 1, 0U, IDENT4);
	}
	loc = g->glGetUniformLocation(prog, "u_uv_xform");
	if (loc >= 0 && g->glUniform4fv != NULL) {
		g->glUniform4fv(loc, 1, UV_XFORM);
	}

	switch (id) {
	case PRO7_SHADER_SOLID_RGBA: {
		static const gl_float_t COL[4] = { 0.20f, 0.55f, 0.95f, 1.0f };
		loc = g->glGetUniformLocation(prog, "u_color");
		if (loc >= 0 && g->glUniform4fv != NULL) {
			g->glUniform4fv(loc, 1, COL);
		}
		break;
	}
	case PRO7_SHADER_TEXTURED_QUAD: {
		loc = g->glGetUniformLocation(prog, "u_tex0");
		if (loc >= 0 && g->glUniform1i != NULL) {
			g->glUniform1i(loc, 0);
		}
		loc = g->glGetUniformLocation(prog, "u_opacity");
		if (loc >= 0 && g->glUniform1f != NULL) {
			g->glUniform1f(loc, 1.0f);
		}
		break;
	}
	case PRO7_SHADER_ROUNDED_RECT_SDF: {
		static const gl_float_t RECT[4] = { 30.0f, 30.0f, 8.0f, 1.0f };
		static const gl_float_t COL[4]  = { 0.15f, 0.70f, 0.45f, 0.75f };
		loc = g->glGetUniformLocation(prog, "u_tex0");
		if (loc >= 0 && g->glUniform1i != NULL) {
			g->glUniform1i(loc, 0);
		}
		loc = g->glGetUniformLocation(prog, "u_rect_params");
		if (loc >= 0 && g->glUniform4fv != NULL) {
			g->glUniform4fv(loc, 1, RECT);
		}
		loc = g->glGetUniformLocation(prog, "u_color");
		if (loc >= 0 && g->glUniform4fv != NULL) {
			g->glUniform4fv(loc, 1, COL);
		}
		break;
	}
	case PRO7_SHADER_BLUR_QRES_SEP: {
		static const gl_float_t BLUR[4] = { 1.0f / 64.0f, 0.0f, 1.5f, 1.15f };
		loc = g->glGetUniformLocation(prog, "u_tex0");
		if (loc >= 0 && g->glUniform1i != NULL) {
			g->glUniform1i(loc, 0);
		}
		loc = g->glGetUniformLocation(prog, "u_blur_params");
		if (loc >= 0 && g->glUniform4fv != NULL) {
			g->glUniform4fv(loc, 1, BLUR);
		}
		break;
	}
	case PRO7_SHADER_VIDEO_NV12_420F: {
		loc = g->glGetUniformLocation(prog, "u_tex_y");
		if (loc >= 0 && g->glUniform1i != NULL) {
			g->glUniform1i(loc, 0);
		}
		loc = g->glGetUniformLocation(prog, "u_tex_uv");
		if (loc >= 0 && g->glUniform1i != NULL) {
			g->glUniform1i(loc, 1);
		}
		loc = g->glGetUniformLocation(prog, "u_yuv_matrix");
		if (loc >= 0 && g->glUniformMatrix3fv != NULL) {
			g->glUniformMatrix3fv(loc, 1, 0U, BT709_MAT3);
		}
		loc = g->glGetUniformLocation(prog, "u_yuv_offset");
		if (loc >= 0 && g->glUniform3fv != NULL) {
			g->glUniform3fv(loc, 1, YUV_OFF_420F);
		}
		loc = g->glGetUniformLocation(prog, "u_opacity");
		if (loc >= 0 && g->glUniform1f != NULL) {
			g->glUniform1f(loc, 1.0f);
		}
		break;
	}
	case PRO7_SHADER_PORTER_DUFF_PREM: {
		static const gl_float_t SRCOVER[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
		loc = g->glGetUniformLocation(prog, "u_tex_src");
		if (loc >= 0 && g->glUniform1i != NULL) {
			g->glUniform1i(loc, 0);
		}
		loc = g->glGetUniformLocation(prog, "u_tex_dst");
		if (loc >= 0 && g->glUniform1i != NULL) {
			g->glUniform1i(loc, 1);
		}
		loc = g->glGetUniformLocation(prog, "u_pd_factors");
		if (loc >= 0 && g->glUniform4fv != NULL) {
			g->glUniform4fv(loc, 1, SRCOVER);
		}
		loc = g->glGetUniformLocation(prog, "u_opacity");
		if (loc >= 0 && g->glUniform1f != NULL) {
			g->glUniform1f(loc, 0.85f);
		}
		break;
	}
	case PRO7_SHADER_COLOR_MATRIX_TINT: {
		static const gl_float_t BIAS[4] = { 0.02f, 0.02f, 0.04f, 0.0f };
		static const gl_float_t TINT[4] = { 0.12f, 0.18f, 0.30f, 0.25f };
		loc = g->glGetUniformLocation(prog, "u_tex0");
		if (loc >= 0 && g->glUniform1i != NULL) {
			g->glUniform1i(loc, 0);
		}
		loc = g->glGetUniformLocation(prog, "u_color_matrix");
		if (loc >= 0 && g->glUniformMatrix4fv != NULL) {
			g->glUniformMatrix4fv(loc, 1, 0U, IDENT4);
		}
		loc = g->glGetUniformLocation(prog, "u_color_bias");
		if (loc >= 0 && g->glUniform4fv != NULL) {
			g->glUniform4fv(loc, 1, BIAS);
		}
		loc = g->glGetUniformLocation(prog, "u_tint_color");
		if (loc >= 0 && g->glUniform4fv != NULL) {
			g->glUniform4fv(loc, 1, TINT);
		}
		loc = g->glGetUniformLocation(prog, "u_dim_factor");
		if (loc >= 0 && g->glUniform1f != NULL) {
			g->glUniform1f(loc, 0.80f);
		}
		break;
	}
	case PRO7_SHADER_GRADIENT_WALL: {
		static const gl_float_t TOP[4]  = { 0.08f, 0.14f, 0.36f, 1.0f };
		static const gl_float_t MID[4]  = { 0.30f, 0.22f, 0.52f, 1.0f };
		static const gl_float_t BOT[4]  = { 0.85f, 0.42f, 0.35f, 1.0f };
		static const gl_float_t PARM[4] = { 0.25f, 0.75f, 0.50f, 1.0f / 255.0f };
		loc = g->glGetUniformLocation(prog, "u_stop_top");
		if (loc >= 0 && g->glUniform4fv != NULL) {
			g->glUniform4fv(loc, 1, TOP);
		}
		loc = g->glGetUniformLocation(prog, "u_stop_mid");
		if (loc >= 0 && g->glUniform4fv != NULL) {
			g->glUniform4fv(loc, 1, MID);
		}
		loc = g->glGetUniformLocation(prog, "u_stop_bot");
		if (loc >= 0 && g->glUniform4fv != NULL) {
			g->glUniform4fv(loc, 1, BOT);
		}
		loc = g->glGetUniformLocation(prog, "u_grad_params");
		if (loc >= 0 && g->glUniform4fv != NULL) {
			g->glUniform4fv(loc, 1, PARM);
		}
		break;
	}
	default:
		break;
	}
}

static bool
compile_gl_stage(const gl_dispatch_t *g,
                 gl_enum_t type,
                 const char *src,
                 gl_uint_t *out_shader,
                 uint64_t *out_us,
                 char *err_buf,
                 size_t err_cap)
{
	uint64_t t0;
	gl_uint_t sh;
	gl_int_t status = 0;
	const gl_char_t *src_arr[1];

	src_arr[0] = src;
	t0 = now_us();
	sh = g->glCreateShader(type);
	if (sh == 0U) {
		*out_us = now_us() - t0;
		pro7_pw_copy_str(err_buf, err_cap, "glCreateShader returned 0");
		return false;
	}
	g->glShaderSource(sh, 1, src_arr, NULL);
	g->glCompileShader(sh);
	g->glGetShaderiv(sh, P7_GL_COMPILE_STATUS, &status);
	*out_us = now_us() - t0;

	if (status == 0) {
		if (g->glGetShaderInfoLog != NULL && err_cap > 1U) {
			gl_sizei_t log_len = 0;
			g->glGetShaderInfoLog(sh, (gl_sizei_t)(err_cap - 1U), &log_len, err_buf);
			err_buf[err_cap - 1U] = '\0';
		}
		g->glDeleteShader(sh);
		return false;
	}
	*out_shader = sh;
	return true;
}

static void
run_live_osmesa_prewarm(pro7_prewarm_report_t *rep,
                        const char *lib_path,
                        const char *filter_key)
{
	static const gl_float_t QUAD_POS[8] = {
		-1.0f, -1.0f,
		 1.0f, -1.0f,
		-1.0f,  1.0f,
		 1.0f,  1.0f
	};
	static const gl_float_t QUAD_UV[8] = {
		0.0f, 0.0f,
		1.0f, 0.0f,
		0.0f, 1.0f,
		1.0f, 1.0f
	};

	static uint8_t fb[PRO7_PREWARM_FB_BYTES];
	uint8_t tex0_rgba[PRO7_PREWARM_TEX_SIZE * PRO7_PREWARM_TEX_SIZE * 4U];
	uint8_t tex1_rgba[PRO7_PREWARM_TEX_SIZE * PRO7_PREWARM_TEX_SIZE * 4U];
	gl_dispatch_t g;
	osmesa_ctx_t ctx = NULL;
	gl_uint_t textures[2] = { 0U, 0U };
	uint32_t x, y, i;

	probe_redwood_mali_iokit(&rep->mali);

	if (!load_osmesa_dispatch(lib_path, &g, &rep->osmesa)) {
		for (i = 0U; i < PRO7_PREWARM_SHADER_COUNT; i++) {
			if (filter_key != NULL && !pro7_pw_streq(PRO7_PREWARM_SHADERS[i].key, filter_key)) {
				continue;
			}
			rep->shaders[i].executed = true;
			pro7_pw_copy_str(rep->shaders[i].error_msg,
			                 sizeof(rep->shaders[i].error_msg),
			                 "Failed to dlopen/resolve libOSMesa.8.dylib");
		}
		if (g.dl != NULL) {
			(void)dlclose(g.dl);
		}
		return;
	}

	if (g.osmesa_create_ext != NULL) {
		ctx = g.osmesa_create_ext(P7_OSMESA_RGBA, 0, 0, 0, NULL);
	} else {
		ctx = g.osmesa_create(P7_OSMESA_RGBA, NULL);
	}
	if (ctx == NULL) {
		(void)dlclose(g.dl);
		return;
	}
	rep->osmesa.context_created = true;

	memset(fb, 0, sizeof(fb));
	if (!g.osmesa_make_current(ctx, fb, P7_GL_UNSIGNED_BYTE,
	                           (gl_sizei_t)PRO7_PREWARM_FB_WIDTH,
	                           (gl_sizei_t)PRO7_PREWARM_FB_HEIGHT)) {
		g.osmesa_destroy(ctx);
		(void)dlclose(g.dl);
		return;
	}

	if (g.glGetString != NULL) {
		const unsigned char *s;
		s = g.glGetString(P7_GL_VENDOR);
		if (s != NULL) {
			pro7_pw_copy_str(rep->osmesa.gl_vendor, sizeof(rep->osmesa.gl_vendor), (const char *)s);
		}
		s = g.glGetString(P7_GL_RENDERER);
		if (s != NULL) {
			pro7_pw_copy_str(rep->osmesa.gl_renderer, sizeof(rep->osmesa.gl_renderer), (const char *)s);
		}
		s = g.glGetString(P7_GL_VERSION);
		if (s != NULL) {
			pro7_pw_copy_str(rep->osmesa.gl_version, sizeof(rep->osmesa.gl_version), (const char *)s);
		}
	}

	/* Generate deterministic 16x16 test textures (Tex0: icon/Y, Tex1: UV/dst) */
	for (y = 0U; y < PRO7_PREWARM_TEX_SIZE; y++) {
		for (x = 0U; x < PRO7_PREWARM_TEX_SIZE; x++) {
			size_t idx = ((size_t)y * PRO7_PREWARM_TEX_SIZE + x) * 4U;
			tex0_rgba[idx + 0U] = (uint8_t)(80U + x * 10U);
			tex0_rgba[idx + 1U] = (uint8_t)(60U + y * 11U);
			tex0_rgba[idx + 2U] = (uint8_t)(((x ^ y) & 1U) ? 210U : 120U);
			tex0_rgba[idx + 3U] = 255U;

			tex1_rgba[idx + 0U] = (uint8_t)(112U + (x * 2U)); /* U / dst R */
			tex1_rgba[idx + 1U] = (uint8_t)(144U - (y * 2U)); /* V / dst G */
			tex1_rgba[idx + 2U] = 160U;
			tex1_rgba[idx + 3U] = 220U;
		}
	}

	if (g.glDisable != NULL) {
		g.glDisable(P7_GL_DEPTH_TEST);
		g.glDisable(P7_GL_BLEND);
		g.glDisable(P7_GL_CULL_FACE);
	}
	g.glViewport(0, 0, (gl_sizei_t)PRO7_PREWARM_FB_WIDTH, (gl_sizei_t)PRO7_PREWARM_FB_HEIGHT);

	if (g.glGenTextures != NULL && g.glBindTexture != NULL &&
	    g.glTexImage2D != NULL && g.glActiveTexture != NULL) {
		g.glGenTextures(2, textures);

		g.glActiveTexture(P7_GL_TEXTURE0);
		g.glBindTexture(P7_GL_TEXTURE_2D, textures[0]);
		if (g.glTexParameteri != NULL) {
			g.glTexParameteri(P7_GL_TEXTURE_2D, P7_GL_TEXTURE_MIN_FILTER, P7_GL_LINEAR);
			g.glTexParameteri(P7_GL_TEXTURE_2D, P7_GL_TEXTURE_MAG_FILTER, P7_GL_LINEAR);
			g.glTexParameteri(P7_GL_TEXTURE_2D, P7_GL_TEXTURE_WRAP_S, P7_GL_CLAMP_TO_EDGE);
			g.glTexParameteri(P7_GL_TEXTURE_2D, P7_GL_TEXTURE_WRAP_T, P7_GL_CLAMP_TO_EDGE);
		}
		g.glTexImage2D(P7_GL_TEXTURE_2D, 0, P7_GL_RGBA,
		               (gl_sizei_t)PRO7_PREWARM_TEX_SIZE,
		               (gl_sizei_t)PRO7_PREWARM_TEX_SIZE,
		               0, P7_GL_RGBA, P7_GL_UNSIGNED_BYTE, tex0_rgba);

		g.glActiveTexture(P7_GL_TEXTURE1);
		g.glBindTexture(P7_GL_TEXTURE_2D, textures[1]);
		if (g.glTexParameteri != NULL) {
			g.glTexParameteri(P7_GL_TEXTURE_2D, P7_GL_TEXTURE_MIN_FILTER, P7_GL_LINEAR);
			g.glTexParameteri(P7_GL_TEXTURE_2D, P7_GL_TEXTURE_MAG_FILTER, P7_GL_LINEAR);
			g.glTexParameteri(P7_GL_TEXTURE_2D, P7_GL_TEXTURE_WRAP_S, P7_GL_CLAMP_TO_EDGE);
			g.glTexParameteri(P7_GL_TEXTURE_2D, P7_GL_TEXTURE_WRAP_T, P7_GL_CLAMP_TO_EDGE);
		}
		g.glTexImage2D(P7_GL_TEXTURE_2D, 0, P7_GL_RGBA,
		               (gl_sizei_t)PRO7_PREWARM_TEX_SIZE,
		               (gl_sizei_t)PRO7_PREWARM_TEX_SIZE,
		               0, P7_GL_RGBA, P7_GL_UNSIGNED_BYTE, tex1_rgba);
	}

	for (i = 0U; i < PRO7_PREWARM_SHADER_COUNT; i++) {
		const pro7_shader_archetype_t *arch = &PRO7_PREWARM_SHADERS[i];
		pro7_shader_run_result_t *r = &rep->shaders[i];
		pro7_glsl_pair_audit_t audit;
		gl_uint_t vs = 0U;
		gl_uint_t fs = 0U;
		gl_uint_t prog = 0U;
		gl_int_t link_status = 0;
		uint64_t t0;
		size_t center_off;

		if (filter_key != NULL && !pro7_pw_streq(arch->key, filter_key)) {
			continue;
		}
		r->executed = true;

		pro7_glsl_validate_pair(arch->vertex_src, arch->fragment_src, &audit);
		r->glsl_valid = audit.valid;
		r->glsl_error_mask = audit.combined_error_mask;
		if (!audit.valid) {
			continue;
		}

		r->compile_vs_ok = compile_gl_stage(&g, P7_GL_VERTEX_SHADER, arch->vertex_src,
		                                    &vs, &r->compile_vs_us,
		                                    r->error_msg, sizeof(r->error_msg));
		if (!r->compile_vs_ok) {
			continue;
		}

		r->compile_fs_ok = compile_gl_stage(&g, P7_GL_FRAGMENT_SHADER, arch->fragment_src,
		                                    &fs, &r->compile_fs_us,
		                                    r->error_msg, sizeof(r->error_msg));
		if (!r->compile_fs_ok) {
			g.glDeleteShader(vs);
			continue;
		}

		t0 = now_us();
		prog = g.glCreateProgram();
		if (prog != 0U) {
			g.glAttachShader(prog, vs);
			g.glAttachShader(prog, fs);
			g.glBindAttribLocation(prog, 0U, "a_pos");
			g.glBindAttribLocation(prog, 1U, "a_uv");
			g.glLinkProgram(prog);
			g.glGetProgramiv(prog, P7_GL_LINK_STATUS, &link_status);
		}
		r->link_us = now_us() - t0;
		g.glDeleteShader(vs);
		g.glDeleteShader(fs);

		if (prog == 0U || link_status == 0) {
			if (prog != 0U) {
				if (g.glGetProgramInfoLog != NULL) {
					gl_sizei_t log_len = 0;
					g.glGetProgramInfoLog(prog,
					                      (gl_sizei_t)(sizeof(r->error_msg) - 1U),
					                      &log_len, r->error_msg);
					r->error_msg[sizeof(r->error_msg) - 1U] = '\0';
				}
				g.glDeleteProgram(prog);
			}
			continue;
		}
		r->link_ok = true;

		/* Clear 64x64 offscreen buffer, draw 1 fullscreen quad, glFinish + rwa_finish */
		t0 = now_us();
		memset(fb, 0, sizeof(fb));
		g.glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
		g.glClear(P7_GL_COLOR_BUFFER_BIT);
		g.glUseProgram(prog);
		bind_archetype_uniforms(&g, i, prog);

		g.glEnableVertexAttribArray(0U);
		g.glVertexAttribPointer(0U, 2, P7_GL_FLOAT, 0U, 0, QUAD_POS);
		g.glEnableVertexAttribArray(1U);
		g.glVertexAttribPointer(1U, 2, P7_GL_FLOAT, 0U, 0, QUAD_UV);
		g.glDrawArrays(P7_GL_TRIANGLE_STRIP, 0, 4);
		g.glFinish();
		if (g.rwa_finish != NULL) {
			g.rwa_finish();
		}
		if (g.glDisableVertexAttribArray != NULL) {
			g.glDisableVertexAttribArray(1U);
			g.glDisableVertexAttribArray(0U);
		}
		r->draw_finish_us = now_us() - t0;

		r->draw_ok = (g.glGetError == NULL || g.glGetError() == P7_GL_NO_ERROR);
		r->nonzero_pixels = pro7_count_nonzero_rgba(fb, PRO7_PREWARM_FB_PIXELS);
		center_off = ((PRO7_PREWARM_FB_HEIGHT / 2U) * PRO7_PREWARM_FB_WIDTH +
		              (PRO7_PREWARM_FB_WIDTH / 2U)) * 4U;
		r->center_rgba[0] = fb[center_off + 0U];
		r->center_rgba[1] = fb[center_off + 1U];
		r->center_rgba[2] = fb[center_off + 2U];
		r->center_rgba[3] = fb[center_off + 3U];

		g.glUseProgram(0U);
		g.glDeleteProgram(prog);
	}

	if (g.glDeleteTextures != NULL && (textures[0] != 0U || textures[1] != 0U)) {
		g.glDeleteTextures(2, textures);
	}
	g.osmesa_destroy(ctx);
	(void)dlclose(g.dl);
}

/* =========================================================================
 * 6. Dry-Run Self-Verification (Host or Device Without GPU)
 * ========================================================================= */

static void
run_dry_run_prewarm(pro7_prewarm_report_t *rep,
                    const char *lib_path,
                    const char *filter_key)
{
	static uint8_t fb[PRO7_PREWARM_FB_BYTES];
	uint32_t i;

	/* Populate deterministic synthetic PRO 7 Mali-T880 MP2 & OSMesa telemetry */
	rep->mali.iokit_loaded = true;
	rep->mali.service_present = true;
	rep->mali.get_param_ok = true;
	rep->mali.gpu_id = PRO7_MALI_EXPECTED_GPU_ID;
	rep->mali.gpu_rev = 0x2000ULL;
	rep->mali.shader_present = PRO7_MALI_EXPECTED_SHADER_MSK;
	rep->mali.gpu_id_matches_0880 = true;

	rep->osmesa.loaded = true;
	rep->osmesa.context_created = true;
	rep->osmesa.has_rwa_finish = true;
	pro7_pw_copy_str(rep->osmesa.lib_path, sizeof(rep->osmesa.lib_path), lib_path);
	pro7_pw_copy_str(rep->osmesa.gl_vendor, sizeof(rep->osmesa.gl_vendor), "Mesa (dry-run)");
	pro7_pw_copy_str(rep->osmesa.gl_renderer, sizeof(rep->osmesa.gl_renderer),
	                 "Mali-T880 (Panfrost Midgard v5, dry-run)");
	pro7_pw_copy_str(rep->osmesa.gl_version, sizeof(rep->osmesa.gl_version),
	                 "OpenGL ES 2.0 Mesa 25.0.7");

	for (i = 0U; i < PRO7_PREWARM_SHADER_COUNT; i++) {
		const pro7_shader_archetype_t *arch = &PRO7_PREWARM_SHADERS[i];
		pro7_shader_run_result_t *r = &rep->shaders[i];
		pro7_glsl_pair_audit_t audit;
		uint64_t t0, t1, t2, t3, t4;
		uint32_t x, y;
		size_t center_off;

		if (filter_key != NULL && !pro7_pw_streq(arch->key, filter_key)) {
			continue;
		}
		r->executed = true;

		/* Real GLSL validation timed via CLOCK_MONOTONIC */
		t0 = now_us();
		pro7_glsl_validate_source(arch->vertex_src, PRO7_STAGE_VERTEX, &audit.vs);
		t1 = now_us();
		pro7_glsl_validate_source(arch->fragment_src, PRO7_STAGE_FRAGMENT, &audit.fs);
		t2 = now_us();
		pro7_glsl_validate_pair(arch->vertex_src, arch->fragment_src, &audit);
		t3 = now_us();

		r->glsl_valid = audit.valid;
		r->glsl_error_mask = audit.combined_error_mask;
		r->compile_vs_ok = audit.vs.valid;
		r->compile_fs_ok = audit.fs.valid;
		r->link_ok = audit.valid;
		r->compile_vs_us = (t1 >= t0) ? (t1 - t0) : 0ULL;
		r->compile_fs_us = (t2 >= t1) ? (t2 - t1) : 0ULL;
		r->link_us       = (t3 >= t2) ? (t3 - t2) : 0ULL;

		/* Deterministic 64x64 pixel verification pass (pure integer, zero libm) */
		memset(fb, 0, sizeof(fb));
		for (y = 0U; y < PRO7_PREWARM_FB_HEIGHT; y++) {
			for (x = 0U; x < PRO7_PREWARM_FB_WIDTH; x++) {
				size_t off = ((size_t)y * PRO7_PREWARM_FB_WIDTH + x) * 4U;
				bool inside = true;
				if (i == PRO7_SHADER_ROUNDED_RECT_SDF) {
					/* Simulate 8px rounded corners on 64x64 quad */
					int32_t dx = (x < 8U) ? (int32_t)(8U - x) : ((x >= 56U) ? (int32_t)(x - 55U) : 0);
					int32_t dy = (y < 8U) ? (int32_t)(8U - y) : ((y >= 56U) ? (int32_t)(y - 55U) : 0);
					inside = (dx * dx + dy * dy <= 64);
				}
				if (inside) {
					fb[off + 0U] = (uint8_t)(48U + i * 24U + (x >> 1U));
					fb[off + 1U] = (uint8_t)(80U + (y * 2U));
					fb[off + 2U] = (uint8_t)(160U - i * 12U);
					fb[off + 3U] = 255U;
				}
			}
		}
		t4 = now_us();

		r->draw_finish_us = (t4 >= t3) ? (t4 - t3) : 0ULL;
		r->draw_ok = audit.valid;
		r->nonzero_pixels = pro7_count_nonzero_rgba(fb, PRO7_PREWARM_FB_PIXELS);
		center_off = ((PRO7_PREWARM_FB_HEIGHT / 2U) * PRO7_PREWARM_FB_WIDTH +
		              (PRO7_PREWARM_FB_WIDTH / 2U)) * 4U;
		r->center_rgba[0] = fb[center_off + 0U];
		r->center_rgba[1] = fb[center_off + 1U];
		r->center_rgba[2] = fb[center_off + 2U];
		r->center_rgba[3] = fb[center_off + 3U];
	}
}

/* =========================================================================
 * 7. CLI Entry Point
 * ========================================================================= */

static void
print_usage(void)
{
	(void)printf(
		"Usage: pro7_panfrost_sb_prewarm [options]\n"
		"\n"
		"Pre-warms all 8 SpringBoard / CoreAnimation / NV12 Video GLES2 shaders\n"
		"for Meizu PRO 7 Panfrost Midgard v5 (Mali-T880 MP2, GPU_ID=0x0880).\n"
		"\n"
		"Options:\n"
		"  --dry-run        Validate all 8 GLSL shaders & timing harness without GPU\n"
		"  --json           Emit strict RFC 8259 JSON report\n"
		"  --lib <path>     Path to libOSMesa.8.dylib (default: /redwood/lib/libOSMesa.8.dylib)\n"
		"  --shader <key>   Pre-warm only one shader archetype by key\n"
		"  --version        Print tool & schema version\n"
		"  -h, --help       Show this help\n");
}

int
main(int argc, char **argv)
{
	static char out_buf[32768];
	pro7_prewarm_report_t rep;
	bool dry_run = false;
	bool want_json = false;
	const char *lib_path = "/redwood/lib/libOSMesa.8.dylib";
	const char *filter_key = NULL;
	size_t out_len = 0U;
	int i;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--dry-run") == 0) {
			dry_run = true;
		} else if (strcmp(argv[i], "--json") == 0) {
			want_json = true;
		} else if (strcmp(argv[i], "--lib") == 0 && i + 1 < argc) {
			lib_path = argv[++i];
		} else if (strcmp(argv[i], "--shader") == 0 && i + 1 < argc) {
			filter_key = argv[++i];
			if (pro7_prewarm_find_shader(filter_key) == NULL) {
				(void)fprintf(stderr, "ERROR: unknown shader key '%s'\n", filter_key);
				return 2;
			}
		} else if (strcmp(argv[i], "--version") == 0) {
			(void)printf("pro7_panfrost_sb_prewarm %s (schema %s)\n",
			             PRO7_PREWARM_TOOL_VERSION, PRO7_PREWARM_SCHEMA_VERSION);
			return 0;
		} else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
			print_usage();
			return 0;
		} else {
			(void)fprintf(stderr, "ERROR: unknown option '%s'\n", argv[i]);
			return 2;
		}
	}

	pro7_prewarm_report_init(&rep, dry_run);
	if (dry_run) {
		run_dry_run_prewarm(&rep, lib_path, filter_key);
	} else {
		run_live_osmesa_prewarm(&rep, lib_path, filter_key);
	}

	(void)pro7_prewarm_eval_report(&rep);

	if (want_json) {
		if (!pro7_prewarm_format_json(&rep, out_buf, sizeof(out_buf), &out_len)) {
			(void)fprintf(stderr, "ERROR: JSON output buffer truncated\n");
			return 1;
		}
	} else {
		if (!pro7_prewarm_format_text(&rep, out_buf, sizeof(out_buf), &out_len)) {
			(void)fprintf(stderr, "ERROR: text output buffer truncated\n");
			return 1;
		}
	}

	(void)fwrite(out_buf, 1U, out_len, stdout);
	(void)fflush(stdout);

	return (rep.overall_verdict == PRO7_VERDICT_FAIL) ? 1 : 0;
}
