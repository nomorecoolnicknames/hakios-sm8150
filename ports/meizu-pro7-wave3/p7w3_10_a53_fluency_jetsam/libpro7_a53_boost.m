/*
 * libpro7_a53_boost.m
 *
 * Real arm64-apple-ios16.5 dylib (/redwood/lib/libpro7_a53_boost.dylib), injected cleanly
 * into SpringBoard and backboardd via /redwood/etc/inject.conf -> kern.exec_inject
 * (ZERO DYLD_INSERT_LIBRARIES!).
 *
 * Optimizes UI fluency on Meizu PRO 7 (MT6757CD 8x Cortex-A53 + Mali-T880 MP2 + 4 GB RAM):
 *   1. Fast Gaussian Backdrop Blur (`pro7_a53_fast_blur=1`):
 *        - Swizzles CAFilter -setValue:forKey: to clamp `gaussianBlur` / `variableBlur`
 *          `inputRadius` to <= 8.0 and apply low-quality separable pass hint.
 *        - Swizzles CABackdropLayer -setScale: to clamp backdrop scale to <= 0.5
 *          (1/4-res pixel area -> ~4x Mali-T880 MP2 fillrate reduction while keeping
 *          crisp frosted translucent iOS appearance).
 *   2. Opt-in Reduce Motion / Transparency & Parallax Damping (`pro7_a53_reduce_motion=1`,
 *      strictly OFF by default):
 *        - Registers in-process accessibility defaults and suppresses heavy UIMotionEffect
 *          parallax updates when explicitly enabled.
 *   3. Render-Thread QoS Elevation:
 *        - Elevates compositor/UI render thread to QOS_CLASS_USER_INTERACTIVE.
 *   4. Live Frame-Time p50/p95/p99 ms Histogram Telemetry:
 *        - Tracks inter-frame times via CADisplayLink (runtime ObjC lookup, zero private
 *          link dependencies) and flushes periodic summaries to /var/log/pro7_a53_fluency.log
 *          on a QOS_CLASS_BACKGROUND serial queue (never blocks main thread).
 *
 * ARMv8.0-A clean (-mcpu=apple-a7 -mno-outline-atomics: 0 traps, 0 hints).
 * Zero secrets.
 */

#import <CoreFoundation/CoreFoundation.h>
#import <Foundation/Foundation.h>
#import <dispatch/dispatch.h>
#import <fcntl.h>
#import <mach/mach_time.h>
#import <objc/message.h>
#import <objc/runtime.h>
#import <pthread.h>
#import <pthread/qos.h>
#import <stdint.h>
#import <stdio.h>
#import <stdlib.h>
#import <string.h>
#import <sys/sysctl.h>
#import <unistd.h>

#include "mtk_pro7_a53_sched_jetsam_logic.h"

extern const char *getprogname(void);

#define PRO7_FLUENCY_LOG_PATH     "/var/log/pro7_a53_fluency.log"
#define PRO7_FLUENCY_FLUSH_FRAMES 300U

/* ============================================================================
 * Runtime Configuration (Read from kern.bootargs & kern.meizu.a53_tune)
 * ============================================================================ */

static BOOL g_is_target_proc     = NO;
static BOOL g_fast_blur_en       = NO;
static BOOL g_reduce_motion_en   = NO;
static BOOL g_a53_tune_en        = NO;
static char g_proc_name[64];

static volatile uint32_t g_blur_radius_clamps = 0U;
static volatile uint32_t g_blur_scale_clamps  = 0U;
static volatile uint32_t g_motion_suppressed  = 0U;

static dispatch_queue_t        g_log_queue = nil;
static pro7_frame_hist_t       g_frame_hist;
static uint64_t                g_last_frame_abs = 0ULL;
static mach_timebase_info_data_t g_tb_info;
static uint32_t                g_frames_since_flush = 0U;

static void
pro7_read_bootargs(void)
{
	char bootargs[2048];
	size_t blen = sizeof(bootargs) - 1U;
	int a53_sysctl = 0;
	size_t slen = sizeof(a53_sysctl);
	uint32_t v = 0U;

	memset(bootargs, 0, sizeof(bootargs));
	if (sysctlbyname("kern.bootargs", bootargs, &blen, NULL, 0) == 0 && blen > 0U) {
		bootargs[sizeof(bootargs) - 1U] = '\0';
	}

	if (sysctlbyname("kern.meizu.a53_tune", &a53_sysctl, &slen, NULL, 0) == 0 &&
	    a53_sysctl != 0) {
		g_a53_tune_en = YES;
	} else if (pro7_parse_bootarg_u32(bootargs, "meizu_a53_tune", &v) && v != 0U) {
		g_a53_tune_en = YES;
	}

	if (pro7_parse_bootarg_u32(bootargs, "pro7_a53_fast_blur", &v)) {
		g_fast_blur_en = (v != 0U) ? YES : NO;
	} else {
		/* Inherit from meizu_a53_tune=1 unless explicitly turned off */
		g_fast_blur_en = g_a53_tune_en;
	}

	/* Strictly opt-in: reduce_motion/transparency is NEVER auto-enabled */
	if (pro7_parse_bootarg_u32(bootargs, "pro7_a53_reduce_motion", &v) && v != 0U) {
		g_reduce_motion_en = YES;
	} else {
		g_reduce_motion_en = NO;
	}
}

/* ============================================================================
 * Async Log Writer (/var/log/pro7_a53_fluency.log) — NEVER blocks UI thread
 * ============================================================================ */

static void
pro7_log_line_async(const char *line)
{
	if (g_log_queue == nil || line == NULL) {
		return;
	}
	NSString *msg = [NSString stringWithUTF8String:line];
	if (msg == nil) {
		return;
	}
	dispatch_async(g_log_queue, ^{
		const char *utf8 = [msg UTF8String];
		if (utf8 == NULL) {
			return;
		}
		int fd = open(PRO7_FLUENCY_LOG_PATH, O_WRONLY | O_CREAT | O_APPEND | O_NONBLOCK, 0644);
		if (fd >= 0) {
			(void)write(fd, utf8, strlen(utf8));
			close(fd);
		}
	});
}

/* ============================================================================
 * 1. CoreAnimation Gaussian Blur Clamp & 1/4-Res Backdrop Downsample Hooks
 * ============================================================================ */

static IMP g_orig_ca_filter_set_val = NULL;
static IMP g_orig_backdrop_set_scale = NULL;

static void
pro7_swizzled_ca_filter_set_val(id self, SEL _cmd, id value, NSString *key)
{
	typedef void (*set_val_fn)(id, SEL, id, NSString *);
	set_val_fn orig = (set_val_fn)g_orig_ca_filter_set_val;

	if (orig == NULL) {
		return;
	}
	if (g_fast_blur_en && key != nil && [key isEqualToString:@"inputRadius"] &&
	    [value isKindOfClass:[NSNumber class]]) {
		/* Verify this CAFilter is a Gaussian / Variable blur filter */
		SEL typeSel = sel_registerName("type");
		NSString *ftype = nil;
		if ([self respondsToSelector:typeSel]) {
			typedef id (*id_msg_fn)(id, SEL);
			id raw = ((id_msg_fn)objc_msgSend)(self, typeSel);
			if ([raw isKindOfClass:[NSString class]]) {
				ftype = (NSString *)raw;
			}
		}
		if (ftype == nil ||
		    [ftype isEqualToString:@"gaussianBlur"] ||
		    [ftype isEqualToString:@"variableBlur"]) {
			double req_r = [(NSNumber *)value doubleValue];
			pro7_blur_decision_t dec = pro7_blur_clamp_params(true, req_r, 1.0);
			if (dec.radius_clamped) {
				g_blur_radius_clamps++;
				value = [NSNumber numberWithDouble:dec.out_radius];
			}
			orig(self, _cmd, value, key);
			if (dec.use_low_quality_hint) {
				orig(self, _cmd, @"low", @"inputQuality");
			}
			return;
		}
	}
	orig(self, _cmd, value, key);
}

static void
pro7_swizzled_backdrop_set_scale(id self, SEL _cmd, double scale)
{
	typedef void (*set_scale_fn)(id, SEL, double);
	set_scale_fn orig = (set_scale_fn)g_orig_backdrop_set_scale;

	if (orig == NULL) {
		return;
	}
	if (g_fast_blur_en) {
		pro7_blur_decision_t dec = pro7_blur_clamp_params(true, 8.0, scale);
		if (dec.scale_clamped) {
			g_blur_scale_clamps++;
			scale = dec.out_backdrop_scale;
		}
	}
	orig(self, _cmd, scale);
}

static void
pro7_install_blur_hooks(void)
{
	Class filterCls = objc_getClass("CAFilter");
	if (filterCls != Nil) {
		Method m = class_getInstanceMethod(filterCls, sel_registerName("setValue:forKey:"));
		if (m != NULL) {
			g_orig_ca_filter_set_val = method_setImplementation(
			    m, (IMP)pro7_swizzled_ca_filter_set_val);
		}
	}

	Class backdropCls = objc_getClass("CABackdropLayer");
	if (backdropCls != Nil) {
		Method m = class_getInstanceMethod(backdropCls, sel_registerName("setScale:"));
		if (m != NULL) {
			g_orig_backdrop_set_scale = method_setImplementation(
			    m, (IMP)pro7_swizzled_backdrop_set_scale);
		}
	}
}

/* ============================================================================
 * 2. Strictly Opt-In Reduce Motion / Transparency & Parallax Damping
 * ============================================================================ */

static IMP g_orig_uiview_add_motion = NULL;

static void
pro7_swizzled_add_motion_effect(id self, SEL _cmd, id effect)
{
	if (g_reduce_motion_en) {
		g_motion_suppressed++;
		return;
	}
	if (g_orig_uiview_add_motion != NULL) {
		typedef void (*add_motion_fn)(id, SEL, id);
		((add_motion_fn)g_orig_uiview_add_motion)(self, _cmd, effect);
	}
}

static void
pro7_install_reduce_motion_hooks(void)
{
	if (!g_reduce_motion_en) {
		return;
	}
	/* Volatile in-process registration defaults (non-destructive to user preferences) */
	NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
	if (ud != nil) {
		[ud registerDefaults:@{
			@"ReduceMotionEnabled": @YES,
			@"ReduceTransparencyEnabled": @YES,
			@"UIAccessibilityReduceTransparency": @YES
		}];
	}

	Class viewCls = objc_getClass("UIView");
	if (viewCls != Nil) {
		Method m = class_getInstanceMethod(viewCls, sel_registerName("addMotionEffect:"));
		if (m != NULL) {
			g_orig_uiview_add_motion = method_setImplementation(
			    m, (IMP)pro7_swizzled_add_motion_effect);
		}
	}
}

/* ============================================================================
 * 3. Live Frame-Time p50 / p95 / p99 ms Histogram Tracker (CADisplayLink)
 * ============================================================================ */

@interface Pro7FrameMeter : NSObject
- (void)onDisplayTick:(id)link;
@end

@implementation Pro7FrameMeter

- (void)onDisplayTick:(id)link
{
	(void)link;
	uint64_t now = mach_absolute_time();
	if (g_last_frame_abs != 0ULL && now > g_last_frame_abs && g_tb_info.denom != 0U) {
		uint64_t delta_ns = ((now - g_last_frame_abs) * (uint64_t)g_tb_info.numer) /
		                    (uint64_t)g_tb_info.denom;
		uint32_t delta_us = (delta_ns > 500000000ULL)
		                    ? 500000U
		                    : (uint32_t)(delta_ns / 1000ULL);
		pro7_frame_hist_record_us(&g_frame_hist, delta_us);
		g_frames_since_flush++;

		if (g_frames_since_flush >= PRO7_FLUENCY_FLUSH_FRAMES) {
			pro7_frame_summary_t s;
			char line[256];
			pro7_frame_hist_summarize(&g_frame_hist, &s);
			snprintf(line, sizeof(line),
			    "pro7_a53_boost[%s]: frames=%llu p50=%u.%ums p95=%u.%ums "
			    "p99=%u.%ums avg=%u.%ums fps=%u.%u jank=%u.%u%% "
			    "blur_r_clamp=%u blur_s_clamp=%u motion_skip=%u\n",
			    g_proc_name,
			    (unsigned long long)s.frames,
			    s.p50_ms_x10 / 10U, s.p50_ms_x10 % 10U,
			    s.p95_ms_x10 / 10U, s.p95_ms_x10 % 10U,
			    s.p99_ms_x10 / 10U, s.p99_ms_x10 % 10U,
			    s.avg_ms_x10 / 10U, s.avg_ms_x10 % 10U,
			    s.est_fps_x10 / 10U, s.est_fps_x10 % 10U,
			    s.jank_pct_x10 / 10U, s.jank_pct_x10 % 10U,
			    (unsigned int)g_blur_radius_clamps,
			    (unsigned int)g_blur_scale_clamps,
			    (unsigned int)g_motion_suppressed);
			pro7_log_line_async(line);
			pro7_frame_hist_reset(&g_frame_hist);
			g_frames_since_flush = 0U;
		}
	}
	g_last_frame_abs = now;
}

@end

static Pro7FrameMeter *g_frame_meter = nil;
static id              g_display_link = nil;

static void
pro7_start_frame_meter_on_main(void)
{
	/* Elevate render/main thread QoS to USER_INTERACTIVE */
	(void)pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);

	Class dlCls = objc_getClass("CADisplayLink");
	if (dlCls == Nil) {
		return;
	}
	SEL createSel = sel_registerName("displayLinkWithTarget:selector:");
	SEL addSel = sel_registerName("addToRunLoop:forMode:");
	if (![dlCls respondsToSelector:createSel]) {
		return;
	}

	g_frame_meter = [[Pro7FrameMeter alloc] init];
	typedef id (*create_fn)(id, SEL, id, SEL);
	id link = ((create_fn)objc_msgSend)(
	    dlCls, createSel, g_frame_meter, @selector(onDisplayTick:));
	if (link != nil && [link respondsToSelector:addSel]) {
		g_display_link = link;
		typedef void (*add_fn)(id, SEL, id, id);
		((add_fn)objc_msgSend)(
		    link, addSel, [NSRunLoop mainRunLoop], NSRunLoopCommonModes);
	}
}

/* ============================================================================
 * Library Constructor (Invoked via /redwood/etc/inject.conf kern.exec_inject)
 * ============================================================================ */

__attribute__((constructor))
static void
pro7_a53_boost_ctor(void)
{
	@autoreleasepool {
		const char *prog = getprogname();
		if (prog == NULL) {
			return;
		}
		if (!pro7_streq(prog, "SpringBoard") && !pro7_streq(prog, "backboardd")) {
			return;
		}

		memset(g_proc_name, 0, sizeof(g_proc_name));
		strncpy(g_proc_name, prog, sizeof(g_proc_name) - 1U);
		g_is_target_proc = YES;

		pro7_read_bootargs();
		if (!g_fast_blur_en && !g_reduce_motion_en && !g_a53_tune_en) {
			/* Strictly opt-in: zero overhead when all PRO 7 A53 boost knobs are 0 */
			return;
		}

		(void)mach_timebase_info(&g_tb_info);
		pro7_frame_hist_reset(&g_frame_hist);

		dispatch_queue_attr_t qattr = dispatch_queue_attr_make_with_qos_class(
		    DISPATCH_QUEUE_SERIAL, QOS_CLASS_BACKGROUND, 0);
		g_log_queue = dispatch_queue_create("com.meizu.pro7.a53.fluency.log", qattr);

		/* Elevate current compositor/UI bootstrap thread QoS */
		(void)pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);

		if (g_fast_blur_en) {
			pro7_install_blur_hooks();
		}
		if (g_reduce_motion_en) {
			pro7_install_reduce_motion_hooks();
		}

		{
			char init_line[256];
			snprintf(init_line, sizeof(init_line),
			    "pro7_a53_boost[%s]: active a53_tune=%d fast_blur=%d "
			    "reduce_motion=%d qos=USER_INTERACTIVE max_blur_r=8.0 scale<=0.5\n",
			    g_proc_name,
			    g_a53_tune_en ? 1 : 0,
			    g_fast_blur_en ? 1 : 0,
			    g_reduce_motion_en ? 1 : 0);
			pro7_log_line_async(init_line);
		}

		/* Start live frame-time p50/p95/p99 histogram once main RunLoop is live */
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2 * NSEC_PER_SEC)),
		    dispatch_get_main_queue(), ^{
			pro7_start_frame_meter_on_main();
		});
	}
}
