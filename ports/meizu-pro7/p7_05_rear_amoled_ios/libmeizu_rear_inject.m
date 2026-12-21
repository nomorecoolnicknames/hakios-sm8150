/*
 * libmeizu_rear_inject.m
 *
 * Lean iOS 16.5 Objective-C dylib injector (/redwood/lib/libmeizu_rear_inject.dylib)
 * loaded into SpringBoard and Camera.app via HakiOS kern.exec_inject (/redwood/etc/inject.conf).
 *
 * Forwards native iOS 16.5 system events to meizu_rear_iosd over a non-blocking
 * AF_UNIX SOCK_DGRAM socket (/var/run/meizu-rear.sock):
 *   - SpringBoard lock state, battery/cellular/Wi-Fi status (SBLockScreenManager /
 *     SBCoverSheetPresentationManager + com.apple.springboard.lockstate)
 *   - Notification banners (BBServer & NCNotificationDispatcher)
 *   - MediaRemote Now Playing metadata & remote transport control (Prev/Play-Pause/Next)
 *   - Incoming Call state & Answer/Decline callbacks (TUCallCenter / apphangd)
 *   - Camera.app rear selfie-mirror activation & remote shutter trigger (CAMViewfinderViewController)
 *
 * STRICT SAFETY:
 *   - NEVER blocks SpringBoard or Camera main thread (non-blocking SOCK_DGRAM on dedicated
 *     QOS_CLASS_UTILITY serial queue; silently drops if meizu_rear_iosd is absent).
 *   - Runtime-checked ObjC selectors (zero crashes if private class/selector varies).
 *   - Compiled strictly ARMv8.0-A clean (-mcpu=apple-a7 -mno-outline-atomics: 0 LSE/PAN/PAC/FP16).
 *   - Strict peripheral hygiene. ZERO secrets.
 */

#import <CoreFoundation/CoreFoundation.h>
#import <Foundation/Foundation.h>
#import <dispatch/dispatch.h>
#import <dlfcn.h>
#import <errno.h>
#import <fcntl.h>
#import <notify.h>
#import <objc/message.h>
#import <objc/runtime.h>
#import <stdint.h>
#import <stdio.h>
#import <stdlib.h>
#import <string.h>
#import <sys/socket.h>
#import <sys/sysctl.h>
#import <sys/un.h>
#import <unistd.h>

#include "meizu_rear_ui_logic.h"

extern const char *getprogname(void);

/* ============================================================================
 * Non-Blocking AF_UNIX SOCK_DGRAM Client (NEVER blocks SpringBoard main thread)
 * ============================================================================ */

static dispatch_queue_t g_ipc_queue = nil;
static int              g_sock_fd   = -1;
static struct sockaddr_un g_dst_addr;
static uint32_t         g_ipc_seq   = 1U;

static void
meizu_ipc_init_socket(void)
{
	int fd;
	int one = 1;
	int flags;

	if (g_sock_fd >= 0) {
		return;
	}
	fd = socket(AF_UNIX, SOCK_DGRAM, 0);
	if (fd < 0) {
		return;
	}
	flags = fcntl(fd, F_GETFL, 0);
	if (flags >= 0) {
		(void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	}
	(void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));

	memset(&g_dst_addr, 0, sizeof(g_dst_addr));
	g_dst_addr.sun_family = AF_UNIX;
	meizu_ui_strlcpy(g_dst_addr.sun_path, MEIZU_REAR_SOCK_PATH, sizeof(g_dst_addr.sun_path));
	g_sock_fd = fd;
}

static void
meizu_ipc_send_async(meizu_rear_ipc_type_t type, const void *payload, size_t payload_len)
{
	meizu_rear_ipc_msg_t msg;
	size_t hdr_sz = meizu_rear_ipc_header_size();

	if (g_ipc_queue == nil || payload_len > sizeof(msg.u)) {
		return;
	}
	meizu_ui_memzero(&msg, sizeof(msg));
	msg.magic       = MEIZU_REAR_IPC_MAGIC;
	msg.version     = MEIZU_REAR_IPC_VERSION;
	msg.msg_type    = (uint16_t)type;
	msg.payload_len = (uint32_t)payload_len;
	if (payload != NULL && payload_len > 0U) {
		meizu_ui_memcpy(&msg.u, payload, payload_len);
	}

	dispatch_async(g_ipc_queue, ^{
		meizu_rear_ipc_msg_t pkt = msg;
		if (g_sock_fd < 0) {
			meizu_ipc_init_socket();
		}
		if (g_sock_fd < 0) {
			return;
		}
		pkt.seq = g_ipc_seq++;
		(void)sendto(g_sock_fd, &pkt, hdr_sz + (size_t)pkt.payload_len,
		             MSG_DONTWAIT,
		             (const struct sockaddr *)&g_dst_addr,
		             (socklen_t)sizeof(g_dst_addr));
	});
}

static void
copy_nsstring(NSString *s, char *dst, size_t cap)
{
	const char *utf8;
	if (dst == NULL || cap == 0U) {
		return;
	}
	dst[0] = '\0';
	if (s == nil || ![s isKindOfClass:[NSString class]]) {
		return;
	}
	utf8 = [s UTF8String];
	if (utf8 != NULL) {
		meizu_ui_strlcpy(dst, utf8, cap);
	}
}

static int
read_sysctl_i32(const char *name, int fallback)
{
	int v = fallback;
	size_t sz = sizeof(v);
	if (sysctlbyname(name, &v, &sz, NULL, 0) != 0) {
		return fallback;
	}
	return v;
}

static uint16_t
badge_color_for_section(const char *sec)
{
	if (sec == NULL) {
		return meizu_ui_rgb565(10U, 132U, 255U);
	}
	if (strstr(sec, "MobileSMS") != NULL || strstr(sec, "Message") != NULL) {
		return meizu_ui_rgb565(48U, 209U, 88U);  /* Messages green */
	}
	if (strstr(sec, "mobilemail") != NULL || strstr(sec, "Mail") != NULL) {
		return meizu_ui_rgb565(10U, 132U, 255U); /* Mail blue */
	}
	if (strstr(sec, "mobilephone") != NULL || strstr(sec, "Phone") != NULL) {
		return meizu_ui_rgb565(48U, 209U, 88U);  /* Phone green */
	}
	if (strstr(sec, "Calendar") != NULL) {
		return meizu_ui_rgb565(255U, 69U, 58U);  /* Calendar red */
	}
	return meizu_ui_rgb565(255U, 159U, 10U);         /* iOS amber */
}

/* ============================================================================
 * SpringBoard Integration: Lock State, Notifications, MediaRemote & Calls
 * ============================================================================ */

static uint8_t g_sb_locked = 1U;
static IMP     g_orig_set_ui_locked = NULL;
static IMP     g_orig_bb_publish_bulletin = NULL;
static IMP     g_orig_nc_post_request = NULL;

static void
sb_push_lock_state(uint8_t locked)
{
	meizu_ipc_lock_state_t st;
	int soc  = read_sysctl_i32("kern.hakios.battery_soc", 85);
	int chg  = read_sysctl_i32("kern.hakios.battery_charging", 0);
	int bars = read_sysctl_i32("kern.hakios.cellular_bars", 4);

	meizu_ui_memzero(&st, sizeof(st));
	g_sb_locked    = locked ? 1U : 0U;
	st.locked      = g_sb_locked;
	st.screen_on   = locked ? 0U : 1U;
	st.battery_pct = (uint8_t)(soc < 0 ? 85 : (soc > 100 ? 100 : soc));
	st.charging    = chg > 0 ? 1U : 0U;
	st.cell_bars   = (uint8_t)(bars < 0 ? 0 : (bars > 4 ? 4 : bars));
	st.wifi_bars   = 3U;

	meizu_ipc_send_async(MEIZU_IPC_LOCK_STATE, &st, sizeof(st));
}

static void
hook_sb_set_ui_locked(id self, SEL _cmd, BOOL locked)
{
	if (g_orig_set_ui_locked != NULL) {
		((void (*)(id, SEL, BOOL))g_orig_set_ui_locked)(self, _cmd, locked);
	}
	sb_push_lock_state(locked ? 1U : 0U);
}

static void
sb_extract_and_send_notif(NSString *sectionID, NSString *title, NSString *message)
{
	meizu_ipc_notification_t n;
	char sec_buf[64];
	const char *short_app;

	meizu_ui_memzero(&n, sizeof(n));
	copy_nsstring(sectionID, sec_buf, sizeof(sec_buf));
	short_app = strrchr(sec_buf, '.');
	short_app = (short_app != NULL && short_app[1] != '\0') ? (short_app + 1) : sec_buf;
	if (short_app[0] == '\0') {
		short_app = "iOS";
	}

	meizu_ui_strlcpy(n.app_badge, short_app, sizeof(n.app_badge));
	copy_nsstring(title, n.title, sizeof(n.title));
	copy_nsstring(message, n.preview, sizeof(n.preview));
	meizu_ui_strlcpy(n.timestamp, "NOW", sizeof(n.timestamp));
	n.badge_rgb565 = badge_color_for_section(sec_buf);
	n.unread_count = 1U;

	meizu_ipc_send_async(MEIZU_IPC_NOTIFICATION, &n, sizeof(n));
}

/* Hook -[BBServer publishBulletin:destinations:alwaysToLockScreen:] */
static void
hook_bb_publish_bulletin(id self, SEL _cmd, id bulletin, NSUInteger dests, BOOL alwaysLS)
{
	if (g_orig_bb_publish_bulletin != NULL) {
		((void (*)(id, SEL, id, NSUInteger, BOOL))g_orig_bb_publish_bulletin)(
			self, _cmd, bulletin, dests, alwaysLS);
	}
	if (bulletin != nil) {
		SEL s_sec = sel_registerName("sectionID");
		SEL s_ttl = sel_registerName("title");
		SEL s_msg = sel_registerName("message");
		NSString *sec = [bulletin respondsToSelector:s_sec]
		              ? ((id (*)(id, SEL))objc_msgSend)(bulletin, s_sec) : nil;
		NSString *ttl = [bulletin respondsToSelector:s_ttl]
		              ? ((id (*)(id, SEL))objc_msgSend)(bulletin, s_ttl) : nil;
		NSString *msg = [bulletin respondsToSelector:s_msg]
		              ? ((id (*)(id, SEL))objc_msgSend)(bulletin, s_msg) : nil;
		sb_extract_and_send_notif(sec, ttl, msg);
	}
}

/* Hook -[NCNotificationDispatcher postNotificationWithRequest:] */
static void
hook_nc_post_request(id self, SEL _cmd, id request)
{
	if (g_orig_nc_post_request != NULL) {
		((void (*)(id, SEL, id))g_orig_nc_post_request)(self, _cmd, request);
	}
	if (request != nil) {
		SEL s_sec = sel_registerName("sectionIdentifier");
		SEL s_cnt = sel_registerName("content");
		NSString *sec = [request respondsToSelector:s_sec]
		              ? ((id (*)(id, SEL))objc_msgSend)(request, s_sec) : nil;
		id content    = [request respondsToSelector:s_cnt]
		              ? ((id (*)(id, SEL))objc_msgSend)(request, s_cnt) : nil;
		NSString *ttl = nil;
		NSString *msg = nil;
		if (content != nil) {
			SEL s_ttl = sel_registerName("title");
			SEL s_hdr = sel_registerName("header");
			SEL s_msg = sel_registerName("message");
			if ([content respondsToSelector:s_ttl]) {
				ttl = ((id (*)(id, SEL))objc_msgSend)(content, s_ttl);
			}
			if (ttl == nil && [content respondsToSelector:s_hdr]) {
				ttl = ((id (*)(id, SEL))objc_msgSend)(content, s_hdr);
			}
			if ([content respondsToSelector:s_msg]) {
				msg = ((id (*)(id, SEL))objc_msgSend)(content, s_msg);
			}
		}
		sb_extract_and_send_notif(sec, ttl, msg);
	}
}

/* ---- MediaRemote Now Playing Bridge (dlopen PrivateFramework safely) ---- */

typedef void (*mr_reg_fn)(dispatch_queue_t);
typedef void (*mr_get_info_fn)(dispatch_queue_t, void (^)(CFDictionaryRef));
typedef Boolean (*mr_send_cmd_fn)(uint32_t, CFDictionaryRef);

static mr_get_info_fn g_mr_get_info = NULL;
static mr_send_cmd_fn g_mr_send_cmd = NULL;

static void
sb_poll_mediaremote_now_playing(void)
{
	if (g_mr_get_info == NULL || g_ipc_queue == nil) {
		return;
	}
	g_mr_get_info(g_ipc_queue, ^(CFDictionaryRef info) {
		meizu_ipc_now_playing_t np;
		NSDictionary *dict = (__bridge NSDictionary *)info;
		NSNumber *dur;
		NSNumber *elp;
		NSNumber *rate;

		meizu_ui_memzero(&np, sizeof(np));
		if (dict == nil) {
			meizu_ui_strlcpy(np.title, "NOT PLAYING", sizeof(np.title));
			meizu_ui_strlcpy(np.artist, "IOS MUSIC", sizeof(np.artist));
			meizu_ipc_send_async(MEIZU_IPC_NOW_PLAYING, &np, sizeof(np));
			return;
		}
		copy_nsstring(dict[@"kMRMediaRemoteNowPlayingInfoTitle"], np.title, sizeof(np.title));
		copy_nsstring(dict[@"kMRMediaRemoteNowPlayingInfoArtist"], np.artist, sizeof(np.artist));
		dur  = dict[@"kMRMediaRemoteNowPlayingInfoDuration"];
		elp  = dict[@"kMRMediaRemoteNowPlayingInfoElapsedTime"];
		rate = dict[@"kMRMediaRemoteNowPlayingInfoPlaybackRate"];
		if ([dur isKindOfClass:[NSNumber class]] && [dur doubleValue] > 0.0) {
			np.duration_sec = (uint32_t)[dur doubleValue];
		}
		if ([elp isKindOfClass:[NSNumber class]] && [elp doubleValue] >= 0.0) {
			np.elapsed_sec = (uint32_t)[elp doubleValue];
		}
		np.is_playing = ([rate isKindOfClass:[NSNumber class]] && [rate doubleValue] > 0.01) ? 1U : 0U;
		meizu_ipc_send_async(MEIZU_IPC_NOW_PLAYING, &np, sizeof(np));
	});
}

static void
sb_setup_mediaremote(void)
{
	void *mr = dlopen("/System/Library/PrivateFrameworks/MediaRemote.framework/MediaRemote",
	                  RTLD_LAZY | RTLD_LOCAL);
	int tok = 0;

	if (mr == NULL) {
		return;
	}
	mr_reg_fn reg_fn = (mr_reg_fn)dlsym(mr, "MRMediaRemoteRegisterForNowPlayingNotifications");
	g_mr_get_info    = (mr_get_info_fn)dlsym(mr, "MRMediaRemoteGetNowPlayingInfo");
	g_mr_send_cmd    = (mr_send_cmd_fn)dlsym(mr, "MRMediaRemoteSendCommand");

	if (reg_fn != NULL) {
		reg_fn(g_ipc_queue);
	}

	[[NSNotificationCenter defaultCenter]
	    addObserverForName:@"kMRMediaRemoteNowPlayingInfoDidChangeNotification"
	                object:nil
	                 queue:nil
	            usingBlock:^(__unused NSNotification *note) {
		sb_poll_mediaremote_now_playing();
	}];
	[[NSNotificationCenter defaultCenter]
	    addObserverForName:@"kMRMediaRemoteNowPlayingPlaybackStateDidChangeNotification"
	                object:nil
	                 queue:nil
	            usingBlock:^(__unused NSNotification *note) {
		sb_poll_mediaremote_now_playing();
	}];

	/* MediaRemote command IDs: 2=TogglePlayPause, 4=NextTrack, 5=PreviousTrack */
	notify_register_dispatch(MEIZU_NOTIFY_MEDIA_TOGGLE, &tok, g_ipc_queue, ^(__unused int t) {
		if (g_mr_send_cmd != NULL) { (void)g_mr_send_cmd(2U, NULL); }
	});
	notify_register_dispatch(MEIZU_NOTIFY_MEDIA_NEXT, &tok, g_ipc_queue, ^(__unused int t) {
		if (g_mr_send_cmd != NULL) { (void)g_mr_send_cmd(4U, NULL); }
	});
	notify_register_dispatch(MEIZU_NOTIFY_MEDIA_PREV, &tok, g_ipc_queue, ^(__unused int t) {
		if (g_mr_send_cmd != NULL) { (void)g_mr_send_cmd(5U, NULL); }
	});
}

/* ---- TelephonyUtilities / apphangd Incoming Call Bridge ---- */

static id
sb_tu_call_center(void)
{
	Class cls = objc_getClass("TUCallCenter");
	SEL s_shared = sel_registerName("sharedInstance");
	if (cls == Nil || ![cls respondsToSelector:s_shared]) {
		return nil;
	}
	return ((id (*)(Class, SEL))objc_msgSend)(cls, s_shared);
}

static void
sb_setup_telephony(void)
{
	int tok = 0;

	[[NSNotificationCenter defaultCenter]
	    addObserverForName:@"TUCallCenterCallStatusChangedNotification"
	                object:nil
	                 queue:nil
	            usingBlock:^(NSNotification *note) {
		id call = [note object];
		meizu_ipc_call_t c;
		SEL s_status = sel_registerName("status");
		SEL s_name   = sel_registerName("displayName");
		SEL s_sub    = sel_registerName("localizedLabel");
		int st_val   = 0;

		meizu_ui_memzero(&c, sizeof(c));
		if (call != nil && [call respondsToSelector:s_status]) {
			st_val = ((int (*)(id, SEL))objc_msgSend)(call, s_status);
		}
		/* TUCallStatus: 1=Active, 4=Ringing/Incoming, 6=Disconnected */
		if (st_val == 4) {
			c.state = MEIZU_CALL_RINGING;
		} else if (st_val == 1) {
			c.state = MEIZU_CALL_ACTIVE;
		} else {
			c.state = MEIZU_CALL_ENDED;
		}
		c.call_id = 1U;
		if (call != nil && [call respondsToSelector:s_name]) {
			copy_nsstring(((id (*)(id, SEL))objc_msgSend)(call, s_name), c.caller, sizeof(c.caller));
		}
		if (call != nil && [call respondsToSelector:s_sub]) {
			copy_nsstring(((id (*)(id, SEL))objc_msgSend)(call, s_sub), c.subtitle, sizeof(c.subtitle));
		}
		meizu_ipc_send_async(MEIZU_IPC_INCOMING_CALL, &c, sizeof(c));
	}];

	/* Rear AMOLED Answer button -> TUCallCenter answerCall: */
	notify_register_dispatch(MEIZU_NOTIFY_CALL_ANSWER, &tok, dispatch_get_main_queue(), ^(__unused int t) {
		id cc = sb_tu_call_center();
		SEL s_inc = sel_registerName("incomingCall");
		SEL s_ans = sel_registerName("answerCall:");
		if (cc != nil && [cc respondsToSelector:s_inc] && [cc respondsToSelector:s_ans]) {
			id call = ((id (*)(id, SEL))objc_msgSend)(cc, s_inc);
			if (call != nil) {
				((void (*)(id, SEL, id))objc_msgSend)(cc, s_ans, call);
			}
		}
	});

	/* Rear AMOLED Decline / Hangup button -> TUCallCenter disconnectCall: */
	notify_register_dispatch(MEIZU_NOTIFY_CALL_DECLINE, &tok, dispatch_get_main_queue(), ^(__unused int t) {
		id cc = sb_tu_call_center();
		SEL s_inc = sel_registerName("incomingCall");
		SEL s_cur = sel_registerName("currentCalls");
		SEL s_dis = sel_registerName("disconnectCall:");
		if (cc == nil || ![cc respondsToSelector:s_dis]) {
			return;
		}
		id call = [cc respondsToSelector:s_inc] ? ((id (*)(id, SEL))objc_msgSend)(cc, s_inc) : nil;
		if (call == nil && [cc respondsToSelector:s_cur]) {
			NSArray *arr = ((id (*)(id, SEL))objc_msgSend)(cc, s_cur);
			if ([arr isKindOfClass:[NSArray class]] && [arr count] > 0U) {
				call = arr[0];
			}
		}
		if (call != nil) {
			((void (*)(id, SEL, id))objc_msgSend)(cc, s_dis, call);
		}
	});
}

static void
install_springboard_hooks(void)
{
	Class cls;
	Method m;
	int tok = 0;

	cls = objc_getClass("SBLockScreenManager");
	if (cls != Nil) {
		m = class_getInstanceMethod(cls, sel_registerName("_setUILocked:"));
		if (m != NULL) {
			g_orig_set_ui_locked = method_setImplementation(m, (IMP)hook_sb_set_ui_locked);
		}
	}

	cls = objc_getClass("BBServer");
	if (cls != Nil) {
		m = class_getInstanceMethod(cls, sel_registerName("publishBulletin:destinations:alwaysToLockScreen:"));
		if (m != NULL) {
			g_orig_bb_publish_bulletin = method_setImplementation(m, (IMP)hook_bb_publish_bulletin);
		}
	}

	cls = objc_getClass("NCNotificationDispatcher");
	if (cls != Nil) {
		m = class_getInstanceMethod(cls, sel_registerName("postNotificationWithRequest:"));
		if (m != NULL) {
			g_orig_nc_post_request = method_setImplementation(m, (IMP)hook_nc_post_request);
		}
	}

	notify_register_dispatch("com.apple.springboard.lockstate", &tok, g_ipc_queue, ^(int t) {
		uint64_t state = 0ULL;
		(void)notify_get_state(t, &state);
		sb_push_lock_state(state != 0ULL ? 1U : 0U);
	});

	sb_setup_mediaremote();
	sb_setup_telephony();
	sb_push_lock_state(1U);
}

/* ============================================================================
 * Camera.app Integration: Rear Selfie Mirror Trigger & Remote Shutter
 * ============================================================================ */

static IMP g_orig_cam_appear    = NULL;
static IMP g_orig_cam_disappear = NULL;
static __weak id g_active_cam_vc = nil;

static void
cam_send_selfie_ctrl(uint8_t active, uint8_t countdown)
{
	meizu_ipc_selfie_ctrl_t sc;
	meizu_ui_memzero(&sc, sizeof(sc));
	sc.active        = active;
	sc.countdown_sec = countdown;
	sc.pixel_fmt     = (uint8_t)MEIZU_SELFIE_FMT_NV12;
	sc.mirror_x      = 1U;
	sc.src_width     = 2016U; /* Dual-IMX386 binned preview */
	sc.src_height    = 1508U;
	meizu_ipc_send_async(MEIZU_IPC_SELFIE_CTRL, &sc, sizeof(sc));
}

static void
hook_cam_view_did_appear(id self, SEL _cmd, BOOL animated)
{
	if (g_orig_cam_appear != NULL) {
		((void (*)(id, SEL, BOOL))g_orig_cam_appear)(self, _cmd, animated);
	}
	g_active_cam_vc = self;
	cam_send_selfie_ctrl(1U, 0U);
}

static void
hook_cam_view_will_disappear(id self, SEL _cmd, BOOL animated)
{
	if (g_orig_cam_disappear != NULL) {
		((void (*)(id, SEL, BOOL))g_orig_cam_disappear)(self, _cmd, animated);
	}
	if (g_active_cam_vc == self) {
		g_active_cam_vc = nil;
	}
	cam_send_selfie_ctrl(0U, 0U);
}

static void
install_camera_hooks(void)
{
	Class cls = objc_getClass("CAMViewfinderViewController");
	int tok = 0;

	if (cls != Nil) {
		Method ma = class_getInstanceMethod(cls, sel_registerName("viewDidAppear:"));
		Method md = class_getInstanceMethod(cls, sel_registerName("viewWillDisappear:"));
		if (ma != NULL) {
			g_orig_cam_appear = method_setImplementation(ma, (IMP)hook_cam_view_did_appear);
		}
		if (md != NULL) {
			g_orig_cam_disappear = method_setImplementation(md, (IMP)hook_cam_view_will_disappear);
		}
	}

	/* Rear AMOLED tap shutter -> trigger Camera.app capture on main queue */
	notify_register_dispatch(MEIZU_NOTIFY_CAMERA_SHUTTER, &tok, dispatch_get_main_queue(), ^(__unused int t) {
		id vc = g_active_cam_vc;
		SEL s_cap1 = sel_registerName("_capturePhoto");
		SEL s_cap2 = sel_registerName("capturePhoto");
		if (vc != nil && [vc respondsToSelector:s_cap1]) {
			((void (*)(id, SEL))objc_msgSend)(vc, s_cap1);
		} else if (vc != nil && [vc respondsToSelector:s_cap2]) {
			((void (*)(id, SEL))objc_msgSend)(vc, s_cap2);
		}
	});
}

/* ============================================================================
 * Dylib Constructor
 * ============================================================================ */

__attribute__((constructor))
static void
meizu_rear_inject_init(void)
{
	const char *prog = getprogname();
	dispatch_queue_attr_t attr;

	if (prog == NULL) {
		return;
	}
	attr = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0);
	g_ipc_queue = dispatch_queue_create("com.meizu.rear.ipc", attr);

	if (strcmp(prog, "SpringBoard") == 0) {
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1 * NSEC_PER_SEC)),
		               dispatch_get_main_queue(), ^{
			install_springboard_hooks();
		});
	} else if (strcmp(prog, "Camera") == 0 || strcmp(prog, "MobileSlideShow") == 0) {
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(500 * NSEC_PER_MSEC)),
		               dispatch_get_main_queue(), ^{
			install_camera_hooks();
		});
	}
}
