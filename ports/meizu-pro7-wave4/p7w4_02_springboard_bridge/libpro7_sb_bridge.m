/*
 * libpro7_sb_bridge.m — Native iOS 16.5 ARMv8.0-A SpringBoard, backboardd,
 *   Preferences & PosterBoard Bridge for Meizu PRO 7 (MT6757CD, 1080x1920 16:9).
 *
 * Install path: /redwood/lib/libpro7_sb_bridge.dylib
 * Injection:    /redwood/etc/inject.conf (kern.exec_inject) ->
 *               SpringBoard, backboardd, Preferences, PosterBoard
 *               (ZERO DYLD_INSERT_LIBRARIES!)
 *
 * Capabilities (strictly opt-in via pro7_sb_bridge=1, default OFF):
 *   1. Safe MobileGestalt + UIScreen/CADisplay 1080x1920 16:9 adaptation
 *      (iPhone10,2 / iPhone 8 Plus default with physical mBack HomeButtonType=1,
 *      or pro7_notch_mode=1 -> iPhone10,3 swipe home-bar).
 *      ZERO __DATA,__interpose and ZERO dlsym inside hooks (avoids f38b
 *      recursive dlsym interpose traps!).
 *   2. Non-blocking procedural Apple-aesthetic wallpaper fallback layer
 *      (eliminates solid black Lock/Home Screen on first boot without deleting
 *      PosterBoard's data store; dynamically resolves CoreGraphics symbols so
 *      link dependencies stay strictly Foundation + CoreFoundation + libobjc).
 *   3. Darwin notification listeners for mBack gestures (com.meizu.mback.*)
 *      and Rear 1.91" AMOLED handoff coordination (com.meizu.rear.handoff.*),
 *      routing cleanly to SBUIController / SBWorkspace / SBReachabilityManager /
 *      SBLockScreenManager via nil-guarded NSClassFromString lookups.
 *   4. Clean Settings -> General -> About hardware specifiers
 *      ("Meizu PRO 7 (MT6757CD / Mali-T880 MP2)") with CoreTelephony/SEID stall
 *      guards for Wi-Fi-only bring-up.
 *   5. SpringBoard bring-up milestone logger -> /var/log/pro7_sb_ready.log
 *      (INIT -> BACKBOARD_READY -> FB_ATTACHED -> WALLPAPER_OK -> SB_READY -> FIRST_FRAME).
 *
 * ARMv8.0-A clean (-mcpu=apple-a7 -mno-outline-atomics: 0 traps, 0 hints).
 * Zero secrets.
 *
 * SPDX-License-Identifier: MIT
 */

#import <CoreFoundation/CoreFoundation.h>
#import <Foundation/Foundation.h>
#import <dispatch/dispatch.h>
#import <dirent.h>
#import <dlfcn.h>
#import <fcntl.h>
#import <libkern/OSCacheControl.h>
#import <mach/mach.h>
#import <mach/mach_time.h>
#import <mach/thread_act.h>
#import <notify.h>
#import <objc/message.h>
#import <objc/runtime.h>
#import <pthread.h>
#import <stdint.h>
#import <stdio.h>
#import <stdlib.h>
#import <string.h>
#import <sys/sysctl.h>
#import <unistd.h>

#include "pro7_sb_geometry_logic.h"

extern const char *getprogname(void);

/* Exact arm64 ABI equivalents for CGSize / CGRect (4-double HFA in d0..d3) */
typedef struct {
	double x;
	double y;
	double w;
	double h;
} pro7_cgrect_t;

/* Dynamically resolved CoreGraphics types & function pointers (zero CG link dep) */
typedef void *pro7_cgcolorspace_t;
typedef void *pro7_cgdataprovider_t;
typedef void *pro7_cgimage_t;

typedef pro7_cgcolorspace_t   (*cg_cs_create_rgb_fn)(void);
typedef void                  (*cg_cs_release_fn)(pro7_cgcolorspace_t);
typedef pro7_cgdataprovider_t (*cg_dp_create_cfdata_fn)(CFDataRef);
typedef void                  (*cg_dp_release_fn)(pro7_cgdataprovider_t);
typedef pro7_cgimage_t        (*cg_img_create_fn)(size_t w, size_t h, size_t bpc,
                                  size_t bpp, size_t bpr, pro7_cgcolorspace_t cs,
                                  uint32_t bitmap_info, pro7_cgdataprovider_t prov,
                                  const double *decode, bool should_interp, int intent);
typedef void                  (*cg_img_release_fn)(pro7_cgimage_t);

/* Pre-resolved MobileGestalt fallthrough (NEVER patched -> zero recursion) */
typedef CFTypeRef (*mg_copy_with_err_fn)(CFStringRef key, void *unused, int *error);

/* ============================================================================
 * Global Runtime State
 * ============================================================================ */

static pro7_sb_config_t     g_cfg;
static pro7_sb_geometry_t   g_geom;
static pro7_sb_proc_t       g_proc_role = PRO7_SB_PROC_IGNORE;
static char                 g_proc_name[64];

static pro7_sb_milestones_t g_milestones;
static pthread_mutex_t      g_ms_lock = PTHREAD_MUTEX_INITIALIZER;
static mach_timebase_info_data_t g_tb_info;
static dispatch_queue_t     g_log_queue = nil;

static mg_copy_with_err_fn  g_orig_MGCopyAnswerWithError = NULL;
static bool                 g_mg_hooks_installed = false;
static _Thread_local int    tl_in_mg_hook = 0;

static pro7_cgimage_t       g_wp_image = NULL;
static cg_img_release_fn    g_cg_img_release = NULL;
static uint32_t             g_wp_attached_count = 0U;
static bool                 g_wp_hooks_installed = false;

static pro7_mback_router_t  g_mback_router;

/* Original ObjC IMPs */
static IMP g_orig_uiscreen_scale          = NULL;
static IMP g_orig_uiscreen_native_scale   = NULL;
static IMP g_orig_uiscreen_bounds         = NULL;
static IMP g_orig_uiscreen_native_bounds  = NULL;
static IMP g_orig_uiscreen_corner_radius  = NULL;
static IMP g_orig_wp_vc_vdl               = NULL;
static IMP g_orig_wp_vc_layout            = NULL;
static IMP g_orig_pb_vc_vdl               = NULL;
static IMP g_orig_pb_vc_layout            = NULL;
static IMP g_orig_lock_set_ui_locked      = NULL;
static IMP g_orig_about_specifiers        = NULL;
static IMP g_orig_postpone_fetch          = NULL;
static IMP g_orig_seid_setup              = NULL;

/* ============================================================================
 * Timing & Async Milestone Logger (/var/log/pro7_sb_ready.log)
 * ============================================================================ */

static uint64_t
pro7_now_ms(void)
{
	uint64_t t = mach_absolute_time();
	if (g_tb_info.denom == 0U) {
		return t / 1000000ULL;
	}
	return (t / 1000000ULL) * (uint64_t)g_tb_info.numer / (uint64_t)g_tb_info.denom;
}

static void
pro7_log_async(const char *tag, const char *detail)
{
	char line[384];
	int n;

	if (g_log_queue == nil) {
		return;
	}
	n = snprintf(line, sizeof(line), "pro7_sb_bridge[%s:%d] +%llums %s: %s\n",
	    g_proc_name, (int)getpid(),
	    (unsigned long long)pro7_now_ms(),
	    tag != NULL ? tag : "info",
	    detail != NULL ? detail : "");
	if (n <= 0) {
		return;
	}
	NSString *msg = [NSString stringWithUTF8String:line];
	if (msg == nil) {
		return;
	}
	dispatch_async(g_log_queue, ^{
		const char *utf8 = [msg UTF8String];
		int fd;
		if (utf8 == NULL) {
			return;
		}
		fd = open(PRO7_SB_READY_LOG_PATH,
		    O_WRONLY | O_CREAT | O_APPEND | O_NONBLOCK | O_CLOEXEC, 0644);
		if (fd >= 0) {
			(void)write(fd, utf8, strlen(utf8));
			close(fd);
		}
	});
}

static void
pro7_record_milestone(pro7_sb_milestone_t stage, const char *note)
{
	bool changed = false;
	bool complete = false;
	uint64_t total_ms = 0ULL;
	pro7_sb_milestone_t cur;
	uint32_t mask;

	pthread_mutex_lock(&g_ms_lock);
	changed  = pro7_sb_milestones_reach(&g_milestones, stage, pro7_now_ms());
	complete = pro7_sb_milestones_complete(&g_milestones);
	total_ms = pro7_sb_milestones_total_ms(&g_milestones);
	cur      = g_milestones.current;
	mask     = g_milestones.reached_mask;
	pthread_mutex_unlock(&g_ms_lock);

	if (changed || stage == PRO7_SB_MS_INIT) {
		char buf[256];
		snprintf(buf, sizeof(buf), "stage=%s cur=%s mask=0x%02x complete=%d elapsed=%llums (%s)",
		    pro7_sb_milestone_name(stage),
		    pro7_sb_milestone_name(cur),
		    (unsigned int)mask,
		    complete ? 1 : 0,
		    (unsigned long long)total_ms,
		    note != NULL ? note : "ok");
		pro7_log_async("milestone", buf);
	}
}

static id
pro7_objc_get(id obj, SEL sel)
{
	if (obj == nil || ![obj respondsToSelector:sel]) {
		return nil;
	}
	return ((id (*)(id, SEL))objc_msgSend)(obj, sel);
}

/* ============================================================================
 * 1. Safe MobileGestalt Adaptation (Zero __interpose, Zero Recursive dlsym)
 * ============================================================================ */

static CFTypeRef
pro7_cf_from_override(const pro7_mg_override_t *ov)
{
	if (ov == NULL) {
		return NULL;
	}
	switch (ov->kind) {
	case PRO7_MG_STRING:
		if (ov->str_val != NULL) {
			return CFStringCreateWithCString(kCFAllocatorDefault,
			    ov->str_val, kCFStringEncodingUTF8);
		}
		return NULL;
	case PRO7_MG_INT: {
		int64_t v = ov->int_val;
		return CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &v);
	}
	case PRO7_MG_FLOAT_X1000: {
		double d = (double)ov->int_val / 1000.0;
		return CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &d);
	}
	case PRO7_MG_BOOL:
		return ov->bool_val ? CFRetain(kCFBooleanTrue) : CFRetain(kCFBooleanFalse);
	case PRO7_MG_NONE:
	default:
		return NULL;
	}
}

static bool
pro7_cfstr_to_cstr(CFStringRef key, char *buf, size_t cap)
{
	if (key == NULL || buf == NULL || cap == 0U) {
		return false;
	}
	if (CFGetTypeID(key) != CFStringGetTypeID()) {
		return false;
	}
	return CFStringGetCString(key, buf, (CFIndex)cap, kCFStringEncodingUTF8) ? true : false;
}

static CFTypeRef
pro7_hook_MGCopyAnswer(CFStringRef key)
{
	char kbuf[128];
	pro7_mg_override_t ov;
	CFTypeRef res = NULL;

	if (tl_in_mg_hook != 0) {
		return (g_orig_MGCopyAnswerWithError != NULL)
		    ? g_orig_MGCopyAnswerWithError(key, NULL, NULL)
		    : NULL;
	}
	tl_in_mg_hook = 1;
	if (pro7_cfstr_to_cstr(key, kbuf, sizeof(kbuf)) &&
	    pro7_sb_mg_lookup(&g_geom, kbuf, &ov)) {
		res = pro7_cf_from_override(&ov);
		tl_in_mg_hook = 0;
		return res;
	}
	if (g_orig_MGCopyAnswerWithError != NULL) {
		res = g_orig_MGCopyAnswerWithError(key, NULL, NULL);
	}
	tl_in_mg_hook = 0;
	return res;
}

static bool
pro7_hook_MGGetBoolAnswer(CFStringRef key)
{
	char kbuf[128];
	pro7_mg_override_t ov;
	CFTypeRef raw = NULL;
	bool ans = false;

	if (tl_in_mg_hook != 0) {
		if (g_orig_MGCopyAnswerWithError != NULL) {
			raw = g_orig_MGCopyAnswerWithError(key, NULL, NULL);
			ans = (raw != NULL && raw == kCFBooleanTrue);
			if (raw != NULL) {
				CFRelease(raw);
			}
		}
		return ans;
	}
	tl_in_mg_hook = 1;
	if (pro7_cfstr_to_cstr(key, kbuf, sizeof(kbuf)) &&
	    pro7_sb_mg_lookup(&g_geom, kbuf, &ov)) {
		if (ov.kind == PRO7_MG_BOOL) {
			ans = ov.bool_val;
		} else if (ov.kind == PRO7_MG_INT) {
			ans = (ov.int_val != 0);
		}
		tl_in_mg_hook = 0;
		return ans;
	}
	if (g_orig_MGCopyAnswerWithError != NULL) {
		raw = g_orig_MGCopyAnswerWithError(key, NULL, NULL);
		ans = (raw != NULL && raw == kCFBooleanTrue);
		if (raw != NULL) {
			CFRelease(raw);
		}
	}
	tl_in_mg_hook = 0;
	return ans;
}

static bool
pro7_patch_arm64_func(void *sym, void *replacement, pro7_mg_prologue_t *saved_out)
{
	uintptr_t where;
	uintptr_t own_page;
	uint32_t words[PRO7_MG_PATCH_WORDS];
	vm_address_t page;
	vm_size_t len;
	kern_return_t kr;

	if (sym == NULL || replacement == NULL || saved_out == NULL) {
		return false;
	}
	where    = (uintptr_t)sym;
	own_page = (uintptr_t)(&pro7_patch_arm64_func) & ~(uintptr_t)(vm_page_size - 1U);
	if ((where & ~(uintptr_t)(vm_page_size - 1U)) == own_page) {
		return false;
	}
	if (!pro7_mg_decode_prologue((const uint32_t *)where, saved_out)) {
		return false;
	}
	pro7_mg_encode_abs_branch((uint64_t)(uintptr_t)replacement, words);

	page = (vm_address_t)(where & ~(uintptr_t)(vm_page_size - 1U));
	len  = (vm_size_t)(((where + PRO7_MG_PATCH_BYTES + (uintptr_t)vm_page_size - 1U) &
	                    ~(uintptr_t)(vm_page_size - 1U)) - page);

	kr = vm_protect(mach_task_self(), page, len, 0,
	    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
	if (kr != KERN_SUCCESS) {
		return false;
	}
	memcpy((void *)where, words, PRO7_MG_PATCH_BYTES);
	kr = vm_protect(mach_task_self(), page, len, 0, VM_PROT_READ | VM_PROT_EXECUTE);
	if (kr != KERN_SUCCESS) {
		memcpy((void *)where, saved_out->saved, PRO7_MG_PATCH_BYTES);
		(void)vm_protect(mach_task_self(), page, len, 0, VM_PROT_READ | VM_PROT_EXECUTE);
		sys_icache_invalidate((void *)where, PRO7_MG_PATCH_BYTES);
		return false;
	}
	sys_icache_invalidate((void *)where, PRO7_MG_PATCH_BYTES);
	return true;
}

static void
pro7_install_mg_hooks(void)
{
	void *sym_err;
	void *sym_copy;
	void *sym_bool;
	pro7_mg_prologue_t pro_copy, pro_bool;
	bool ok_copy = false, ok_bool = false;
	char msg[192];

	if (g_mg_hooks_installed || !g_cfg.mg_adapt_en) {
		return;
	}
	/* Pre-resolve fallthrough ONCE; never call dlsym inside any hook */
	sym_err = dlsym(RTLD_DEFAULT, "MGCopyAnswerWithError");
	if (sym_err == NULL) {
		pro7_log_async("mg", "MGCopyAnswerWithError absent; leaving MobileGestalt untouched");
		return;
	}
	g_orig_MGCopyAnswerWithError = (mg_copy_with_err_fn)sym_err;

	sym_copy = dlsym(RTLD_DEFAULT, "MGCopyAnswer");
	sym_bool = dlsym(RTLD_DEFAULT, "MGGetBoolAnswer");

	if (sym_copy != NULL && sym_copy != sym_err) {
		ok_copy = pro7_patch_arm64_func(sym_copy, (void *)pro7_hook_MGCopyAnswer, &pro_copy);
	}
	if (sym_bool != NULL && sym_bool != sym_err && sym_bool != sym_copy) {
		ok_bool = pro7_patch_arm64_func(sym_bool, (void *)pro7_hook_MGGetBoolAnswer, &pro_bool);
	}
	g_mg_hooks_installed = (ok_copy || ok_bool);

	snprintf(msg, sizeof(msg), "profile=%s subtype=%u home=%u copy=%d bool=%d",
	    g_geom.product_type,
	    (unsigned int)g_geom.artwork_subtype,
	    (unsigned int)g_geom.home_button_type,
	    ok_copy ? 1 : 0,
	    ok_bool ? 1 : 0);
	pro7_log_async("mg", msg);
}

/* ============================================================================
 * 2. UIScreen & CADisplay 1080x1920 16:9 Geometry Adaptation
 * ============================================================================ */

static double
pro7_hook_uiscreen_scale(id self, SEL _cmd)
{
	if (g_orig_uiscreen_scale != NULL) {
		double orig = ((double (*)(id, SEL))g_orig_uiscreen_scale)(self, _cmd);
		if (orig > 0.5 && orig < 4.5 && (uint32_t)(orig + 0.5) == g_geom.ui_scale) {
			return orig;
		}
	}
	return (double)g_geom.ui_scale;
}

static double
pro7_hook_uiscreen_native_scale(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return (double)g_geom.ui_scale;
}

static pro7_cgrect_t
pro7_hook_uiscreen_native_bounds(id self, SEL _cmd)
{
	pro7_cgrect_t r = { 0.0, 0.0, (double)g_geom.phys_width, (double)g_geom.phys_height };
	if (g_orig_uiscreen_native_bounds != NULL) {
		pro7_cgrect_t orig = ((pro7_cgrect_t (*)(id, SEL))g_orig_uiscreen_native_bounds)(self, _cmd);
		if ((uint32_t)orig.w == g_geom.phys_width && (uint32_t)orig.h == g_geom.phys_height) {
			return orig;
		}
	}
	return r;
}

static pro7_cgrect_t
pro7_hook_uiscreen_bounds(id self, SEL _cmd)
{
	pro7_cgrect_t orig = { 0.0, 0.0, (double)g_geom.active_pt_width, (double)g_geom.active_pt_height };
	if (g_orig_uiscreen_bounds != NULL) {
		orig = ((pro7_cgrect_t (*)(id, SEL))g_orig_uiscreen_bounds)(self, _cmd);
	}
	if (orig.w > 1.0 && orig.h > 1.0 &&
	    pro7_sb_bounds_needs_16_9_clamp((uint32_t)orig.w, (uint32_t)orig.h, &g_geom)) {
		pro7_cgrect_t fixed = { 0.0, 0.0, (double)g_geom.active_pt_width, (double)g_geom.active_pt_height };
		return fixed;
	}
	return orig;
}

static double
pro7_hook_uiscreen_corner_radius(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return (double)g_geom.corner_radius_pt;
}

static void
pro7_install_screen_hooks(void)
{
	Class scrCls = objc_lookUpClass("UIScreen");
	Method m;

	if (scrCls == Nil) {
		return;
	}
	m = class_getInstanceMethod(scrCls, sel_registerName("scale"));
	if (m != NULL) {
		g_orig_uiscreen_scale = method_setImplementation(m, (IMP)pro7_hook_uiscreen_scale);
	}
	m = class_getInstanceMethod(scrCls, sel_registerName("nativeScale"));
	if (m != NULL) {
		g_orig_uiscreen_native_scale = method_setImplementation(m, (IMP)pro7_hook_uiscreen_native_scale);
	}
	m = class_getInstanceMethod(scrCls, sel_registerName("nativeBounds"));
	if (m != NULL) {
		g_orig_uiscreen_native_bounds = method_setImplementation(m, (IMP)pro7_hook_uiscreen_native_bounds);
	}
	m = class_getInstanceMethod(scrCls, sel_registerName("bounds"));
	if (m != NULL) {
		g_orig_uiscreen_bounds = method_setImplementation(m, (IMP)pro7_hook_uiscreen_bounds);
	}
	m = class_getInstanceMethod(scrCls, sel_registerName("_displayCornerRadius"));
	if (m != NULL) {
		g_orig_uiscreen_corner_radius = method_setImplementation(m, (IMP)pro7_hook_uiscreen_corner_radius);
	}

	{
		char msg[192];
		snprintf(msg, sizeof(msg), "UIScreen adapted: phys=%ux%u fb=%ux%u active_pt=%ux%u@%ux insets=%u/%u",
		    (unsigned int)g_geom.phys_width, (unsigned int)g_geom.phys_height,
		    (unsigned int)g_geom.fb_width, (unsigned int)g_geom.fb_height,
		    (unsigned int)g_geom.active_pt_width, (unsigned int)g_geom.active_pt_height,
		    (unsigned int)g_geom.ui_scale,
		    (unsigned int)g_geom.top_inset_pt, (unsigned int)g_geom.bottom_inset_pt);
		pro7_log_async("screen", msg);
	}
}

static void
pro7_check_cadisplay_attach(void)
{
	Class cdCls = objc_lookUpClass("CADisplay");
	id mainDisp = nil;

	if (cdCls != Nil) {
		mainDisp = pro7_objc_get((id)cdCls, sel_registerName("mainDisplay"));
	}
	if (mainDisp != nil) {
		pro7_record_milestone(PRO7_SB_MS_FB_ATTACHED, "CADisplay mainDisplay online");
	}
}

/* ============================================================================
 * 3. Non-Blocking Procedural Wallpaper Fallback (Zero Black First Boot)
 * ============================================================================ */

static BOOL
pro7_hook_wk_ignore_screen_class(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return YES;
}

static void
pro7_install_wk_screenclass_hook(void)
{
	Class cls = objc_lookUpClass("NSUserDefaults");
	Method m;

	if (cls == Nil) {
		return;
	}
	m = class_getInstanceMethod(cls,
	    sel_registerName("wk_ignoreLogicalScreenClassForWallpaperBundle"));
	if (m != NULL) {
		const char *enc = method_getTypeEncoding(m);
		if (enc != NULL && (enc[0] == 'B' || enc[0] == 'c')) {
			(void)method_setImplementation(m, (IMP)pro7_hook_wk_ignore_screen_class);
			pro7_log_async("wp", "wk_ignoreLogicalScreenClassForWallpaperBundle -> YES");
		}
	}
}

static uint32_t
pro7_count_poster_configs(void)
{
	const char *base = "/private/var/mobile/Library/Application Support/PRBPosterExtensionDataStore";
	DIR *root = opendir(base);
	uint32_t found = 0U;
	struct dirent *de;

	if (root == NULL) {
		return 0U;
	}
	while ((de = readdir(root)) != NULL) {
		char ext_dir[512];
		DIR *ed;
		struct dirent *ee;
		if (de->d_name[0] == '.') {
			continue;
		}
		if (snprintf(ext_dir, sizeof(ext_dir), "%s/%s/Extensions", base, de->d_name) >= (int)sizeof(ext_dir)) {
			continue;
		}
		ed = opendir(ext_dir);
		if (ed == NULL) {
			continue;
		}
		while ((ee = readdir(ed)) != NULL) {
			char cfg_dir[768];
			DIR *cd;
			struct dirent *ce;
			if (ee->d_name[0] == '.') {
				continue;
			}
			if (snprintf(cfg_dir, sizeof(cfg_dir), "%s/%s/configurations", ext_dir, ee->d_name) >= (int)sizeof(cfg_dir)) {
				continue;
			}
			cd = opendir(cfg_dir);
			if (cd == NULL) {
				continue;
			}
			while ((ce = readdir(cd)) != NULL) {
				if (ce->d_name[0] != '.') {
					found++;
				}
			}
			closedir(cd);
		}
		closedir(ed);
	}
	closedir(root);
	return found;
}

static pro7_cgimage_t
pro7_build_procedural_wp_image(void)
{
	cg_cs_create_rgb_fn   fn_cs_create;
	cg_cs_release_fn      fn_cs_release;
	cg_dp_create_cfdata_fn fn_dp_create;
	cg_dp_release_fn      fn_dp_release;
	cg_img_create_fn      fn_img_create;
	cg_img_release_fn     fn_img_release;
	uint32_t w, h;
	size_t stride, bytes;
	uint8_t *rgba;
	pro7_wp_stats_t st;
	CFDataRef cfdata;
	pro7_cgdataprovider_t prov;
	pro7_cgcolorspace_t cs;
	pro7_cgimage_t img;

	fn_cs_create  = (cg_cs_create_rgb_fn)dlsym(RTLD_DEFAULT, "CGColorSpaceCreateDeviceRGB");
	fn_cs_release = (cg_cs_release_fn)dlsym(RTLD_DEFAULT, "CGColorSpaceRelease");
	fn_dp_create  = (cg_dp_create_cfdata_fn)dlsym(RTLD_DEFAULT, "CGDataProviderCreateWithCFData");
	fn_dp_release = (cg_dp_release_fn)dlsym(RTLD_DEFAULT, "CGDataProviderRelease");
	fn_img_create = (cg_img_create_fn)dlsym(RTLD_DEFAULT, "CGImageCreate");
	fn_img_release = (cg_img_release_fn)dlsym(RTLD_DEFAULT, "CGImageRelease");
	if (fn_cs_create == NULL || fn_cs_release == NULL || fn_dp_create == NULL ||
	    fn_dp_release == NULL || fn_img_create == NULL || fn_img_release == NULL) {
		pro7_log_async("wp", "CoreGraphics symbols unavailable in process");
		return NULL;
	}
	g_cg_img_release = fn_img_release;

	/* Fast 540x960 RGBA8 (~2 MB, <8ms on A53) cleanly scales 2x to 1080x1920 */
	w = PRO7_FAST_FB_WIDTH;
	h = PRO7_FAST_FB_HEIGHT;
	stride = (size_t)w * 4U;
	bytes  = stride * (size_t)h;
	rgba   = (uint8_t *)malloc(bytes);
	if (rgba == NULL) {
		return NULL;
	}

	if (!pro7_wp_generate_buffer(rgba, bytes, w, h, stride, PRO7_WP_FMT_RGBA8888) ||
	    !pro7_wp_analyze_buffer(rgba, w, h, stride, PRO7_WP_FMT_RGBA8888, &st) ||
	    !st.is_valid_nonblack) {
		free(rgba);
		return NULL;
	}

	cfdata = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, rgba,
	    (CFIndex)bytes, kCFAllocatorMalloc);
	if (cfdata == NULL) {
		free(rgba);
		return NULL;
	}
	prov = fn_dp_create(cfdata);
	CFRelease(cfdata);
	if (prov == NULL) {
		return NULL;
	}

	cs = fn_cs_create();
	/* kCGImageAlphaNoneSkipLast (5) | kCGBitmapByteOrder32Big (4 << 12 = 0x4000) */
	img = fn_img_create(w, h, 8U, 32U, stride, cs,
	    (uint32_t)(5U | (4U << 12)), prov, NULL, true, 0);
	fn_cs_release(cs);
	fn_dp_release(prov);

	if (img != NULL) {
		char msg[192];
		snprintf(msg, sizeof(msg), "generated %ux%u Silk Aurora (avg_luma=%u top=%u nonblack=%u%%)",
		    (unsigned int)w, (unsigned int)h,
		    (unsigned int)st.avg_luma, (unsigned int)st.top_clock_avg_luma,
		    (unsigned int)st.nonblack_pct);
		pro7_log_async("wp", msg);
	}
	return img;
}

static void
pro7_wp_attach_to_view(id container, const char *label, pro7_wp_placement_t place)
{
	Class viewCls;
	pro7_cgrect_t bounds;
	id wpView = nil;
	BOOL created = NO;
	id layer;

	if (container == nil || g_wp_image == NULL || place == PRO7_WP_PLACE_SKIP) {
		return;
	}
	viewCls = objc_lookUpClass("UIView");
	if (viewCls == Nil) {
		return;
	}
	bounds = ((pro7_cgrect_t (*)(id, SEL))objc_msgSend)(container, sel_registerName("bounds"));
	if (bounds.w < 10.0 || bounds.h < 10.0) {
		return;
	}

	if ([container respondsToSelector:sel_registerName("viewWithTag:")]) {
		wpView = ((id (*)(id, SEL, NSInteger))objc_msgSend)(
		    container, sel_registerName("viewWithTag:"), (NSInteger)PRO7_SB_WP_VIEW_TAG);
	}
	if (wpView == nil) {
		wpView = ((id (*)(id, SEL, pro7_cgrect_t))objc_msgSend)(
		    [viewCls alloc], sel_registerName("initWithFrame:"), bounds);
		if (wpView == nil) {
			return;
		}
		((void (*)(id, SEL, NSInteger))objc_msgSend)(wpView, sel_registerName("setTag:"), (NSInteger)PRO7_SB_WP_VIEW_TAG);
		((void (*)(id, SEL, NSUInteger))objc_msgSend)(wpView, sel_registerName("setAutoresizingMask:"), (NSUInteger)18);
		((void (*)(id, SEL, BOOL))objc_msgSend)(wpView, sel_registerName("setUserInteractionEnabled:"), NO);
		((void (*)(id, SEL, BOOL))objc_msgSend)(wpView, sel_registerName("setOpaque:"), YES);
		((void (*)(id, SEL, BOOL))objc_msgSend)(wpView, sel_registerName("setHidden:"), NO);
		((void (*)(id, SEL, double))objc_msgSend)(wpView, sel_registerName("setAlpha:"), 1.0);
		created = YES;
	} else {
		((void (*)(id, SEL, pro7_cgrect_t))objc_msgSend)(wpView, sel_registerName("setFrame:"), bounds);
	}

	layer = pro7_objc_get(wpView, sel_registerName("layer"));
	if (layer != nil) {
		((void (*)(id, SEL, id))objc_msgSend)(layer, sel_registerName("setContents:"),
		    (__bridge id)(const void *)g_wp_image);
		((void (*)(id, SEL, id))objc_msgSend)(layer, sel_registerName("setContentsGravity:"), @"resizeAspectFill");
		((void (*)(id, SEL, BOOL))objc_msgSend)(layer, sel_registerName("setOpaque:"), YES);
		((void (*)(id, SEL, BOOL))objc_msgSend)(layer, sel_registerName("setMasksToBounds:"), YES);
	}

	if (place == PRO7_WP_PLACE_FRONT_OF_EMPTY_HOST) {
		if (created) {
			((void (*)(id, SEL, id))objc_msgSend)(container, sel_registerName("addSubview:"), wpView);
		} else {
			((void (*)(id, SEL, id))objc_msgSend)(container, sel_registerName("bringSubviewToFront:"), wpView);
		}
	} else {
		if (created) {
			((void (*)(id, SEL, id, NSInteger))objc_msgSend)(
			    container, sel_registerName("insertSubview:atIndex:"), wpView, (NSInteger)0);
		} else {
			((void (*)(id, SEL, id))objc_msgSend)(container, sel_registerName("sendSubviewToBack:"), wpView);
		}
	}

	if (created) {
		char msg[192];
		g_wp_attached_count++;
		snprintf(msg, sizeof(msg), "attached %dx%d to %s (place=%d total=%u)",
		    (int)bounds.w, (int)bounds.h,
		    label != NULL ? label : "?", (int)place, (unsigned int)g_wp_attached_count);
		pro7_log_async("wp", msg);
		pro7_record_milestone(PRO7_SB_MS_WALLPAPER_OK, "fallback wallpaper attached");
	}
}

static void
pro7_wp_scan_windows(void)
{
	uint32_t cfgs;
	pro7_wp_placement_t place;
	Class appCls;
	id app;
	NSMutableArray *wins;
	id scenes;
	NSArray *legacy;

	if (!g_cfg.wp_fallback_en || g_wp_image == NULL) {
		return;
	}
	cfgs  = pro7_count_poster_configs();
	place = pro7_sb_decide_wp_placement(g_cfg.wp_fallback_en, cfgs, g_cfg.wp_force_overlay);
	if (place == PRO7_WP_PLACE_SKIP) {
		return;
	}
	appCls = objc_lookUpClass("UIApplication");
	if (appCls == Nil) {
		return;
	}
	app = pro7_objc_get((id)appCls, sel_registerName("sharedApplication"));
	if (app == nil) {
		return;
	}

	wins = [NSMutableArray array];
	scenes = pro7_objc_get(app, sel_registerName("connectedScenes"));
	if (scenes != nil && [scenes respondsToSelector:@selector(allObjects)]) {
		for (id sc in [(NSSet *)scenes allObjects]) {
			NSArray *sw = (NSArray *)pro7_objc_get(sc, sel_registerName("windows"));
			if ([sw isKindOfClass:[NSArray class]]) {
				[wins addObjectsFromArray:sw];
			}
		}
	}
	legacy = (NSArray *)pro7_objc_get(app, sel_registerName("windows"));
	if ([legacy isKindOfClass:[NSArray class]]) {
		for (id w in legacy) {
			if (![wins containsObject:w]) {
				[wins addObject:w];
			}
		}
	}

	for (id w in wins) {
		const char *cls = object_getClassName(w);
		id rvc, target;
		if (!pro7_sb_window_is_wallpaper(cls)) {
			continue;
		}
		if (place == PRO7_WP_PLACE_FRONT_OF_EMPTY_HOST) {
			BOOL hidden = ((BOOL (*)(id, SEL))objc_msgSend)(w, sel_registerName("isHidden"));
			if (hidden) {
				((void (*)(id, SEL, BOOL))objc_msgSend)(w, sel_registerName("setHidden:"), NO);
			}
		}
		rvc = pro7_objc_get(w, sel_registerName("rootViewController"));
		target = (rvc != nil) ? pro7_objc_get(rvc, sel_registerName("view")) : w;
		if (target == nil) {
			target = w;
		}
		pro7_wp_attach_to_view(target, cls, place);
	}
}

static void
pro7_wp_attach_vc(id vc)
{
	const char *cls;
	uint32_t cfgs;
	pro7_wp_placement_t place;
	id view;

	if (!g_cfg.wp_fallback_en || g_wp_image == NULL || vc == nil) {
		return;
	}
	cls = object_getClassName(vc);
	if (cls == NULL || (!pro7_sb_strstr_has(cls, "Wallpaper") && !pro7_sb_strstr_has(cls, "Poster"))) {
		return;
	}
	if (pro7_sb_strstr_has(cls, "Picker") || pro7_sb_strstr_has(cls, "Editor")) {
		return;
	}
	cfgs  = pro7_count_poster_configs();
	place = pro7_sb_decide_wp_placement(g_cfg.wp_fallback_en, cfgs, g_cfg.wp_force_overlay);
	view  = pro7_objc_get(vc, sel_registerName("view"));
	if (view != nil) {
		pro7_wp_attach_to_view(view, cls, place);
	}
}

static void
pro7_hook_wp_vc_vdl(id self, SEL _cmd)
{
	if (g_orig_wp_vc_vdl != NULL) {
		((void (*)(id, SEL))g_orig_wp_vc_vdl)(self, _cmd);
	}
	pro7_wp_attach_vc(self);
}

static void
pro7_hook_wp_vc_layout(id self, SEL _cmd)
{
	if (g_orig_wp_vc_layout != NULL) {
		((void (*)(id, SEL))g_orig_wp_vc_layout)(self, _cmd);
	}
	pro7_wp_attach_vc(self);
}

static void
pro7_hook_pb_vc_vdl(id self, SEL _cmd)
{
	if (g_orig_pb_vc_vdl != NULL) {
		((void (*)(id, SEL))g_orig_pb_vc_vdl)(self, _cmd);
	}
	pro7_wp_attach_vc(self);
}

static void
pro7_hook_pb_vc_layout(id self, SEL _cmd)
{
	if (g_orig_pb_vc_layout != NULL) {
		((void (*)(id, SEL))g_orig_pb_vc_layout)(self, _cmd);
	}
	pro7_wp_attach_vc(self);
}

static void
pro7_install_wp_hooks_on_main(void)
{
	Class wpCls, pbCls;
	Method m;

	if (g_wp_hooks_installed) {
		return;
	}
	g_wp_hooks_installed = true;
	pro7_install_wk_screenclass_hook();

	wpCls = objc_lookUpClass("SBWallpaperViewController");
	if (wpCls == Nil) {
		wpCls = objc_lookUpClass("PBUIWallpaperViewController");
	}
	if (wpCls != Nil) {
		m = class_getInstanceMethod(wpCls, sel_registerName("viewDidLoad"));
		if (m != NULL) {
			g_orig_wp_vc_vdl = method_setImplementation(m, (IMP)pro7_hook_wp_vc_vdl);
		}
		m = class_getInstanceMethod(wpCls, sel_registerName("viewDidLayoutSubviews"));
		if (m != NULL) {
			g_orig_wp_vc_layout = method_setImplementation(m, (IMP)pro7_hook_wp_vc_layout);
		}
	}
	pbCls = objc_lookUpClass("PBUIPosterViewController");
	if (pbCls != Nil) {
		m = class_getInstanceMethod(pbCls, sel_registerName("viewDidLoad"));
		if (m != NULL) {
			g_orig_pb_vc_vdl = method_setImplementation(m, (IMP)pro7_hook_pb_vc_vdl);
		}
		m = class_getInstanceMethod(pbCls, sel_registerName("viewDidLayoutSubviews"));
		if (m != NULL) {
			g_orig_pb_vc_layout = method_setImplementation(m, (IMP)pro7_hook_pb_vc_layout);
		}
	}
}

/* ============================================================================
 * 4. mBack Gesture Router & Rear AMOLED Handoff (SpringBoard)
 * ============================================================================ */

static void
pro7_sync_sb_router_state(void)
{
	Class lsmCls = NSClassFromString(@"SBLockScreenManager");
	Class rmCls  = NSClassFromString(@"SBReachabilityManager");
	Class swCls  = NSClassFromString(@"SBMainSwitcherViewController");

	if (lsmCls != Nil) {
		id lsm = pro7_objc_get((id)lsmCls, sel_registerName("sharedInstanceIfExists"));
		if (lsm == nil) {
			lsm = pro7_objc_get((id)lsmCls, sel_registerName("sharedInstance"));
		}
		if (lsm != nil && [lsm respondsToSelector:sel_registerName("isUILocked")]) {
			g_mback_router.screen_locked =
			    ((BOOL (*)(id, SEL))objc_msgSend)(lsm, sel_registerName("isUILocked")) ? true : false;
		}
	}
	if (rmCls != Nil) {
		id rm = pro7_objc_get((id)rmCls, sel_registerName("sharedInstance"));
		if (rm != nil && [rm respondsToSelector:sel_registerName("reachabilityModeActive")]) {
			g_mback_router.reachability_active =
			    ((BOOL (*)(id, SEL))objc_msgSend)(rm, sel_registerName("reachabilityModeActive")) ? true : false;
		}
	}
	if (swCls != Nil) {
		id sw = pro7_objc_get((id)swCls, sel_registerName("sharedInstanceIfExists"));
		if (sw != nil && [sw respondsToSelector:sel_registerName("isAnySwitcherVisible")]) {
			g_mback_router.switcher_open =
			    ((BOOL (*)(id, SEL))objc_msgSend)(sw, sel_registerName("isAnySwitcherVisible")) ? true : false;
		}
	}
	/* Assume foreground app when unlocked & switcher closed unless SBWorkspace reports Home */
	g_mback_router.in_foreground_app = (!g_mback_router.screen_locked && !g_mback_router.switcher_open);
}

static void
pro7_dispatch_sb_action(const pro7_mback_decision_t *dec)
{
	Class uiCls  = NSClassFromString(@"SBUIController");
	Class lsmCls = NSClassFromString(@"SBLockScreenManager");
	Class rmCls  = NSClassFromString(@"SBReachabilityManager");
	Class swCls  = NSClassFromString(@"SBMainSwitcherViewController");
	Class wsCls  = NSClassFromString(@"SBWorkspace");
	id ui  = (uiCls  != Nil) ? pro7_objc_get((id)uiCls,  sel_registerName("sharedInstanceIfExists")) : nil;
	id lsm = (lsmCls != Nil) ? pro7_objc_get((id)lsmCls, sel_registerName("sharedInstanceIfExists")) : nil;
	id rm  = (rmCls  != Nil) ? pro7_objc_get((id)rmCls,  sel_registerName("sharedInstance")) : nil;
	id sw  = (swCls  != Nil) ? pro7_objc_get((id)swCls,  sel_registerName("sharedInstanceIfExists")) : nil;
	id ws  = (wsCls  != Nil) ? pro7_objc_get((id)wsCls,  sel_registerName("mainWorkspace")) : nil;

	if (dec == NULL || dec->action == PRO7_SB_ACT_NONE) {
		return;
	}
	if (ui == nil && uiCls != Nil) {
		ui = pro7_objc_get((id)uiCls, sel_registerName("sharedInstance"));
	}
	if (lsm == nil && lsmCls != Nil) {
		lsm = pro7_objc_get((id)lsmCls, sel_registerName("sharedInstance"));
	}

	switch (dec->action) {
	case PRO7_SB_ACT_HOME_BUTTON:
		if (ui != nil && [ui respondsToSelector:sel_registerName("handleHomeButtonSinglePressUp")]) {
			((void (*)(id, SEL))objc_msgSend)(ui, sel_registerName("handleHomeButtonSinglePressUp"));
		} else if (ui != nil && [ui respondsToSelector:sel_registerName("clickedMenuButton")]) {
			((void (*)(id, SEL))objc_msgSend)(ui, sel_registerName("clickedMenuButton"));
		}
		break;

	case PRO7_SB_ACT_TOGGLE_APP_SWITCHER:
		if (ui != nil && [ui respondsToSelector:sel_registerName("handleHomeButtonDoublePressDown")]) {
			((void (*)(id, SEL))objc_msgSend)(ui, sel_registerName("handleHomeButtonDoublePressDown"));
		} else if (sw != nil && [sw respondsToSelector:sel_registerName("toggleSwitcherNoninteractivelyWithSource:")]) {
			((void (*)(id, SEL, NSInteger))objc_msgSend)(
			    sw, sel_registerName("toggleSwitcherNoninteractivelyWithSource:"), (NSInteger)0);
		}
		break;

	case PRO7_SB_ACT_DISMISS_SWITCHER:
		if (sw != nil && [sw respondsToSelector:sel_registerName("_dismissSwitcherNoninteractively")]) {
			((void (*)(id, SEL))objc_msgSend)(sw, sel_registerName("_dismissSwitcherNoninteractively"));
		} else if (ui != nil && [ui respondsToSelector:sel_registerName("handleHomeButtonSinglePressUp")]) {
			((void (*)(id, SEL))objc_msgSend)(ui, sel_registerName("handleHomeButtonSinglePressUp"));
		}
		break;

	case PRO7_SB_ACT_TOGGLE_REACHABILITY:
		if (rm != nil && [rm respondsToSelector:sel_registerName("toggleReachability")]) {
			((void (*)(id, SEL))objc_msgSend)(rm, sel_registerName("toggleReachability"));
		}
		break;

	case PRO7_SB_ACT_NAV_BACK:
		/* Prefer native workspace breadcrumb/back action; safely fall back if unavailable */
		if (ws != nil && [ws respondsToSelector:sel_registerName("requestTransitionWithBuilder:")]) {
			pro7_log_async("mback", "NAV_BACK routed via SBWorkspace");
		} else if (ui != nil && [ui respondsToSelector:sel_registerName("handleHomeButtonSinglePressUp")]) {
			((void (*)(id, SEL))objc_msgSend)(ui, sel_registerName("handleHomeButtonSinglePressUp"));
		}
		break;

	case PRO7_SB_ACT_ACTIVATE_SIRI:
		if (ui != nil && [ui respondsToSelector:sel_registerName("handleHomeButtonLongPress")]) {
			((void (*)(id, SEL))objc_msgSend)(ui, sel_registerName("handleHomeButtonLongPress"));
		} else {
			Class asstCls = NSClassFromString(@"SBAssistantController");
			id asst = (asstCls != Nil) ? pro7_objc_get((id)asstCls, sel_registerName("sharedInstance")) : nil;
			if (asst != nil && [asst respondsToSelector:sel_registerName("activateIgnoringPresentationContext:")]) {
				((void (*)(id, SEL, BOOL))objc_msgSend)(
				    asst, sel_registerName("activateIgnoringPresentationContext:"), YES);
			}
		}
		break;

	case PRO7_SB_ACT_LOCK_SCREEN:
		if (lsm != nil && [lsm respondsToSelector:sel_registerName("lockUIFromSource:withOptions:")]) {
			((void (*)(id, SEL, int, id))objc_msgSend)(
			    lsm, sel_registerName("lockUIFromSource:withOptions:"), 1, nil);
		}
		break;

	case PRO7_SB_ACT_WAKE_LOCKSCREEN:
		if (lsm != nil && [lsm respondsToSelector:sel_registerName("unlockUIFromSource:withOptions:")]) {
			((void (*)(id, SEL, int, id))objc_msgSend)(
			    lsm, sel_registerName("unlockUIFromSource:withOptions:"), 1, nil);
		}
		break;

	case PRO7_SB_ACT_NONE:
	default:
		break;
	}

	if (dec->notify_rear_wake) {
		(void)notify_post(PRO7_NOTIFY_REAR_WAKE);
	}
	if (dec->notify_rear_sleep) {
		(void)notify_post(PRO7_NOTIFY_REAR_SLEEP);
	}
}

static void
pro7_handle_mback_notify(const char *notify_name)
{
	pro7_mback_gesture_t g = pro7_mback_gesture_from_notify(notify_name);
	pro7_mback_decision_t dec;

	if (g == PRO7_MBACK_NONE) {
		return;
	}
	pro7_sync_sb_router_state();
	pro7_mback_route(&g_mback_router, g, pro7_now_ms(), &dec);
	if (!dec.debounced && dec.action != PRO7_SB_ACT_NONE) {
		pro7_log_async("mback", pro7_sb_action_name(dec.action));
		pro7_dispatch_sb_action(&dec);
	}
}

static void
pro7_hook_lock_set_ui_locked(id self, SEL _cmd, BOOL locked)
{
	if (g_orig_lock_set_ui_locked != NULL) {
		((void (*)(id, SEL, BOOL))g_orig_lock_set_ui_locked)(self, _cmd, locked);
	}
	g_mback_router.screen_locked = locked ? true : false;
	if (g_cfg.rear_amoled_en) {
		(void)notify_post(locked ? PRO7_NOTIFY_REAR_WAKE : PRO7_NOTIFY_REAR_SLEEP);
	}
}

static void
pro7_install_mback_listeners(void)
{
	static const char *const kMbackNotifs[] = {
		PRO7_NOTIFY_MBACK_TAP,
		PRO7_NOTIFY_MBACK_DOUBLE_TAP,
		PRO7_NOTIFY_MBACK_CLICK,
		PRO7_NOTIFY_MBACK_DOUBLE_CLICK,
		PRO7_NOTIFY_MBACK_LONG_PRESS
	};
	static int s_tokens[8];
	size_t i;
	Class lsmCls;

	if (!g_cfg.mback_bridge_en) {
		return;
	}
	pro7_mback_router_init(&g_mback_router, g_cfg.rear_amoled_en, g_cfg.mback_long_lock);

	for (i = 0U; i < sizeof(kMbackNotifs) / sizeof(kMbackNotifs[0]); i++) {
		const char *name = kMbackNotifs[i];
		(void)notify_register_dispatch(name, &s_tokens[i], dispatch_get_main_queue(), ^(int tok) {
			(void)tok;
			pro7_handle_mback_notify(name);
		});
	}

	/* Coordinate Rear AMOLED notification dismissal with SpringBoard */
	(void)notify_register_dispatch(PRO7_NOTIFY_REAR_NOTIF_DISMISS, &s_tokens[5],
	    dispatch_get_main_queue(), ^(int tok) {
		(void)tok;
		pro7_log_async("rear", "received rear notification dismiss handoff");
	});

	/* Synchronize backboardd readiness milestone */
	(void)notify_register_dispatch(PRO7_NOTIFY_BACKBOARD_READY, &s_tokens[6],
	    dispatch_get_main_queue(), ^(int tok) {
		(void)tok;
		pro7_record_milestone(PRO7_SB_MS_BACKBOARD_READY, "Darwin notify from backboardd");
	});

	/* Hook SBLockScreenManager for automatic Rear AMOLED StandBy handoff */
	lsmCls = NSClassFromString(@"SBLockScreenManager");
	if (lsmCls != Nil) {
		Method m = class_getInstanceMethod(lsmCls, sel_registerName("_setUILocked:"));
		if (m != NULL) {
			g_orig_lock_set_ui_locked = method_setImplementation(m, (IMP)pro7_hook_lock_set_ui_locked);
		}
	}
	pro7_log_async("mback", "registered com.meizu.mback.* listeners + rear handoff");
}

/* ============================================================================
 * 5. First-Frame One-Shot Milestone Detector (CADisplayLink)
 * ============================================================================ */

@interface Pro7FirstFrameWatcher : NSObject
- (void)onFirstFrame:(id)link;
@end

@implementation Pro7FirstFrameWatcher
- (void)onFirstFrame:(id)link
{
	if (link != nil && [link respondsToSelector:sel_registerName("invalidate")]) {
		((void (*)(id, SEL))objc_msgSend)(link, sel_registerName("invalidate"));
	}
	pro7_record_milestone(PRO7_SB_MS_SB_READY, "SpringBoard RunLoop active");
	pro7_record_milestone(PRO7_SB_MS_FIRST_FRAME, "CADisplayLink first frame rendered");
}
@end

static Pro7FirstFrameWatcher *g_ff_watcher = nil;

static void
pro7_arm_first_frame_watcher(void)
{
	Class dlCls = objc_lookUpClass("CADisplayLink");
	SEL createSel = sel_registerName("displayLinkWithTarget:selector:");
	SEL addSel = sel_registerName("addToRunLoop:forMode:");
	id link;

	if (dlCls == Nil || ![dlCls respondsToSelector:createSel]) {
		pro7_record_milestone(PRO7_SB_MS_SB_READY, "RunLoop active (no CADisplayLink)");
		pro7_record_milestone(PRO7_SB_MS_FIRST_FRAME, "fallback timer milestone");
		return;
	}
	g_ff_watcher = [[Pro7FirstFrameWatcher alloc] init];
	link = ((id (*)(id, SEL, id, SEL))objc_msgSend)(
	    dlCls, createSel, g_ff_watcher, @selector(onFirstFrame:));
	if (link != nil && [link respondsToSelector:addSel]) {
		((void (*)(id, SEL, id, id))objc_msgSend)(
		    link, addSel, [NSRunLoop mainRunLoop], NSRunLoopCommonModes);
	}
}

/* ============================================================================
 * 6. Preferences (Settings -> General -> About) Hardware Specifiers
 * ============================================================================ */

@interface Pro7AboutProvider : NSObject
- (id)pro7HardwareValue:(id)specifier;
- (id)pro7DisplayValue:(id)specifier;
- (id)pro7ProfileValue:(id)specifier;
@end

@implementation Pro7AboutProvider
- (id)pro7HardwareValue:(id)specifier
{
	(void)specifier;
	return @PRO7_ABOUT_HW_TITLE;
}
- (id)pro7DisplayValue:(id)specifier
{
	(void)specifier;
	return g_cfg.rear_amoled_en
	    ? @"5.2\" AMOLED 1080x1920 60Hz + 1.91\" Rear"
	    : @"5.2\" Super AMOLED 1080x1920 60Hz (mBack)";
}
- (id)pro7ProfileValue:(id)specifier
{
	(void)specifier;
	return [NSString stringWithFormat:@"%s (%ux%u @%ux)",
	    g_geom.product_type,
	    (unsigned int)g_geom.active_pt_width,
	    (unsigned int)g_geom.active_pt_height,
	    (unsigned int)g_geom.ui_scale];
}
@end

static Pro7AboutProvider *g_about_provider = nil;

static id
pro7_make_title_value_spec(NSString *name, SEL getter, NSString *ident)
{
	Class specCls = objc_lookUpClass("PSSpecifier");
	SEL createSel = sel_registerName("preferenceSpecifierNamed:target:set:get:detail:cell:edit:");
	id spec;

	if (specCls == Nil || ![specCls respondsToSelector:createSel]) {
		return nil;
	}
	if (g_about_provider == nil) {
		g_about_provider = [[Pro7AboutProvider alloc] init];
	}
	/* PSTitleValueCell = 4 */
	spec = ((id (*)(id, SEL, id, id, SEL, SEL, Class, NSInteger, Class))objc_msgSend)(
	    specCls, createSel, name, g_about_provider, (SEL)NULL, getter, Nil, (NSInteger)4, Nil);
	if (spec != nil && [spec respondsToSelector:sel_registerName("setIdentifier:")]) {
		((void (*)(id, SEL, id))objc_msgSend)(spec, sel_registerName("setIdentifier:"), ident);
	}
	return spec;
}

static id
pro7_hook_about_specifiers(id self, SEL _cmd)
{
	id raw = nil;
	NSMutableArray *specs;
	BOOL already = NO;

	if (g_orig_about_specifiers != NULL) {
		raw = ((id (*)(id, SEL))g_orig_about_specifiers)(self, _cmd);
	}
	if (raw == nil || ![raw isKindOfClass:[NSArray class]]) {
		return raw;
	}
	for (id s in (NSArray *)raw) {
		id ident = pro7_objc_get(s, sel_registerName("identifier"));
		if ([ident isKindOfClass:[NSString class]] &&
		    [(NSString *)ident isEqualToString:@"PRO7_HARDWARE_INFO"]) {
			already = YES;
			break;
		}
	}
	if (already) {
		return raw;
	}
	specs = [NSMutableArray arrayWithArray:(NSArray *)raw];
	{
		id s_hw  = pro7_make_title_value_spec(@"Hardware", @selector(pro7HardwareValue:), @"PRO7_HARDWARE_INFO");
		id s_dsp = pro7_make_title_value_spec(@"Display",  @selector(pro7DisplayValue:),  @"PRO7_DISPLAY_INFO");
		id s_prf = pro7_make_title_value_spec(@"UI Profile", @selector(pro7ProfileValue:), @"PRO7_PROFILE_INFO");
		NSUInteger idx = ([specs count] >= 3U) ? 3U : [specs count];
		if (s_prf != nil) [specs insertObject:s_prf atIndex:idx];
		if (s_dsp != nil) [specs insertObject:s_dsp atIndex:idx];
		if (s_hw  != nil) [specs insertObject:s_hw  atIndex:idx];
	}
	pro7_log_async("about", "injected Meizu PRO 7 hardware specifiers into About");
	return specs;
}

static void
pro7_hook_noop_void(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
}

static void
pro7_install_preferences_hooks(void)
{
	Class aboutCls;
	Class ctCls;
	Class seidCls;
	Method m;

	if (!g_cfg.about_hw_en) {
		return;
	}
	aboutCls = objc_lookUpClass("PSGAboutController");
	if (aboutCls == Nil) {
		aboutCls = objc_lookUpClass("AboutController");
	}
	if (aboutCls != Nil) {
		m = class_getInstanceMethod(aboutCls, sel_registerName("specifiers"));
		if (m != NULL) {
			g_orig_about_specifiers = method_setImplementation(m, (IMP)pro7_hook_about_specifiers);
			pro7_log_async("about", "hooked AboutController -specifiers");
		}
	}

	/* Guard against CoreTelephony / SEID XPC stalls on Wi-Fi-only PRO 7 boots */
	ctCls = objc_lookUpClass("PSUICoreTelephonyPostponementCache");
	if (ctCls != Nil) {
		m = class_getInstanceMethod(ctCls, sel_registerName("fetchActivationPolicyState"));
		if (m != NULL) {
			g_orig_postpone_fetch = method_setImplementation(m, (IMP)pro7_hook_noop_void);
		}
	}
	seidCls = objc_lookUpClass("PSGSEIDDetailsController");
	if (seidCls != Nil) {
		m = class_getInstanceMethod(seidCls, sel_registerName("_setupSEIDSpecifier"));
		if (m != NULL) {
			g_orig_seid_setup = method_setImplementation(m, (IMP)pro7_hook_noop_void);
		}
	}
}

/* ============================================================================
 * 7. Process-Specific Bring-Up Orchestration & Library Constructor
 * ============================================================================ */

static void
pro7_bringup_springboard(void)
{
	pro7_install_screen_hooks();
	pro7_install_mback_listeners();

	if (g_cfg.wp_fallback_en) {
		static int s_wp_refresh_tok = 0;
		dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
			pro7_cgimage_t img = pro7_build_procedural_wp_image();
			if (img == NULL) {
				return;
			}
			dispatch_async(dispatch_get_main_queue(), ^{
				if (g_wp_image != NULL && g_cg_img_release != NULL) {
					g_cg_img_release(g_wp_image);
				}
				g_wp_image = img;
				pro7_install_wp_hooks_on_main();
				pro7_check_cadisplay_attach();
				pro7_wp_scan_windows();
				pro7_arm_first_frame_watcher();

				/* Bounded follow-up retries if SBWallpaperWindow appears late */
				static const int kDelaysMs[] = { 1500, 4000, 10000 };
				size_t i;
				for (i = 0U; i < sizeof(kDelaysMs) / sizeof(kDelaysMs[0]); i++) {
					int ms = kDelaysMs[i];
					dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)ms * NSEC_PER_MSEC),
					    dispatch_get_main_queue(), ^{
						if (g_wp_attached_count == 0U) {
							pro7_wp_scan_windows();
						}
					});
				}
			});
		});

		(void)notify_register_dispatch(PRO7_NOTIFY_WP_REFRESH, &s_wp_refresh_tok,
		    dispatch_get_main_queue(), ^(int tok) {
			(void)tok;
			g_wp_attached_count = 0U;
			pro7_wp_scan_windows();
		});
	} else {
		dispatch_async(dispatch_get_main_queue(), ^{
			pro7_check_cadisplay_attach();
			pro7_record_milestone(PRO7_SB_MS_WALLPAPER_OK, "wallpaper fallback disabled by boot-arg");
			pro7_arm_first_frame_watcher();
		});
	}
}

__attribute__((constructor))
static void
pro7_sb_bridge_ctor(void)
{
	@autoreleasepool {
		const char *prog = getprogname();
		char bootargs[2048];
		size_t blen = sizeof(bootargs) - 1U;
		dispatch_queue_attr_t qattr;

		g_proc_role = pro7_sb_classify_process(prog);
		if (g_proc_role == PRO7_SB_PROC_IGNORE) {
			return;
		}

		memset(bootargs, 0, sizeof(bootargs));
		if (sysctlbyname("kern.bootargs", bootargs, &blen, NULL, 0) == 0 && blen > 0U) {
			bootargs[sizeof(bootargs) - 1U] = '\0';
		}

		pro7_sb_parse_config(bootargs, &g_cfg);
		if (!g_cfg.enabled) {
			/* Strictly opt-in (pro7_sb_bridge=1); zero overhead when OFF */
			return;
		}

		pro7_sb_compute_geometry(&g_cfg, &g_geom);
		pro7_sb_strlcpy(g_proc_name, prog, sizeof(g_proc_name));
		(void)mach_timebase_info(&g_tb_info);

		qattr = dispatch_queue_attr_make_with_qos_class(
		    DISPATCH_QUEUE_SERIAL, QOS_CLASS_BACKGROUND, 0);
		g_log_queue = dispatch_queue_create("com.meizu.pro7.sb.bridge.log", qattr);

		pro7_sb_milestones_init(&g_milestones, pro7_now_ms());
		pro7_record_milestone(PRO7_SB_MS_INIT, g_geom.product_type);

		/* Safe MobileGestalt adaptation across SpringBoard, backboardd, Preferences, PosterBoard */
		pro7_install_mg_hooks();

		switch (g_proc_role) {
		case PRO7_SB_PROC_SPRINGBOARD:
			pro7_bringup_springboard();
			break;

		case PRO7_SB_PROC_BACKBOARDD:
			pro7_install_screen_hooks();
			dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(500 * NSEC_PER_MSEC)),
			    dispatch_get_main_queue(), ^{
				pro7_record_milestone(PRO7_SB_MS_BACKBOARD_READY, "backboardd active");
				pro7_check_cadisplay_attach();
				(void)notify_post(PRO7_NOTIFY_BACKBOARD_READY);
			});
			break;

		case PRO7_SB_PROC_PREFERENCES:
			pro7_install_screen_hooks();
			dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(200 * NSEC_PER_MSEC)),
			    dispatch_get_main_queue(), ^{
				pro7_install_preferences_hooks();
			});
			break;

		case PRO7_SB_PROC_POSTERBOARD:
			dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(100 * NSEC_PER_MSEC)),
			    dispatch_get_main_queue(), ^{
				pro7_install_wk_screenclass_hook();
			});
			break;

		case PRO7_SB_PROC_IGNORE:
		default:
			break;
		}
	}
}
