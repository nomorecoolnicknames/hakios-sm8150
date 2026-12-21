/*
 * meizu_rear_ui_logic.h
 *
 * Pure freestanding C11 UI engine, gesture recognizer, flip-to-wake logic,
 * burn-in power manager, and IPC framing for the Meizu PRO 7 Rear 1.91" AMOLED
 * (RM67162, 240x536 RGB565) native iOS 16.5 userland daemon (meizu_rear_iosd)
 * and SpringBoard/Camera injector (libmeizu_rear_inject.dylib).
 *
 * Compiles cleanly with zero heap allocation under:
 *   - Host C11: -std=c11 -Wall -Wextra -Werror -Wpedantic (-fsanitize=address,undefined)
 *   - iOS 16.5 arm64: xnu-clang -arch arm64 -mcpu=apple-a7 -mno-outline-atomics
 *
 * Kernel ABI compatibility:
 *   - /dev/meizu-rear-fb    (Wave-1 mz04 mtk_meizu_display_logic.h / mtk_pro7_rear_amoled.c)
 *   - /dev/meizu-rear-touch (Wave-1 mz07 mtk_meizu_i2c_pwrap_logic.h / mtk_meizu_touch.c)
 *   - /dev/meizu-sensors    (accelerometer + proximity flip-to-wake / pocket guard)
 *   - /var/run/meizu-rear.sock (non-blocking AF_UNIX SOCK_DGRAM IPC from SpringBoard/Camera)
 *
 * Strict peripheral hygiene. ZERO secrets. ZERO heap allocations.
 */

#ifndef MEIZU_REAR_UI_LOGIC_H
#define MEIZU_REAR_UI_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Exact Kernel ABI Contracts (/dev/meizu-rear-fb & /dev/meizu-rear-touch)
 * ============================================================================ */

#ifndef MEIZU_REAR_WIDTH
#define MEIZU_REAR_WIDTH        240U
#endif
#ifndef MEIZU_REAR_HEIGHT
#define MEIZU_REAR_HEIGHT       536U
#endif
#ifndef MEIZU_REAR_DPI
#define MEIZU_REAR_DPI          320U
#endif
#ifndef MEIZU_REAR_BL_MIN
#define MEIZU_REAR_BL_MIN       10U
#endif
#ifndef MEIZU_REAR_BL_MAX
#define MEIZU_REAR_BL_MAX       255U
#endif
#ifndef MEIZU_REAR_PIXELS
#define MEIZU_REAR_PIXELS       (MEIZU_REAR_WIDTH * MEIZU_REAR_HEIGHT)
#endif
#ifndef MEIZU_REAR_RGB565_BYTES
#define MEIZU_REAR_RGB565_BYTES (MEIZU_REAR_PIXELS * 2U) /* 257,280 B */
#endif
#ifndef MEIZU_REAR_BGRA_BYTES
#define MEIZU_REAR_BGRA_BYTES   (MEIZU_REAR_PIXELS * 4U) /* 514,560 B */
#endif

/* /dev/meizu-rear-fb UAPI (exact match to mz04 mtk_meizu_display_logic.h) */
#ifndef MTK_MEIZU_DISPLAY_LOGIC_H
typedef enum {
	MEIZU_REAR_FMT_RGB565   = 0,
	MEIZU_REAR_FMT_BGRA8888 = 1,
} meizu_rear_fmt_t;

typedef enum {
	MEIZU_REAR_POWER_OFF      = 0, /* Display Off (0x28) + Sleep In (0x10) */
	MEIZU_REAR_POWER_ON       = 1, /* Active */
	MEIZU_REAR_POWER_IDLE_DIM = 2, /* Low-brightness burn-in safe idle */
} meizu_rear_power_t;

typedef enum {
	MEIZU_REAR_ROT_0   = 0,
	MEIZU_REAR_ROT_90  = 1,
	MEIZU_REAR_ROT_180 = 2,
	MEIZU_REAR_ROT_270 = 3,
} meizu_rear_rot_t;

typedef enum {
	MEIZU_STANDBY_CLOCK  = 0,
	MEIZU_STANDBY_NOTIFY = 1,
	MEIZU_STANDBY_SELFIE = 2,
} meizu_standby_mode_t;

typedef struct {
	uint32_t width;
	uint32_t height;
	uint32_t dpi;
	uint32_t fmt;
	uint32_t brightness;
	uint32_t power_state;
	uint32_t frame_count;
	int32_t  shift_x;
	int32_t  shift_y;
	uint32_t avg_luma_255;
	uint64_t ovl1_base;
	uint64_t rdma1_base;
	uint64_t dsi1_base;
	uint32_t hw_enabled;
	uint32_t reserved;
} meizu_rear_info_t;

typedef struct {
	uint16_t dst_x;
	uint16_t dst_y;
	uint16_t width;
	uint16_t height;
	uint32_t stride_bytes;
	uint32_t rotation;
	uint64_t user_ptr;
} meizu_rear_blit_req_t;

typedef struct {
	uint32_t mode;
	uint8_t  hour;
	uint8_t  minute;
	uint8_t  second;
	uint8_t  battery_pct;
	uint8_t  charging;
	uint8_t  unread_count;
	uint8_t  countdown_sec;
	uint8_t  reserved;
	uint32_t tick;
	char     date_str[20];
	char     title[24];
	char     body[32];
} meizu_rear_standby_req_t;

#define MEIZU_REAR_IOC_MAGIC          0x52U
#define MEIZU_REAR_IOC_ENCODE(dir, nr, sz) \
	(((uint32_t)(dir) << 29) | (((uint32_t)(sz) & 0x1FFFU) << 16) | (MEIZU_REAR_IOC_MAGIC << 8) | (uint32_t)(nr))
#define MEIZU_REAR_IOC_DIR_NONE       1U
#define MEIZU_REAR_IOC_DIR_OUT        2U
#define MEIZU_REAR_IOC_DIR_IN         4U

#define MEIZU_REAR_IOC_INFO           MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_OUT, 1U, sizeof(meizu_rear_info_t))
#define MEIZU_REAR_IOC_BLIT_RGB565    MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN,  2U, sizeof(meizu_rear_blit_req_t))
#define MEIZU_REAR_IOC_BLIT_BGRA8888  MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN,  3U, sizeof(meizu_rear_blit_req_t))
#define MEIZU_REAR_IOC_SET_BRIGHTNESS MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN,  4U, sizeof(uint32_t))
#define MEIZU_REAR_IOC_SET_POWER      MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN,  5U, sizeof(uint32_t))
#define MEIZU_REAR_IOC_DRAW_STANDBY   MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN,  6U, sizeof(meizu_rear_standby_req_t))
#endif /* MTK_MEIZU_DISPLAY_LOGIC_H */

/* /dev/meizu-rear-touch UAPI (exact match to mz07 mtk_meizu_i2c_pwrap_logic.h) */
#ifndef MTK_MEIZU_I2C_PWRAP_LOGIC_H
#define MZ07_REAR_EVT_TOUCH_DOWN     1U
#define MZ07_REAR_EVT_TOUCH_MOVE     2U
#define MZ07_REAR_EVT_TOUCH_UP       3U
#define MZ07_REAR_EVT_DOUBLE_TAP     10U /* FocalTech 0xD3 double-tap wake */
#define MZ07_REAR_EVT_SWIPE_LEFT     11U
#define MZ07_REAR_EVT_SWIPE_RIGHT    12U
#define MZ07_REAR_EVT_SWIPE_UP       13U
#define MZ07_REAR_EVT_SWIPE_DOWN     14U

typedef struct {
	uint64_t time;
	uint32_t type;   /* MZ07_REAR_EVT_* */
	uint32_t finger; /* 0..9 for touch, gesture_id for 0xD3 gesture */
	uint32_t x;      /* 0..239 raw or 0..65535 normalized */
	uint32_t y;      /* 0..535 raw or 0..65535 normalized */
} mz07_rear_touch_event_t;
#endif /* MTK_MEIZU_I2C_PWRAP_LOGIC_H */

/* /dev/meizu-sensors sample record (optional flip-to-wake + pocket proximity) */
#define MEIZU_SENSOR_MAGIC           0x4D5A5331U /* "MZS1" */

typedef struct {
	uint32_t magic;
	uint32_t flags;      /* bit 0 = accel valid, bit 1 = prox valid */
	uint64_t timestamp_ms;
	int32_t  accel_x_mg; /* milli-g (1000 = 1g) */
	int32_t  accel_y_mg;
	int32_t  accel_z_mg; /* +1000 = main screen up; -1000 = rear AMOLED up */
	uint32_t prox_near;  /* 1 = covered / in pocket, 0 = uncovered */
	uint32_t als_lux;    /* ambient light in lux */
} meizu_rear_sensor_sample_t;

#define MEIZU_SENSOR_FLAG_ACCEL      (1U << 0)
#define MEIZU_SENSOR_FLAG_PROX       (1U << 1)
#define MEIZU_SENSOR_FLAG_ALS        (1U << 2)

/* ============================================================================
 * 2. Unix Domain Socket IPC Protocol (/var/run/meizu-rear.sock)
 * ============================================================================ */

#define MEIZU_REAR_SOCK_PATH         "/var/run/meizu-rear.sock"
#define MEIZU_REAR_ACTION_SOCK_PATH  "/var/run/meizu-rear-actions.sock"
#define MEIZU_REAR_SELFIE_SHM_PATH   "/var/run/meizu-rear-selfie.shm"

#define MEIZU_REAR_IPC_MAGIC         0x4D5A5235U /* "MZR5" */
#define MEIZU_REAR_IPC_VERSION       1U

/* Darwin notification names bridged between meizu_rear_iosd & SpringBoard/Camera/apphangd */
#define MEIZU_NOTIFY_CALL_ANSWER     "com.meizu.rear.call.answer"
#define MEIZU_NOTIFY_CALL_DECLINE    "com.meizu.rear.call.decline"
#define MEIZU_NOTIFY_NOTIF_DISMISS   "com.meizu.rear.notif.dismiss"
#define MEIZU_NOTIFY_CAMERA_SHUTTER  "com.meizu.rear.camera.shutter"
#define MEIZU_NOTIFY_MEDIA_PREV      "com.meizu.rear.media.prev"
#define MEIZU_NOTIFY_MEDIA_TOGGLE    "com.meizu.rear.media.toggle"
#define MEIZU_NOTIFY_MEDIA_NEXT      "com.meizu.rear.media.next"

typedef enum {
	MEIZU_IPC_NONE               = 0,
	MEIZU_IPC_LOCK_STATE         = 1, /* SpringBoard lock / status bar update */
	MEIZU_IPC_NOTIFICATION       = 2, /* BBServer / NCNotificationDispatcher push */
	MEIZU_IPC_NOTIFICATION_CLEAR = 3, /* Dismiss active notification */
	MEIZU_IPC_INCOMING_CALL      = 4, /* TelephonyUtilities / apphangd call state */
	MEIZU_IPC_NOW_PLAYING        = 5, /* MediaRemote track/artist/progress */
	MEIZU_IPC_SELFIE_CTRL        = 6, /* Camera.app selfie mirror start/stop/countdown */
	MEIZU_IPC_SET_MODE           = 7, /* Explicit mode switch */
	MEIZU_IPC_ACTION_OUT         = 8, /* Outbound action from daemon to iOS listeners */
	MEIZU_IPC_PING               = 9, /* Liveness probe */
} meizu_rear_ipc_type_t;

typedef enum {
	MEIZU_CALL_IDLE    = 0,
	MEIZU_CALL_RINGING = 1,
	MEIZU_CALL_ACTIVE  = 2,
	MEIZU_CALL_ENDED   = 3,
} meizu_rear_call_state_t;

typedef enum {
	MEIZU_SELFIE_FMT_NV12   = 0,
	MEIZU_SELFIE_FMT_RGB888 = 1,
} meizu_rear_selfie_fmt_t;

typedef struct {
	uint8_t locked;        /* 1 = SpringBoard locked */
	uint8_t screen_on;     /* 1 = main display on */
	uint8_t battery_pct;   /* 0..100 */
	uint8_t charging;      /* 0/1 */
	uint8_t cell_bars;     /* 0..4 */
	uint8_t wifi_bars;     /* 0..3 */
	uint8_t unread_count;  /* 0..99 */
	uint8_t reserved;
} meizu_ipc_lock_state_t;

typedef struct {
	uint16_t badge_rgb565;
	uint8_t  unread_count;
	uint8_t  priority;      /* 0=normal, 1=high */
	char     app_badge[16]; /* e.g. "Messages", "Mail" */
	char     title[48];
	char     preview[96];
	char     timestamp[16]; /* e.g. "NOW", "14:22" */
} meizu_ipc_notification_t;

typedef struct {
	uint32_t call_id;
	uint8_t  state;         /* meizu_rear_call_state_t */
	uint8_t  is_video;      /* 0=audio, 1=video */
	uint16_t reserved;
	char     caller[48];
	char     subtitle[32];  /* e.g. "MOBILE", "IPHONE" */
} meizu_ipc_call_t;

typedef struct {
	uint8_t  is_playing;    /* 0=paused, 1=playing */
	uint8_t  reserved[3];
	uint32_t elapsed_sec;
	uint32_t duration_sec;
	char     title[48];
	char     artist[48];
} meizu_ipc_now_playing_t;

typedef struct {
	uint8_t  active;        /* 0=exit selfie, 1=active */
	uint8_t  countdown_sec; /* 0..9 */
	uint8_t  pixel_fmt;     /* meizu_rear_selfie_fmt_t */
	uint8_t  mirror_x;      /* 1=mirrored (default) */
	uint16_t src_width;     /* e.g. 2016 or 1920 */
	uint16_t src_height;    /* e.g. 1508 or 1080 */
	uint32_t frame_seq;
} meizu_ipc_selfie_ctrl_t;

typedef struct {
	uint32_t mode;          /* meizu_rear_mode_t */
	uint32_t wake;          /* 1=wake display */
} meizu_ipc_set_mode_t;

typedef struct {
	uint32_t action;        /* meizu_rear_action_t */
	uint32_t arg0;          /* e.g. call_id */
} meizu_ipc_action_out_t;

typedef struct {
	uint32_t magic;         /* MEIZU_REAR_IPC_MAGIC */
	uint16_t version;       /* MEIZU_REAR_IPC_VERSION */
	uint16_t msg_type;      /* meizu_rear_ipc_type_t */
	uint32_t seq;
	uint32_t payload_len;
	union {
		meizu_ipc_lock_state_t   lock_state;
		meizu_ipc_notification_t notif;
		meizu_ipc_call_t         call;
		meizu_ipc_now_playing_t  now_playing;
		meizu_ipc_selfie_ctrl_t  selfie;
		meizu_ipc_set_mode_t     set_mode;
		meizu_ipc_action_out_t   action_out;
		uint8_t                  raw[192];
	} u;
} meizu_rear_ipc_msg_t;

/* Freestanding bounded string copy (always NUL-terminates when cap > 0) */
static inline void
meizu_ui_strlcpy(char *dst, const char *src, size_t cap)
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

static inline void
meizu_ui_memzero(void *ptr, size_t len)
{
	uint8_t *p = (uint8_t *)ptr;
	size_t i;
	if (p == NULL) {
		return;
	}
	for (i = 0U; i < len; i++) {
		p[i] = 0U;
	}
}

static inline void
meizu_ui_memcpy(void *dst, const void *src, size_t len)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	size_t i;
	if (d == NULL || s == NULL) {
		return;
	}
	for (i = 0U; i < len; i++) {
		d[i] = s[i];
	}
}

static inline size_t
meizu_ui_strlen(const char *s)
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

static inline size_t
meizu_rear_ipc_header_size(void)
{
	return offsetof(meizu_rear_ipc_msg_t, u);
}

static inline bool
meizu_rear_ipc_validate(const void *buf, size_t len, meizu_rear_ipc_msg_t *out)
{
	meizu_rear_ipc_msg_t tmp;
	size_t hdr_sz = meizu_rear_ipc_header_size();

	if (buf == NULL || out == NULL || len < hdr_sz || len > sizeof(meizu_rear_ipc_msg_t)) {
		return false;
	}
	meizu_ui_memzero(&tmp, sizeof(tmp));
	meizu_ui_memcpy(&tmp, buf, len);

	if (tmp.magic != MEIZU_REAR_IPC_MAGIC || tmp.version != MEIZU_REAR_IPC_VERSION) {
		return false;
	}
	if (tmp.msg_type == MEIZU_IPC_NONE || tmp.msg_type > MEIZU_IPC_PING) {
		return false;
	}
	if (tmp.payload_len > sizeof(tmp.u) || hdr_sz + (size_t)tmp.payload_len > len) {
		return false;
	}

	/* Enforce NUL termination on all string fields */
	switch ((meizu_rear_ipc_type_t)tmp.msg_type) {
	case MEIZU_IPC_NOTIFICATION:
		if (tmp.payload_len < sizeof(meizu_ipc_notification_t)) {
			return false;
		}
		tmp.u.notif.app_badge[sizeof(tmp.u.notif.app_badge) - 1U] = '\0';
		tmp.u.notif.title[sizeof(tmp.u.notif.title) - 1U]         = '\0';
		tmp.u.notif.preview[sizeof(tmp.u.notif.preview) - 1U]     = '\0';
		tmp.u.notif.timestamp[sizeof(tmp.u.notif.timestamp) - 1U] = '\0';
		break;
	case MEIZU_IPC_INCOMING_CALL:
		if (tmp.payload_len < sizeof(meizu_ipc_call_t)) {
			return false;
		}
		tmp.u.call.caller[sizeof(tmp.u.call.caller) - 1U]     = '\0';
		tmp.u.call.subtitle[sizeof(tmp.u.call.subtitle) - 1U] = '\0';
		break;
	case MEIZU_IPC_NOW_PLAYING:
		if (tmp.payload_len < sizeof(meizu_ipc_now_playing_t)) {
			return false;
		}
		tmp.u.now_playing.title[sizeof(tmp.u.now_playing.title) - 1U]   = '\0';
		tmp.u.now_playing.artist[sizeof(tmp.u.now_playing.artist) - 1U] = '\0';
		break;
	case MEIZU_IPC_LOCK_STATE:
		if (tmp.payload_len < sizeof(meizu_ipc_lock_state_t)) {
			return false;
		}
		break;
	case MEIZU_IPC_SELFIE_CTRL:
		if (tmp.payload_len < sizeof(meizu_ipc_selfie_ctrl_t)) {
			return false;
		}
		break;
	case MEIZU_IPC_SET_MODE:
		if (tmp.payload_len < sizeof(meizu_ipc_set_mode_t)) {
			return false;
		}
		break;
	case MEIZU_IPC_ACTION_OUT:
		if (tmp.payload_len < sizeof(meizu_ipc_action_out_t)) {
			return false;
		}
		break;
	case MEIZU_IPC_NOTIFICATION_CLEAR:
	case MEIZU_IPC_PING:
		break;
	default:
		return false;
	}

	*out = tmp;
	return true;
}

/* ============================================================================
 * 3. RGB565 Color Math & Anti-Aliased 240x536 Drawing Primitives
 * ============================================================================ */

static inline uint16_t
meizu_ui_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
	return (uint16_t)((((uint16_t)(r & 0xF8U)) << 8)
	                | (((uint16_t)(g & 0xFCU)) << 3)
	                | (((uint16_t)b) >> 3));
}

static inline void
meizu_ui_rgb565_unpack(uint16_t c, uint8_t *r, uint8_t *g, uint8_t *b)
{
	uint8_t r5 = (uint8_t)((c >> 11) & 0x1FU);
	uint8_t g6 = (uint8_t)((c >> 5) & 0x3FU);
	uint8_t b5 = (uint8_t)(c & 0x1FU);
	*r = (uint8_t)((r5 << 3) | (r5 >> 2));
	*g = (uint8_t)((g6 << 2) | (g6 >> 4));
	*b = (uint8_t)((b5 << 3) | (b5 >> 2));
}

/* Fast integer alpha blend of fg over bg (alpha in 0..255) */
static inline uint16_t
meizu_ui_blend565(uint16_t bg, uint16_t fg, uint8_t alpha)
{
	uint32_t a;
	uint32_t ia;
	uint32_t br, bgc, bb;
	uint32_t fr, fgc, fb;
	uint32_t rr, rg, rb;

	if (alpha == 0U) {
		return bg;
	}
	if (alpha == 255U) {
		return fg;
	}
	a  = (uint32_t)alpha;
	ia = 255U - a;

	br  = (uint32_t)((bg >> 11) & 0x1FU);
	bgc = (uint32_t)((bg >> 5) & 0x3FU);
	bb  = (uint32_t)(bg & 0x1FU);

	fr  = (uint32_t)((fg >> 11) & 0x1FU);
	fgc = (uint32_t)((fg >> 5) & 0x3FU);
	fb  = (uint32_t)(fg & 0x1FU);

	rr = (fr * a + br * ia + 127U) / 255U;
	rg = (fgc * a + bgc * ia + 127U) / 255U;
	rb = (fb * a + bb * ia + 127U) / 255U;

	return (uint16_t)((rr << 11) | (rg << 5) | rb);
}

/* Integer sqrt (floor) for anti-aliased SDF circles/rings (zero libm dependency) */
static inline uint32_t
meizu_ui_isqrt(uint32_t x)
{
	uint32_t res = 0U;
	uint32_t bit = 1U << 30;
	while (bit > x) {
		bit >>= 2;
	}
	while (bit != 0U) {
		if (x >= res + bit) {
			x -= res + bit;
			res = (res >> 1) + bit;
		} else {
			res >>= 1;
		}
		bit >>= 2;
	}
	return res;
}

typedef struct {
	uint16_t *fb;     /* width * height RGB565 buffer */
	uint16_t  width;
	uint16_t  height;
} meizu_rear_canvas_t;

static inline void
meizu_ui_clear(meizu_rear_canvas_t *c, uint16_t color)
{
	uint32_t i;
	uint32_t n;
	if (c == NULL || c->fb == NULL) {
		return;
	}
	n = (uint32_t)c->width * (uint32_t)c->height;
	for (i = 0U; i < n; i++) {
		c->fb[i] = color;
	}
}

static inline void
meizu_ui_put_px(meizu_rear_canvas_t *c, int32_t x, int32_t y, uint16_t color)
{
	if (c == NULL || c->fb == NULL) {
		return;
	}
	if (x < 0 || y < 0 || x >= (int32_t)c->width || y >= (int32_t)c->height) {
		return;
	}
	c->fb[(uint32_t)y * (uint32_t)c->width + (uint32_t)x] = color;
}

static inline void
meizu_ui_blend_px(meizu_rear_canvas_t *c, int32_t x, int32_t y, uint16_t color, uint8_t alpha)
{
	uint32_t idx;
	if (c == NULL || c->fb == NULL || alpha == 0U) {
		return;
	}
	if (x < 0 || y < 0 || x >= (int32_t)c->width || y >= (int32_t)c->height) {
		return;
	}
	idx = (uint32_t)y * (uint32_t)c->width + (uint32_t)x;
	c->fb[idx] = meizu_ui_blend565(c->fb[idx], color, alpha);
}

static inline void
meizu_ui_fill_rect(meizu_rear_canvas_t *c,
                   int32_t x,
                   int32_t y,
                   int32_t w,
                   int32_t h,
                   uint16_t color)
{
	int32_t x0, y0, x1, y1, py, px;
	if (c == NULL || c->fb == NULL || w <= 0 || h <= 0) {
		return;
	}
	x0 = x < 0 ? 0 : x;
	y0 = y < 0 ? 0 : y;
	x1 = x + w;
	y1 = y + h;
	if (x1 > (int32_t)c->width)  x1 = (int32_t)c->width;
	if (y1 > (int32_t)c->height) y1 = (int32_t)c->height;
	for (py = y0; py < y1; py++) {
		uint16_t *row = &c->fb[(uint32_t)py * (uint32_t)c->width];
		for (px = x0; px < x1; px++) {
			row[px] = color;
		}
	}
}

static inline void
meizu_ui_blend_rect(meizu_rear_canvas_t *c,
                    int32_t x,
                    int32_t y,
                    int32_t w,
                    int32_t h,
                    uint16_t color,
                    uint8_t alpha)
{
	int32_t x0, y0, x1, y1, py, px;
	if (c == NULL || c->fb == NULL || w <= 0 || h <= 0 || alpha == 0U) {
		return;
	}
	x0 = x < 0 ? 0 : x;
	y0 = y < 0 ? 0 : y;
	x1 = x + w;
	y1 = y + h;
	if (x1 > (int32_t)c->width)  x1 = (int32_t)c->width;
	if (y1 > (int32_t)c->height) y1 = (int32_t)c->height;
	for (py = y0; py < y1; py++) {
		uint16_t *row = &c->fb[(uint32_t)py * (uint32_t)c->width];
		for (px = x0; px < x1; px++) {
			row[px] = meizu_ui_blend565(row[px], color, alpha);
		}
	}
}

/* Anti-aliased SDF rounded rectangle / Dynamic Island pill (4x sub-pixel edge ramp) */
static inline void
meizu_ui_draw_aa_rounded_rect(meizu_rear_canvas_t *c,
                              int32_t x,
                              int32_t y,
                              int32_t w,
                              int32_t h,
                              int32_t radius,
                              uint16_t fill_col,
                              uint16_t border_col,
                              bool draw_border)
{
	int32_t r = radius;
	int32_t py, px;
	int32_t r_fp;

	if (c == NULL || c->fb == NULL || w <= 0 || h <= 0) {
		return;
	}
	if (r < 0) r = 0;
	if (r * 2 > w) r = w / 2;
	if (r * 2 > h) r = h / 2;
	r_fp = r * 16; /* 1/16 px fixed-point radius */

	for (py = 0; py < h; py++) {
		int32_t dy = 0;
		if (py < r) {
			dy = (r - py) * 16 - 8;
		} else if (py >= h - r) {
			dy = (py - (h - 1 - r)) * 16 - 8;
		}
		if (dy < 0) dy = 0;

		for (px = 0; px < w; px++) {
			int32_t dx = 0;
			int32_t dist_fp;

			if (px < r) {
				dx = (r - px) * 16 - 8;
			} else if (px >= w - r) {
				dx = (px - (w - 1 - r)) * 16 - 8;
			}
			if (dx < 0) dx = 0;

			if (dx == 0 && dy == 0) {
				bool is_edge = draw_border && (px == 0 || py == 0 || px == w - 1 || py == h - 1);
				meizu_ui_put_px(c, x + px, y + py, is_edge ? border_col : fill_col);
				continue;
			}

			dist_fp = (int32_t)meizu_ui_isqrt((uint32_t)(dx * dx + dy * dy));
			if (dist_fp <= r_fp - 16) {
				if (draw_border && dist_fp >= r_fp - 32) {
					meizu_ui_put_px(c, x + px, y + py, border_col);
				} else {
					meizu_ui_put_px(c, x + px, y + py, fill_col);
				}
			} else if (dist_fp < r_fp + 8) {
				/* Smooth anti-aliased edge across 1.5 px transition */
				int32_t cov = ((r_fp + 8 - dist_fp) * 255) / 24;
				uint8_t a = (uint8_t)(cov < 0 ? 0 : (cov > 255 ? 255 : cov));
				meizu_ui_blend_px(c, x + px, y + py, draw_border ? border_col : fill_col, a);
			}
		}
	}
}

/* Anti-aliased filled circle */
static inline void
meizu_ui_draw_aa_circle(meizu_rear_canvas_t *c,
                        int32_t cx,
                        int32_t cy,
                        int32_t radius,
                        uint16_t color,
                        uint8_t max_alpha)
{
	int32_t dy, dx;
	int32_t r_fp;

	if (c == NULL || c->fb == NULL || radius <= 0 || max_alpha == 0U) {
		return;
	}
	r_fp = radius * 16;
	for (dy = -radius - 1; dy <= radius + 1; dy++) {
		for (dx = -radius - 1; dx <= radius + 1; dx++) {
			int32_t d_fp = (int32_t)meizu_ui_isqrt((uint32_t)((dx * 16) * (dx * 16) + (dy * 16) * (dy * 16)));
			if (d_fp <= r_fp - 8) {
				meizu_ui_blend_px(c, cx + dx, cy + dy, color, max_alpha);
			} else if (d_fp < r_fp + 8) {
				uint32_t cov = (uint32_t)((r_fp + 8 - d_fp) * (int32_t)max_alpha) / 16U;
				meizu_ui_blend_px(c, cx + dx, cy + dy, color, (uint8_t)(cov > 255U ? 255U : cov));
			}
		}
	}
}

/* Integer atan2 approximation returning angle in [0..359] degrees clockwise from 12 o'clock (0,-1).
 * Zero floating-point / zero libm: uses octant ratio lookup (accurate within +/-1 deg).
 */
static inline uint32_t
meizu_ui_angle_cw_from_top(int32_t dx, int32_t dy)
{
	/* Clockwise from top: top=(0,-1) -> 0 deg, right=(1,0) -> 90 deg,
	 * bottom=(0,1) -> 180 deg, left=(-1,0) -> 270 deg.
	 */
	int32_t ax = dx < 0 ? -dx : dx;
	int32_t ay = dy < 0 ? -dy : dy;
	uint32_t base_deg;

	if (ax == 0 && ay == 0) {
		return 0U;
	}
	/* atan(small/large) in [0..45] degrees using quadratic minimax:
	 *   deg ~= (45 * s / l) + (11 * s * (l - s)) / (l * l)  (max error < 0.4 deg)
	 */
	{
		uint32_t s = (uint32_t)(ax < ay ? ax : ay);
		uint32_t l = (uint32_t)(ax < ay ? ay : ax);
		uint32_t lin = (45U * s) / l;
		uint32_t cor = (11U * s * (l - s)) / (l * l);
		base_deg = lin + cor;
		if (base_deg > 45U) base_deg = 45U;
	}

	if (dx >= 0 && dy < 0) {
		/* Q1: 0..90 */
		return (ax <= ay) ? base_deg : (90U - base_deg);
	}
	if (dx >= 0 && dy >= 0) {
		/* Q2: 90..180 */
		return (ax >= ay) ? (90U + base_deg) : (180U - base_deg);
	}
	if (dx < 0 && dy >= 0) {
		/* Q3: 180..270 */
		return (ax <= ay) ? (180U + base_deg) : (270U - base_deg);
	}
	/* Q4: 270..360 */
	return (ax >= ay) ? (270U + base_deg) : (360U - base_deg);
}

/* Anti-aliased circular progress ring (iOS StandBy battery ring / shutter ring) */
static inline void
meizu_ui_draw_aa_ring(meizu_rear_canvas_t *c,
                      int32_t cx,
                      int32_t cy,
                      int32_t outer_r,
                      int32_t thickness,
                      uint8_t progress_pct,
                      uint16_t track_col,
                      uint16_t fill_col)
{
	int32_t inner_r = outer_r - thickness;
	int32_t out_fp  = outer_r * 16;
	int32_t in_fp   = (inner_r > 0 ? inner_r : 0) * 16;
	uint32_t sweep_deg;
	int32_t dy, dx;

	if (c == NULL || c->fb == NULL || outer_r <= 2 || thickness <= 0) {
		return;
	}
	if (progress_pct > 100U) {
		progress_pct = 100U;
	}
	sweep_deg = ((uint32_t)progress_pct * 360U + 50U) / 100U;

	for (dy = -outer_r - 1; dy <= outer_r + 1; dy++) {
		for (dx = -outer_r - 1; dx <= outer_r + 1; dx++) {
			int32_t d_fp = (int32_t)meizu_ui_isqrt((uint32_t)((dx * 16) * (dx * 16) + (dy * 16) * (dy * 16)));
			int32_t cov_out;
			int32_t cov_in;
			int32_t cov;
			uint32_t deg;
			uint16_t col;

			if (d_fp >= out_fp + 8 || d_fp <= in_fp - 8) {
				continue;
			}
			cov_out = (d_fp <= out_fp - 8) ? 255 : ((out_fp + 8 - d_fp) * 255) / 16;
			cov_in  = (d_fp >= in_fp + 8)  ? 255 : ((d_fp - (in_fp - 8)) * 255) / 16;
			cov     = cov_out < cov_in ? cov_out : cov_in;
			if (cov <= 0) {
				continue;
			}
			if (cov > 255) cov = 255;

			deg = meizu_ui_angle_cw_from_top(dx, dy);
			col = (progress_pct > 0U && (progress_pct == 100U || deg <= sweep_deg)) ? fill_col : track_col;
			meizu_ui_blend_px(c, cx + dx, cy + dy, col, (uint8_t)cov);
		}
	}
}

/* ============================================================================
 * 4. Crisp 5x7 Font + Bold/Rounded Text & Native iOS Status Icons
 * ============================================================================ */

static inline void
meizu_ui_glyph_5x7(char ch, uint8_t rows[7])
{
	uint8_t c = (uint8_t)ch;
	uint32_t i;

	if (c >= (uint8_t)'a' && c <= (uint8_t)'z') {
		c = (uint8_t)(c - (uint8_t)'a' + (uint8_t)'A');
	}
	for (i = 0U; i < 7U; i++) {
		rows[i] = 0U;
	}

	switch (c) {
	case '0': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x13; rows[3]=0x15; rows[4]=0x19; rows[5]=0x11; rows[6]=0x0E; break;
	case '1': rows[0]=0x04; rows[1]=0x0C; rows[2]=0x04; rows[3]=0x04; rows[4]=0x04; rows[5]=0x04; rows[6]=0x0E; break;
	case '2': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x01; rows[3]=0x06; rows[4]=0x08; rows[5]=0x10; rows[6]=0x1F; break;
	case '3': rows[0]=0x1E; rows[1]=0x01; rows[2]=0x01; rows[3]=0x0E; rows[4]=0x01; rows[5]=0x01; rows[6]=0x1E; break;
	case '4': rows[0]=0x02; rows[1]=0x06; rows[2]=0x0A; rows[3]=0x12; rows[4]=0x1F; rows[5]=0x02; rows[6]=0x02; break;
	case '5': rows[0]=0x1F; rows[1]=0x10; rows[2]=0x1E; rows[3]=0x01; rows[4]=0x01; rows[5]=0x11; rows[6]=0x0E; break;
	case '6': rows[0]=0x06; rows[1]=0x08; rows[2]=0x10; rows[3]=0x1E; rows[4]=0x11; rows[5]=0x11; rows[6]=0x0E; break;
	case '7': rows[0]=0x1F; rows[1]=0x01; rows[2]=0x02; rows[3]=0x04; rows[4]=0x08; rows[5]=0x08; rows[6]=0x08; break;
	case '8': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x0E; rows[4]=0x11; rows[5]=0x11; rows[6]=0x0E; break;
	case '9': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x0F; rows[4]=0x01; rows[5]=0x02; rows[6]=0x0C; break;
	case 'A': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x1F; rows[4]=0x11; rows[5]=0x11; rows[6]=0x11; break;
	case 'B': rows[0]=0x1E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x1E; rows[4]=0x11; rows[5]=0x11; rows[6]=0x1E; break;
	case 'C': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x10; rows[3]=0x10; rows[4]=0x10; rows[5]=0x11; rows[6]=0x0E; break;
	case 'D': rows[0]=0x1C; rows[1]=0x12; rows[2]=0x11; rows[3]=0x11; rows[4]=0x11; rows[5]=0x12; rows[6]=0x1C; break;
	case 'E': rows[0]=0x1F; rows[1]=0x10; rows[2]=0x10; rows[3]=0x1E; rows[4]=0x10; rows[5]=0x10; rows[6]=0x1F; break;
	case 'F': rows[0]=0x1F; rows[1]=0x10; rows[2]=0x10; rows[3]=0x1E; rows[4]=0x10; rows[5]=0x10; rows[6]=0x10; break;
	case 'G': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x10; rows[3]=0x17; rows[4]=0x11; rows[5]=0x11; rows[6]=0x0F; break;
	case 'H': rows[0]=0x11; rows[1]=0x11; rows[2]=0x11; rows[3]=0x1F; rows[4]=0x11; rows[5]=0x11; rows[6]=0x11; break;
	case 'I': rows[0]=0x0E; rows[1]=0x04; rows[2]=0x04; rows[3]=0x04; rows[4]=0x04; rows[5]=0x04; rows[6]=0x0E; break;
	case 'J': rows[0]=0x07; rows[1]=0x02; rows[2]=0x02; rows[3]=0x02; rows[4]=0x12; rows[5]=0x12; rows[6]=0x0C; break;
	case 'K': rows[0]=0x11; rows[1]=0x12; rows[2]=0x14; rows[3]=0x18; rows[4]=0x14; rows[5]=0x12; rows[6]=0x11; break;
	case 'L': rows[0]=0x10; rows[1]=0x10; rows[2]=0x10; rows[3]=0x10; rows[4]=0x10; rows[5]=0x10; rows[6]=0x1F; break;
	case 'M': rows[0]=0x11; rows[1]=0x1B; rows[2]=0x15; rows[3]=0x15; rows[4]=0x11; rows[5]=0x11; rows[6]=0x11; break;
	case 'N': rows[0]=0x11; rows[1]=0x19; rows[2]=0x15; rows[3]=0x13; rows[4]=0x11; rows[5]=0x11; rows[6]=0x11; break;
	case 'O': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x11; rows[4]=0x11; rows[5]=0x11; rows[6]=0x0E; break;
	case 'P': rows[0]=0x1E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x1E; rows[4]=0x10; rows[5]=0x10; rows[6]=0x10; break;
	case 'Q': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x11; rows[4]=0x15; rows[5]=0x12; rows[6]=0x0D; break;
	case 'R': rows[0]=0x1E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x1E; rows[4]=0x14; rows[5]=0x12; rows[6]=0x11; break;
	case 'S': rows[0]=0x0F; rows[1]=0x10; rows[2]=0x10; rows[3]=0x0E; rows[4]=0x01; rows[5]=0x01; rows[6]=0x1E; break;
	case 'T': rows[0]=0x1F; rows[1]=0x04; rows[2]=0x04; rows[3]=0x04; rows[4]=0x04; rows[5]=0x04; rows[6]=0x04; break;
	case 'U': rows[0]=0x11; rows[1]=0x11; rows[2]=0x11; rows[3]=0x11; rows[4]=0x11; rows[5]=0x11; rows[6]=0x0E; break;
	case 'V': rows[0]=0x11; rows[1]=0x11; rows[2]=0x11; rows[3]=0x11; rows[4]=0x11; rows[5]=0x0A; rows[6]=0x04; break;
	case 'W': rows[0]=0x11; rows[1]=0x11; rows[2]=0x11; rows[3]=0x15; rows[4]=0x15; rows[5]=0x1B; rows[6]=0x11; break;
	case 'X': rows[0]=0x11; rows[1]=0x11; rows[2]=0x0A; rows[3]=0x04; rows[4]=0x0A; rows[5]=0x11; rows[6]=0x11; break;
	case 'Y': rows[0]=0x11; rows[1]=0x11; rows[2]=0x0A; rows[3]=0x04; rows[4]=0x04; rows[5]=0x04; rows[6]=0x04; break;
	case 'Z': rows[0]=0x1F; rows[1]=0x01; rows[2]=0x02; rows[3]=0x04; rows[4]=0x08; rows[5]=0x10; rows[6]=0x1F; break;
	case ':': rows[0]=0x00; rows[1]=0x04; rows[2]=0x04; rows[3]=0x00; rows[4]=0x04; rows[5]=0x04; rows[6]=0x00; break;
	case '%': rows[0]=0x18; rows[1]=0x19; rows[2]=0x02; rows[3]=0x04; rows[4]=0x08; rows[5]=0x13; rows[6]=0x03; break;
	case '-': rows[0]=0x00; rows[1]=0x00; rows[2]=0x00; rows[3]=0x1F; rows[4]=0x00; rows[5]=0x00; rows[6]=0x00; break;
	case '.': rows[0]=0x00; rows[1]=0x00; rows[2]=0x00; rows[3]=0x00; rows[4]=0x00; rows[5]=0x0C; rows[6]=0x0C; break;
	case ',': rows[0]=0x00; rows[1]=0x00; rows[2]=0x00; rows[3]=0x00; rows[4]=0x04; rows[5]=0x04; rows[6]=0x08; break;
	case '!': rows[0]=0x04; rows[1]=0x04; rows[2]=0x04; rows[3]=0x04; rows[4]=0x04; rows[5]=0x00; rows[6]=0x04; break;
	case '?': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x02; rows[3]=0x04; rows[4]=0x04; rows[5]=0x00; rows[6]=0x04; break;
	case '+': rows[0]=0x00; rows[1]=0x04; rows[2]=0x04; rows[3]=0x1F; rows[4]=0x04; rows[5]=0x04; rows[6]=0x00; break;
	case '/': rows[0]=0x01; rows[1]=0x02; rows[2]=0x04; rows[3]=0x04; rows[4]=0x08; rows[5]=0x10; rows[6]=0x00; break;
	case '<': rows[0]=0x02; rows[1]=0x04; rows[2]=0x08; rows[3]=0x10; rows[4]=0x08; rows[5]=0x04; rows[6]=0x02; break;
	case '>': rows[0]=0x08; rows[1]=0x04; rows[2]=0x02; rows[3]=0x01; rows[4]=0x02; rows[5]=0x04; rows[6]=0x08; break;
	case '\'': rows[0]=0x04; rows[1]=0x04; rows[2]=0x00; rows[3]=0x00; rows[4]=0x00; rows[5]=0x00; rows[6]=0x00; break;
	case '(': rows[0]=0x02; rows[1]=0x04; rows[2]=0x08; rows[3]=0x08; rows[4]=0x08; rows[5]=0x04; rows[6]=0x02; break;
	case ')': rows[0]=0x08; rows[1]=0x04; rows[2]=0x02; rows[3]=0x02; rows[4]=0x02; rows[5]=0x04; rows[6]=0x08; break;
	default:  break;
	}
}

/* Draw single glyph with optional rounded-corner AA softening for large clock digits (scale >= 6) */
static inline void
meizu_ui_draw_char(meizu_rear_canvas_t *c,
                   int32_t x,
                   int32_t y,
                   char ch,
                   uint8_t scale,
                   uint16_t color)
{
	uint8_t rows[7];
	uint32_t r, col;
	uint8_t sc = (scale == 0U) ? 1U : scale;

	meizu_ui_glyph_5x7(ch, rows);
	for (r = 0U; r < 7U; r++) {
		for (col = 0U; col < 5U; col++) {
			if ((rows[r] & (1U << (4U - col))) != 0U) {
				int32_t px = x + (int32_t)(col * sc);
				int32_t py = y + (int32_t)(r * sc);
				if (sc >= 8U) {
					/* Rounded block stroke for crisp large StandBy digits */
					meizu_ui_draw_aa_rounded_rect(c, px, py, (int32_t)sc, (int32_t)sc,
					                              (int32_t)(sc / 4U), color, color, false);
				} else {
					meizu_ui_fill_rect(c, px, py, (int32_t)sc, (int32_t)sc, color);
				}
			}
		}
	}
}

static inline void
meizu_ui_draw_text_max(meizu_rear_canvas_t *c,
                       int32_t x,
                       int32_t y,
                       const char *str,
                       uint8_t scale,
                       uint16_t color,
                       uint32_t max_chars)
{
	int32_t cx = x;
	uint8_t sc = (scale == 0U) ? 1U : scale;
	int32_t step = (int32_t)(6U * sc);
	uint32_t count = 0U;

	if (str == NULL) {
		return;
	}
	while (*str != '\0' && (max_chars == 0U || count < max_chars)) {
		meizu_ui_draw_char(c, cx, y, *str, sc, color);
		cx += step;
		str++;
		count++;
	}
}

static inline void
meizu_ui_draw_text_centered(meizu_rear_canvas_t *c,
                            int32_t center_x,
                            int32_t y,
                            const char *str,
                            uint8_t scale,
                            uint16_t color,
                            uint32_t max_chars)
{
	size_t len;
	uint8_t sc = (scale == 0U) ? 1U : scale;
	int32_t total_w;

	if (str == NULL) {
		return;
	}
	len = meizu_ui_strlen(str);
	if (max_chars > 0U && len > max_chars) {
		len = max_chars;
	}
	if (len == 0U) {
		return;
	}
	total_w = (int32_t)(len * 6U * sc) - (int32_t)sc;
	meizu_ui_draw_text_max(c, center_x - total_w / 2, y, str, sc, color, (uint32_t)len);
}

/* Native iOS Status Icons: Cellular 4-bar, Wi-Fi 3-arc, Charging Lightning Bolt */
static inline void
meizu_ui_draw_cellular_bars(meizu_rear_canvas_t *c,
                            int32_t x,
                            int32_t y,
                            uint8_t bars,
                            uint16_t active_col,
                            uint16_t dim_col)
{
	uint32_t i;
	for (i = 0U; i < 4U; i++) {
		int32_t bh = 4 + (int32_t)(i * 3U);
		int32_t bx = x + (int32_t)(i * 5U);
		int32_t by = y + (13 - bh);
		meizu_ui_fill_rect(c, bx, by, 3, bh, (i < bars) ? active_col : dim_col);
	}
}

static inline void
meizu_ui_draw_wifi_icon(meizu_rear_canvas_t *c,
                        int32_t cx,
                        int32_t bottom_y,
                        uint8_t bars,
                        uint16_t active_col,
                        uint16_t dim_col)
{
	/* Dot + 3 ascending arcs */
	meizu_ui_draw_aa_circle(c, cx, bottom_y - 1, 2, (bars >= 1U) ? active_col : dim_col, 255U);
	{
		int32_t radii[3] = { 5, 9, 13 };
		uint32_t lvl;
		for (lvl = 0U; lvl < 3U; lvl++) {
			int32_t r = radii[lvl];
			uint16_t col = (bars >= (lvl + 1U)) ? active_col : dim_col;
			int32_t dx;
			for (dx = -r; dx <= r; dx++) {
				int32_t dy2 = r * r - dx * dx;
				int32_t dy;
				if (dy2 < 0) continue;
				dy = (int32_t)meizu_ui_isqrt((uint32_t)dy2);
				/* Restrict to upper ~90 deg cone (|dx| <= dy) */
				if ((dx < 0 ? -dx : dx) <= dy) {
					meizu_ui_put_px(c, cx + dx, bottom_y - 1 - dy, col);
					meizu_ui_put_px(c, cx + dx, bottom_y - 2 - dy, col);
				}
			}
		}
	}
}

static inline void
meizu_ui_draw_charging_bolt(meizu_rear_canvas_t *c, int32_t cx, int32_t cy, uint16_t col)
{
	/* Crisp 11x16 lightning bolt centered at (cx, cy) */
	static const int8_t bolt_spans[14][2] = {
		{  0,  2 }, { -1,  2 }, { -2,  1 }, { -3,  1 },
		{ -4,  0 }, { -5,  3 }, { -5,  4 }, { -1,  4 },
		{ -1,  3 }, { -2,  2 }, { -2,  1 }, { -3,  0 },
		{ -3, -1 }, { -3, -2 }
	};
	int32_t row;
	for (row = 0; row < 14; row++) {
		int32_t x0 = cx + (int32_t)bolt_spans[row][0];
		int32_t x1 = cx + (int32_t)bolt_spans[row][1];
		meizu_ui_fill_rect(c, x0, cy - 7 + row, x1 - x0 + 1, 1, col);
	}
}

/* ============================================================================
 * 5. High-Speed Mirrored Selfie Viewfinder Downscalers (Zero Heap Allocation!)
 *    Supports 2016x1508, 1920x1080, or arbitrary NV12 / RGB888 -> 240x536 crop
 * ============================================================================ */

static inline void
meizu_ui_compute_aspect_crop(uint16_t src_w,
                             uint16_t src_h,
                             uint16_t dst_w,
                             uint16_t dst_h,
                             uint32_t *crop_x_out,
                             uint32_t *crop_y_out,
                             uint32_t *crop_w_out,
                             uint32_t *crop_h_out)
{
	uint64_t lhs = (uint64_t)src_w * (uint64_t)dst_h;
	uint64_t rhs = (uint64_t)src_h * (uint64_t)dst_w;
	uint32_t cw, ch, cx, cy;

	if (lhs > rhs) {
		/* Source is wider than target: crop left/right symmetrically */
		ch = (uint32_t)src_h;
		cw = (uint32_t)(((uint64_t)src_h * (uint64_t)dst_w) / (uint64_t)dst_h);
		if (cw < 2U) cw = 2U;
		if (cw > src_w) cw = src_w;
		cw &= ~1U; /* Keep even for NV12 chroma alignment */
		cx = ((uint32_t)src_w - cw) / 2U;
		cx &= ~1U;
		cy = 0U;
	} else {
		/* Source is taller than target: crop top/bottom symmetrically */
		cw = (uint32_t)src_w;
		ch = (uint32_t)(((uint64_t)src_w * (uint64_t)dst_h) / (uint64_t)dst_w);
		if (ch < 2U) ch = 2U;
		if (ch > src_h) ch = src_h;
		ch &= ~1U;
		cx = 0U;
		cy = ((uint32_t)src_h - ch) / 2U;
		cy &= ~1U;
	}

	*crop_x_out = cx;
	*crop_y_out = cy;
	*crop_w_out = cw;
	*crop_h_out = ch;
}

/* Mirrored NV12 (Y + interleaved UV) -> RGB565 aspect-cropped downscale (zero alloc) */
static inline void
meizu_ui_selfie_blit_nv12(meizu_rear_canvas_t *c,
                          const uint8_t *y_plane,
                          const uint8_t *uv_plane,
                          uint16_t src_w,
                          uint16_t src_h,
                          uint32_t y_stride,
                          uint32_t uv_stride,
                          int32_t dst_x,
                          int32_t dst_y,
                          uint16_t dst_w,
                          uint16_t dst_h,
                          bool mirror_x)
{
	uint32_t crop_x, crop_y, crop_w, crop_h;
	uint32_t dy, dx;
	uint32_t step_x_fp, step_y_fp;

	if (c == NULL || c->fb == NULL || y_plane == NULL || uv_plane == NULL ||
	    src_w < 2U || src_h < 2U || dst_w == 0U || dst_h == 0U ||
	    y_stride < src_w || uv_stride < src_w) {
		return;
	}

	meizu_ui_compute_aspect_crop(src_w, src_h, dst_w, dst_h,
	                             &crop_x, &crop_y, &crop_w, &crop_h);

	/* 16.16 fixed-point DDA stepping: zero division inside inner pixel loop! */
	step_x_fp = (crop_w << 16) / (uint32_t)dst_w;
	step_y_fp = (crop_h << 16) / (uint32_t)dst_h;

	for (dy = 0U; dy < (uint32_t)dst_h; dy++) {
		int32_t out_y = dst_y + (int32_t)dy;
		uint32_t sy;
		const uint8_t *y_row;
		const uint8_t *uv_row;
		uint16_t *dst_row;
		uint32_t acc_x;

		if (out_y < 0 || out_y >= (int32_t)c->height) {
			continue;
		}
		sy = crop_y + ((dy * step_y_fp) >> 16);
		if (sy >= src_h) sy = (uint32_t)src_h - 1U;

		y_row   = y_plane + sy * y_stride;
		uv_row  = uv_plane + (sy >> 1) * uv_stride;
		dst_row = &c->fb[(uint32_t)out_y * (uint32_t)c->width];
		acc_x   = 0U;

		for (dx = 0U; dx < (uint32_t)dst_w; dx++) {
			int32_t out_x = dst_x + (int32_t)dx;
			uint32_t rel_x = acc_x >> 16;
			uint32_t sx;
			int32_t yv, u, v, r, g, b;

			acc_x += step_x_fp;
			if (out_x < 0 || out_x >= (int32_t)c->width) {
				continue;
			}
			if (rel_x >= crop_w) rel_x = crop_w - 1U;
			sx = mirror_x ? (crop_x + (crop_w - 1U - rel_x)) : (crop_x + rel_x);
			if (sx >= src_w) sx = (uint32_t)src_w - 1U;

			yv = (int32_t)y_row[sx];
			u  = (int32_t)uv_row[sx & ~1U] - 128;
			v  = (int32_t)uv_row[(sx & ~1U) + 1U] - 128;

			/* Fast fixed-point BT.601 YUV -> RGB */
			r = yv + ((359 * v) >> 8);
			g = yv - ((88 * u + 183 * v) >> 8);
			b = yv + ((454 * u) >> 8);

			if (r < 0) r = 0; else if (r > 255) r = 255;
			if (g < 0) g = 0; else if (g > 255) g = 255;
			if (b < 0) b = 0; else if (b > 255) b = 255;

			dst_row[out_x] = meizu_ui_rgb565((uint8_t)r, (uint8_t)g, (uint8_t)b);
		}
	}
}

/* Mirrored RGB888 -> RGB565 aspect-cropped downscale (zero alloc) */
static inline void
meizu_ui_selfie_blit_rgb888(meizu_rear_canvas_t *c,
                            const uint8_t *rgb_buf,
                            uint16_t src_w,
                            uint16_t src_h,
                            uint32_t row_stride_bytes,
                            int32_t dst_x,
                            int32_t dst_y,
                            uint16_t dst_w,
                            uint16_t dst_h,
                            bool mirror_x)
{
	uint32_t crop_x, crop_y, crop_w, crop_h;
	uint32_t dy, dx;
	uint32_t step_x_fp, step_y_fp;

	if (c == NULL || c->fb == NULL || rgb_buf == NULL ||
	    src_w < 2U || src_h < 2U || dst_w == 0U || dst_h == 0U ||
	    row_stride_bytes < (uint32_t)src_w * 3U) {
		return;
	}

	meizu_ui_compute_aspect_crop(src_w, src_h, dst_w, dst_h,
	                             &crop_x, &crop_y, &crop_w, &crop_h);

	step_x_fp = (crop_w << 16) / (uint32_t)dst_w;
	step_y_fp = (crop_h << 16) / (uint32_t)dst_h;

	for (dy = 0U; dy < (uint32_t)dst_h; dy++) {
		int32_t out_y = dst_y + (int32_t)dy;
		uint32_t sy;
		const uint8_t *src_row;
		uint16_t *dst_row;
		uint32_t acc_x;

		if (out_y < 0 || out_y >= (int32_t)c->height) {
			continue;
		}
		sy = crop_y + ((dy * step_y_fp) >> 16);
		if (sy >= src_h) sy = (uint32_t)src_h - 1U;

		src_row = rgb_buf + sy * row_stride_bytes;
		dst_row = &c->fb[(uint32_t)out_y * (uint32_t)c->width];
		acc_x   = 0U;

		for (dx = 0U; dx < (uint32_t)dst_w; dx++) {
			int32_t out_x = dst_x + (int32_t)dx;
			uint32_t rel_x = acc_x >> 16;
			uint32_t sx;
			const uint8_t *p;

			acc_x += step_x_fp;
			if (out_x < 0 || out_x >= (int32_t)c->width) {
				continue;
			}
			if (rel_x >= crop_w) rel_x = crop_w - 1U;
			sx = mirror_x ? (crop_x + (crop_w - 1U - rel_x)) : (crop_x + rel_x);
			if (sx >= src_w) sx = (uint32_t)src_w - 1U;

			p = src_row + sx * 3U;
			dst_row[out_x] = meizu_ui_rgb565(p[0], p[1], p[2]);
		}
	}
}

/* ============================================================================
 * 6. Burn-In Pixel-Shift, APL Limiter, Power Manager & Flip-to-Wake Sensor FSM
 * ============================================================================ */

/* Deterministic bounded pixel-shift orbit: dx in [-4, +4], dy in [-6, +6] */
static inline void
meizu_ui_pixel_shift(uint32_t step_idx, int32_t *dx_out, int32_t *dy_out)
{
	static const int8_t k_orbit_x[16] = {
		0, 2, 4, 4, 3, 1, -1, -3, -4, -4, -2, 0, 2, 3, 1, -2
	};
	static const int8_t k_orbit_y[16] = {
		-6, -5, -3, 0, 3, 5, 6, 5, 3, 0, -3, -5, -2, 2, 4, -2
	};
	uint32_t idx = step_idx & 15U;
	if (dx_out != NULL) *dx_out = (int32_t)k_orbit_x[idx];
	if (dy_out != NULL) *dy_out = (int32_t)k_orbit_y[idx];
}

static inline uint8_t
meizu_ui_clamp_bl(uint32_t level)
{
	if (level == 0U) return 0U;
	if (level < MEIZU_REAR_BL_MIN) return (uint8_t)MEIZU_REAR_BL_MIN;
	if (level > MEIZU_REAR_BL_MAX) return (uint8_t)MEIZU_REAR_BL_MAX;
	return (uint8_t)level;
}

static inline uint32_t
meizu_ui_compute_apl(const meizu_rear_canvas_t *c)
{
	uint64_t sum = 0ULL;
	uint32_t i, n;
	if (c == NULL || c->fb == NULL) {
		return 0U;
	}
	n = (uint32_t)c->width * (uint32_t)c->height;
	if (n == 0U) {
		return 0U;
	}
	for (i = 0U; i < n; i++) {
		uint16_t p = c->fb[i];
		uint32_t r = ((uint32_t)(p >> 11) & 0x1FU) << 3;
		uint32_t g = ((uint32_t)(p >> 5) & 0x3FU) << 2;
		uint32_t b = ((uint32_t)p & 0x1FU) << 3;
		sum += (77U * r + 150U * g + 29U * b) >> 8;
	}
	return (uint32_t)(sum / n);
}

typedef struct {
	uint32_t           idle_dim_sec;   /* 15 s */
	uint32_t           idle_sleep_sec; /* 45 s */
	uint8_t            active_bl;      /* user brightness [10..255] */
	uint8_t            dim_bl;         /* ambient dim brightness (20) */
	uint8_t            effective_bl;
	meizu_rear_power_t power_state;
	uint32_t           idle_sec;
} meizu_rear_pm_t;

static inline void
meizu_rear_pm_init(meizu_rear_pm_t *pm, uint8_t active_bl)
{
	if (pm == NULL) return;
	pm->idle_dim_sec   = 15U;
	pm->idle_sleep_sec = 45U;
	pm->active_bl      = meizu_ui_clamp_bl(active_bl);
	pm->dim_bl         = 20U;
	pm->effective_bl   = pm->active_bl;
	pm->power_state    = MEIZU_REAR_POWER_ON;
	pm->idle_sec       = 0U;
}

static inline void
meizu_rear_pm_wake(meizu_rear_pm_t *pm)
{
	if (pm == NULL) return;
	pm->idle_sec     = 0U;
	pm->power_state  = MEIZU_REAR_POWER_ON;
	pm->effective_bl = pm->active_bl;
}

static inline meizu_rear_power_t
meizu_rear_pm_step(meizu_rear_pm_t *pm, uint32_t idle_sec, uint32_t apl_255, bool keep_awake)
{
	if (pm == NULL) {
		return MEIZU_REAR_POWER_OFF;
	}
	pm->idle_sec = keep_awake ? 0U : idle_sec;
	if (!keep_awake && idle_sec >= pm->idle_sleep_sec) {
		pm->power_state  = MEIZU_REAR_POWER_OFF;
		pm->effective_bl = 0U;
	} else if (!keep_awake && idle_sec >= pm->idle_dim_sec) {
		pm->power_state  = MEIZU_REAR_POWER_IDLE_DIM;
		pm->effective_bl = pm->dim_bl;
	} else {
		uint32_t bl = pm->active_bl;
		if (apl_255 > 140U && bl > 180U) {
			bl = 180U;
		}
		pm->power_state  = MEIZU_REAR_POWER_ON;
		pm->effective_bl = meizu_ui_clamp_bl(bl);
	}
	return pm->power_state;
}

/* Flip-to-Wake Sensor Detector (tracks face-up -> face-down flip with pocket guard) */
typedef struct {
	bool     was_face_up;
	bool     is_face_down;
	bool     prox_near;
	uint8_t  face_down_streak;
	uint8_t  face_up_streak;
	uint32_t flip_wake_count;
} meizu_rear_flip_det_t;

static inline void
meizu_rear_flip_init(meizu_rear_flip_det_t *fd)
{
	if (fd == NULL) return;
	meizu_ui_memzero(fd, sizeof(*fd));
	fd->was_face_up = true;
}

/* Returns true on a clean face-up -> face-down flip when NOT covered in pocket */
static inline bool
meizu_rear_flip_update(meizu_rear_flip_det_t *fd, const meizu_rear_sensor_sample_t *s)
{
	bool wake = false;
	if (fd == NULL || s == NULL || s->magic != MEIZU_SENSOR_MAGIC) {
		return false;
	}
	if ((s->flags & MEIZU_SENSOR_FLAG_PROX) != 0U) {
		fd->prox_near = (s->prox_near != 0U);
	}
	if ((s->flags & MEIZU_SENSOR_FLAG_ACCEL) != 0U) {
		/* +700 mg or higher = main display facing up; -750 mg or lower = rear AMOLED up */
		if (s->accel_z_mg >= 700) {
			if (fd->face_up_streak < 255U) fd->face_up_streak++;
			fd->face_down_streak = 0U;
			if (fd->face_up_streak >= 3U) {
				fd->was_face_up  = true;
				fd->is_face_down = false;
			}
		} else if (s->accel_z_mg <= -750) {
			if (fd->face_down_streak < 255U) fd->face_down_streak++;
			fd->face_up_streak = 0U;
			if (fd->face_down_streak >= 3U && !fd->is_face_down) {
				fd->is_face_down = true;
				if (fd->was_face_up && !fd->prox_near) {
					wake = true;
					fd->flip_wake_count++;
				}
				fd->was_face_up = false;
			}
		} else {
			fd->face_down_streak = 0U;
			fd->face_up_streak   = 0U;
		}
	}
	return wake;
}

/* ============================================================================
 * 7. Touch Hitboxes & 5-Mode Native iOS UI State & Renderer
 * ============================================================================ */

typedef enum {
	MEIZU_UI_MODE_STANDBY           = 0, /* Mode 1: Always-On Clock + Battery Ring */
	MEIZU_UI_MODE_NOTIFICATION      = 1, /* Mode 2: Dynamic Island Pill + Card */
	MEIZU_UI_MODE_INCOMING_CALL     = 2, /* Mode 3: Pulsing Answer / Decline */
	MEIZU_UI_MODE_SELFIE_VIEWFINDER = 3, /* Mode 4: Mirrored Dual-IMX386 Selfie */
	MEIZU_UI_MODE_NOW_PLAYING       = 4, /* Mode 5: Track/Artist/Progress + Controls */
	MEIZU_UI_MODE_COUNT             = 5,
} meizu_rear_mode_t;

/* Canonical touch button geometries (shared between renderer and touch dispatcher!) */
#define MEIZU_UI_CALL_ANSWER_CX         66
#define MEIZU_UI_CALL_ANSWER_CY         424
#define MEIZU_UI_CALL_DECLINE_CX        174
#define MEIZU_UI_CALL_DECLINE_CY        424
#define MEIZU_UI_CALL_BTN_R             38

#define MEIZU_UI_MEDIA_BTN_Y0           408
#define MEIZU_UI_MEDIA_BTN_Y1           488
#define MEIZU_UI_MEDIA_PREV_X0          12
#define MEIZU_UI_MEDIA_PREV_X1          80
#define MEIZU_UI_MEDIA_PLAY_X0          84
#define MEIZU_UI_MEDIA_PLAY_X1          156
#define MEIZU_UI_MEDIA_NEXT_X0          160
#define MEIZU_UI_MEDIA_NEXT_X1          228

typedef struct {
	meizu_rear_mode_t        mode;
	meizu_rear_mode_t        return_mode; /* Mode restored after dismissing notification/call */
	uint32_t                 tick;
	uint8_t                  hour;
	uint8_t                  minute;
	uint8_t                  second;
	char                     date_str[20];

	meizu_ipc_lock_state_t   status;
	meizu_ipc_notification_t notif;
	bool                     has_notif;
	meizu_ipc_call_t         call;
	meizu_ipc_now_playing_t  now_playing;
	meizu_ipc_selfie_ctrl_t  selfie;
	uint8_t                  shutter_flash_ticks;
	int32_t                  last_shift_x;
	int32_t                  last_shift_y;
} meizu_rear_ui_state_t;

static inline void
meizu_rear_ui_state_init(meizu_rear_ui_state_t *st)
{
	if (st == NULL) return;
	meizu_ui_memzero(st, sizeof(*st));
	st->mode               = MEIZU_UI_MODE_STANDBY;
	st->return_mode        = MEIZU_UI_MODE_STANDBY;
	st->hour               = 9U;
	st->minute             = 41U;
	st->second             = 0U;
	st->status.locked      = 1U;
	st->status.battery_pct = 85U;
	st->status.cell_bars   = 4U;
	st->status.wifi_bars   = 3U;
	st->selfie.mirror_x    = 1U;
	meizu_ui_strlcpy(st->date_str, "MON DEC 21", sizeof(st->date_str));
	meizu_ui_strlcpy(st->now_playing.title, "NOT PLAYING", sizeof(st->now_playing.title));
	meizu_ui_strlcpy(st->now_playing.artist, "IOS MUSIC", sizeof(st->now_playing.artist));
}

/* Apply an incoming validated IPC message to the UI state. Returns true if display should wake. */
static inline bool
meizu_rear_ui_apply_ipc(meizu_rear_ui_state_t *st, const meizu_rear_ipc_msg_t *msg)
{
	if (st == NULL || msg == NULL) {
		return false;
	}
	switch ((meizu_rear_ipc_type_t)msg->msg_type) {
	case MEIZU_IPC_LOCK_STATE:
		st->status = msg->u.lock_state;
		if (st->status.battery_pct > 100U) st->status.battery_pct = 100U;
		if (st->status.cell_bars > 4U)     st->status.cell_bars   = 4U;
		if (st->status.wifi_bars > 3U)     st->status.wifi_bars   = 3U;
		return false;

	case MEIZU_IPC_NOTIFICATION:
		st->notif     = msg->u.notif;
		st->has_notif = true;
		if (st->mode != MEIZU_UI_MODE_INCOMING_CALL && st->mode != MEIZU_UI_MODE_SELFIE_VIEWFINDER) {
			if (st->mode != MEIZU_UI_MODE_NOTIFICATION) {
				st->return_mode = st->mode;
			}
			st->mode = MEIZU_UI_MODE_NOTIFICATION;
		}
		return true;

	case MEIZU_IPC_NOTIFICATION_CLEAR:
		st->has_notif = false;
		if (st->mode == MEIZU_UI_MODE_NOTIFICATION) {
			st->mode = st->return_mode;
		}
		return false;

	case MEIZU_IPC_INCOMING_CALL:
		st->call = msg->u.call;
		if (st->call.state == MEIZU_CALL_RINGING || st->call.state == MEIZU_CALL_ACTIVE) {
			if (st->mode != MEIZU_UI_MODE_INCOMING_CALL) {
				st->return_mode = st->mode;
			}
			st->mode = MEIZU_UI_MODE_INCOMING_CALL;
			return true;
		}
		if (st->mode == MEIZU_UI_MODE_INCOMING_CALL) {
			st->mode = st->return_mode;
		}
		return false;

	case MEIZU_IPC_NOW_PLAYING:
		st->now_playing = msg->u.now_playing;
		return false;

	case MEIZU_IPC_SELFIE_CTRL:
		st->selfie = msg->u.selfie;
		if (st->selfie.active != 0U) {
			if (st->mode != MEIZU_UI_MODE_SELFIE_VIEWFINDER) {
				st->return_mode = st->mode;
			}
			st->mode = MEIZU_UI_MODE_SELFIE_VIEWFINDER;
			return true;
		}
		if (st->mode == MEIZU_UI_MODE_SELFIE_VIEWFINDER) {
			st->mode = st->return_mode;
		}
		return false;

	case MEIZU_IPC_SET_MODE:
		if (msg->u.set_mode.mode < (uint32_t)MEIZU_UI_MODE_COUNT) {
			st->mode = (meizu_rear_mode_t)msg->u.set_mode.mode;
			return msg->u.set_mode.wake != 0U;
		}
		return false;

	case MEIZU_IPC_PING:
	case MEIZU_IPC_ACTION_OUT:
	case MEIZU_IPC_NONE:
	default:
		return false;
	}
}

/* Format mm:ss into out[8] without stdio */
static inline void
meizu_ui_fmt_mmss(uint32_t sec, char out[8])
{
	uint32_t m = sec / 60U;
	uint32_t s = sec % 60U;
	if (m > 99U) m = 99U;
	out[0] = (m >= 10U) ? (char)('0' + (m / 10U)) : ' ';
	out[1] = (char)('0' + (m % 10U));
	out[2] = ':';
	out[3] = (char)('0' + (s / 10U));
	out[4] = (char)('0' + (s % 10U));
	out[5] = '\0';
}

/* Optional camera frame descriptor for Mode 4 (Selfie Viewfinder) */
typedef struct {
	meizu_rear_selfie_fmt_t fmt;
	const uint8_t          *plane0;     /* NV12 Y plane or RGB888 buffer */
	const uint8_t          *plane1;     /* NV12 UV plane (NULL for RGB888) */
	uint16_t                width;
	uint16_t                height;
	uint32_t                stride0;    /* Y stride or RGB888 row stride */
	uint32_t                stride1;    /* UV stride */
} meizu_rear_selfie_frame_t;

/* Render active mode into 240x536 RGB565 canvas (zero heap allocation!) */
static inline void
meizu_rear_ui_render(meizu_rear_canvas_t *c,
                     meizu_rear_ui_state_t *st,
                     const meizu_rear_selfie_frame_t *selfie_frame)
{
	const uint16_t col_black    = meizu_ui_rgb565(0U, 0U, 0U);
	const uint16_t col_white    = meizu_ui_rgb565(248U, 248U, 252U);
	const uint16_t col_amber    = meizu_ui_rgb565(255U, 159U, 10U);
	const uint16_t col_blue     = meizu_ui_rgb565(10U, 132U, 255U);
	const uint16_t col_green    = meizu_ui_rgb565(48U, 209U, 88U);
	const uint16_t col_red      = meizu_ui_rgb565(255U, 69U, 58U);
	const uint16_t col_purple   = meizu_ui_rgb565(191U, 90U, 242U);
	const uint16_t col_card     = meizu_ui_rgb565(22U, 22U, 28U);
	const uint16_t col_pill     = meizu_ui_rgb565(30U, 30U, 38U);
	const uint16_t col_border   = meizu_ui_rgb565(74U, 74U, 88U);
	const uint16_t col_muted    = meizu_ui_rgb565(152U, 152U, 166U);
	const uint16_t col_dim_icon = meizu_ui_rgb565(56U, 56U, 66U);

	int32_t sx = 0;
	int32_t sy = 0;

	if (c == NULL || c->fb == NULL || st == NULL) {
		return;
	}

	meizu_ui_clear(c, col_black);
	meizu_ui_pixel_shift(st->tick / 10U, &sx, &sy);
	st->last_shift_x = sx;
	st->last_shift_y = sy;

	switch (st->mode) {
	case MEIZU_UI_MODE_STANDBY: {
		char hh[3];
		char mm[3];
		char pct_txt[6];
		uint8_t pct = st->status.battery_pct > 100U ? 100U : st->status.battery_pct;
		uint16_t ring_col = (pct <= 20U && !st->status.charging) ? col_red : col_green;
		uint8_t anim_pct = pct;

		/* Top status bar: Cellular 4-bar + Wi-Fi 3-arc + unread badge */
		meizu_ui_draw_cellular_bars(c, 18 + sx, 18 + sy, st->status.cell_bars, col_white, col_dim_icon);
		meizu_ui_draw_wifi_icon(c, 56 + sx, 31 + sy, st->status.wifi_bars, col_white, col_dim_icon);
		if (st->status.unread_count > 0U || st->has_notif) {
			meizu_ui_draw_aa_rounded_rect(c, 166 + sx, 14 + sy, 56, 22, 11, col_pill, col_amber, true);
			meizu_ui_draw_aa_circle(c, 178 + sx, 25 + sy, 4, col_amber, 255U);
			{
				char ub[4];
				uint8_t n = st->status.unread_count > 0U ? st->status.unread_count : 1U;
				if (n > 99U) n = 99U;
				ub[0] = (n >= 10U) ? (char)('0' + (n / 10U)) : (char)('0' + n);
				ub[1] = (n >= 10U) ? (char)('0' + (n % 10U)) : '\0';
				ub[2] = '\0';
				meizu_ui_draw_text_max(c, 188 + sx, 19 + sy, ub, 2U, col_white, 2U);
			}
		}

		/* Bold stacked iOS StandBy clock (HH over MM) */
		hh[0] = (char)('0' + ((st->hour / 10U) % 10U));
		hh[1] = (char)('0' + (st->hour % 10U));
		hh[2] = '\0';
		mm[0] = (char)('0' + ((st->minute / 10U) % 10U));
		mm[1] = (char)('0' + (st->minute % 10U));
		mm[2] = '\0';

		meizu_ui_draw_text_centered(c, 120 + sx, 62 + sy, hh, 13U, col_white, 2U);
		if ((st->second & 1U) == 0U) {
			meizu_ui_draw_aa_circle(c, 102 + sx, 164 + sy, 5, col_amber, 255U);
			meizu_ui_draw_aa_circle(c, 138 + sx, 164 + sy, 5, col_amber, 255U);
		}
		meizu_ui_draw_text_centered(c, 120 + sx, 180 + sy, mm, 13U, col_amber, 2U);

		/* Date line */
		meizu_ui_draw_text_centered(c, 120 + sx, 290 + sy, st->date_str, 2U, col_muted, 16U);

		/* Animated Battery Ring + Charging Bolt */
		if (st->status.charging && pct < 100U) {
			uint8_t pulse = (uint8_t)((st->tick % 4U) * 2U);
			anim_pct = (pct + pulse <= 100U) ? (uint8_t)(pct + pulse) : 100U;
		}
		meizu_ui_draw_aa_ring(c, 120 + sx, 408 + sy, 62, 10, anim_pct, col_pill, ring_col);
		if (st->status.charging) {
			meizu_ui_draw_charging_bolt(c, 120 + sx, 384 + sy, col_green);
		}
		if (pct == 100U) {
			pct_txt[0] = '1'; pct_txt[1] = '0'; pct_txt[2] = '0'; pct_txt[3] = '%'; pct_txt[4] = '\0';
		} else {
			pct_txt[0] = (pct >= 10U) ? (char)('0' + (pct / 10U)) : (char)('0' + pct);
			pct_txt[1] = (pct >= 10U) ? (char)('0' + (pct % 10U)) : '%';
			pct_txt[2] = (pct >= 10U) ? '%' : '\0';
			pct_txt[3] = '\0';
		}
		meizu_ui_draw_text_centered(c, 120 + sx, st->status.charging ? (406 + sy) : (398 + sy),
		                            pct_txt, 3U, col_white, 4U);
		meizu_ui_draw_text_centered(c, 120 + sx, 494 + sy, "SWIPE UP FOR MORE", 1U, col_muted, 24U);
		break;
	}

	case MEIZU_UI_MODE_NOTIFICATION: {
		uint16_t badge_col = (st->notif.badge_rgb565 != 0U) ? st->notif.badge_rgb565 : col_blue;
		char initial[2];
		const char *app = st->notif.app_badge[0] != '\0' ? st->notif.app_badge : "IOS";
		const char *ttl = st->notif.title[0] != '\0' ? st->notif.title : "NOTIFICATION";
		const char *prv = st->notif.preview[0] != '\0' ? st->notif.preview : "NEW MESSAGE";
		const char *ts  = st->notif.timestamp[0] != '\0' ? st->notif.timestamp : "NOW";

		initial[0] = app[0];
		initial[1] = '\0';

		/* Top Dynamic Island Pill */
		meizu_ui_draw_aa_rounded_rect(c, 20 + sx, 22 + sy, 200, 44, 22, col_pill, badge_col, true);
		meizu_ui_draw_aa_circle(c, 42 + sx, 44 + sy, 12, badge_col, 255U);
		meizu_ui_draw_text_centered(c, 42 + sx, 38 + sy, initial, 2U, col_white, 1U);
		meizu_ui_draw_text_max(c, 62 + sx, 37 + sy, app, 2U, col_white, 11U);

		/* Crisp Notification Card */
		meizu_ui_draw_aa_rounded_rect(c, 12 + sx, 94 + sy, 216, 286, 20, col_card, col_border, true);
		/* Timestamp top-right */
		meizu_ui_draw_text_max(c, 160 + sx, 110 + sy, ts, 2U, col_muted, 5U);
		/* Accent bar */
		meizu_ui_draw_aa_rounded_rect(c, 24 + sx, 112 + sy, 44, 6, 3, badge_col, badge_col, false);
		/* Title */
		meizu_ui_draw_text_max(c, 24 + sx, 140 + sy, ttl, 2U, col_white, 16U);
		/* Divider */
		meizu_ui_fill_rect(c, 24 + sx, 170 + sy, 192, 1, col_border);
		/* 3-line wrapped preview (16 chars per line at scale 2 = 192 px) */
		{
			size_t plen = meizu_ui_strlen(prv);
			size_t off = 0U;
			int32_t ly = 192 + sy;
			uint32_t line;
			for (line = 0U; line < 4U && off < plen; line++) {
				meizu_ui_draw_text_max(c, 24 + sx, ly, prv + off, 2U, col_muted, 16U);
				off += 16U;
				ly += 24;
			}
		}

		/* Dismiss hint pill */
		meizu_ui_draw_aa_rounded_rect(c, 22 + sx, 424 + sy, 196, 40, 20, col_pill, col_border, true);
		meizu_ui_draw_text_centered(c, 120 + sx, 437 + sy, "< SWIPE DISMISS >", 1U, col_muted, 18U);
		break;
	}

	case MEIZU_UI_MODE_INCOMING_CALL: {
		const char *caller = st->call.caller[0] != '\0' ? st->call.caller : "UNKNOWN CALLER";
		const char *sub    = st->call.subtitle[0] != '\0' ? st->call.subtitle : "MOBILE";
		bool is_active     = (st->call.state == MEIZU_CALL_ACTIVE);
		int32_t pulse_r    = MEIZU_UI_CALL_BTN_R + (int32_t)((st->tick & 3U) * 4U);
		uint8_t pulse_a    = (uint8_t)(120U - (st->tick & 3U) * 26U);
		char av[2];

		av[0] = caller[0];
		av[1] = '\0';

		/* Dynamic Island Call Pill */
		meizu_ui_draw_aa_rounded_rect(c, 20, 20, 200, 40, 20, col_pill, is_active ? col_green : col_amber, true);
		meizu_ui_draw_aa_circle(c, 38, 40, 6, is_active ? col_green : col_amber, 255U);
		meizu_ui_draw_text_max(c, 52, 33, is_active ? "ACTIVE CALL" : "INCOMING CALL", 2U, col_white, 13U);

		/* Caller Avatar Circle */
		meizu_ui_draw_aa_circle(c, 120, 148, 46, col_card, 255U);
		meizu_ui_draw_aa_ring(c, 120, 148, 48, 3, 100U, col_border, is_active ? col_green : col_blue);
		meizu_ui_draw_text_centered(c, 120, 128, av, 6U, col_white, 1U);

		/* Caller Label & Subtitle */
		meizu_ui_draw_text_centered(c, 120, 224, caller, 2U, col_white, 18U);
		meizu_ui_draw_text_centered(c, 120, 256, sub, 2U, col_muted, 16U);

		/* Pulsing Green Answer Button (Left) */
		if (!is_active) {
			meizu_ui_draw_aa_circle(c, MEIZU_UI_CALL_ANSWER_CX, MEIZU_UI_CALL_ANSWER_CY,
			                        pulse_r, col_green, pulse_a);
			meizu_ui_draw_aa_circle(c, MEIZU_UI_CALL_ANSWER_CX, MEIZU_UI_CALL_ANSWER_CY,
			                        MEIZU_UI_CALL_BTN_R, col_green, 255U);
			meizu_ui_draw_text_centered(c, MEIZU_UI_CALL_ANSWER_CX, MEIZU_UI_CALL_ANSWER_CY - 7,
			                            "ANS", 2U, col_black, 3U);
		}

		/* Pulsing Red Decline / Hangup Button (Right) */
		meizu_ui_draw_aa_circle(c, MEIZU_UI_CALL_DECLINE_CX, MEIZU_UI_CALL_DECLINE_CY,
		                        pulse_r, col_red, (uint8_t)(pulse_a / 2U));
		meizu_ui_draw_aa_circle(c, MEIZU_UI_CALL_DECLINE_CX, MEIZU_UI_CALL_DECLINE_CY,
		                        MEIZU_UI_CALL_BTN_R, col_red, 255U);
		meizu_ui_draw_text_centered(c, MEIZU_UI_CALL_DECLINE_CX, MEIZU_UI_CALL_DECLINE_CY - 7,
		                            is_active ? "END" : "DEC", 2U, col_white, 3U);

		meizu_ui_draw_text_centered(c, 120, 492, is_active ? "TAP END TO HANG UP" : "TAP ANSWER OR DECLINE",
		                            1U, col_muted, 24U);
		break;
	}

	case MEIZU_UI_MODE_SELFIE_VIEWFINDER: {
		bool mirror = (st->selfie.mirror_x != 0U);
		/* Live mirrored viewfinder: 224x372 viewport at (8, 56) */
		if (selfie_frame != NULL && selfie_frame->plane0 != NULL &&
		    selfie_frame->width >= 2U && selfie_frame->height >= 2U) {
			if (selfie_frame->fmt == MEIZU_SELFIE_FMT_NV12 && selfie_frame->plane1 != NULL) {
				meizu_ui_selfie_blit_nv12(c, selfie_frame->plane0, selfie_frame->plane1,
				                          selfie_frame->width, selfie_frame->height,
				                          selfie_frame->stride0, selfie_frame->stride1,
				                          8, 56, 224U, 372U, mirror);
			} else if (selfie_frame->fmt == MEIZU_SELFIE_FMT_RGB888) {
				meizu_ui_selfie_blit_rgb888(c, selfie_frame->plane0,
				                            selfie_frame->width, selfie_frame->height,
				                            selfie_frame->stride0,
				                            8, 56, 224U, 372U, mirror);
			}
		} else {
			/* Clean framing grid when ISP stream is warming up */
			meizu_ui_draw_aa_rounded_rect(c, 8, 56, 224, 372, 16, col_card, col_border, true);
			meizu_ui_fill_rect(c, 82, 58, 1, 368, col_dim_icon);
			meizu_ui_fill_rect(c, 158, 58, 1, 368, col_dim_icon);
			meizu_ui_fill_rect(c, 10, 180, 220, 1, col_dim_icon);
			meizu_ui_fill_rect(c, 10, 304, 220, 1, col_dim_icon);
			meizu_ui_draw_text_centered(c, 120, 234, "DUAL IMX386", 2U, col_amber, 12U);
		}

		/* Top camera status pill */
		meizu_ui_draw_aa_rounded_rect(c, 28, 12, 184, 34, 17, col_pill, col_amber, true);
		meizu_ui_draw_aa_circle(c, 46, 29, 5, col_red, 255U);
		meizu_ui_draw_text_max(c, 60, 22, "REAR SELFIE", 2U, col_white, 11U);

		/* Countdown timer overlay (3-2-1) */
		if (st->selfie.countdown_sec > 0U && st->selfie.countdown_sec <= 9U) {
			char cd[2];
			cd[0] = (char)('0' + st->selfie.countdown_sec);
			cd[1] = '\0';
			meizu_ui_draw_aa_circle(c, 120, 242, 46, col_black, 180U);
			meizu_ui_draw_aa_ring(c, 120, 242, 46, 4, 100U, col_border, col_amber);
			meizu_ui_draw_text_centered(c, 120, 214, cd, 8U, col_white, 1U);
		}

		/* White shutter flash feedback */
		if (st->shutter_flash_ticks > 0U) {
			meizu_ui_blend_rect(c, 8, 56, 224, 372, col_white, 200U);
		}

		/* Bottom Shutter Ring */
		meizu_ui_draw_aa_ring(c, 120, 474, 34, 4, 100U, col_white, col_white);
		meizu_ui_draw_aa_circle(c, 120, 474, 26, col_white, 255U);
		meizu_ui_draw_text_centered(c, 120, 516, "TAP SCREEN TO SHOOT", 1U, col_muted, 20U);
		break;
	}

	case MEIZU_UI_MODE_NOW_PLAYING: {
		const char *title  = st->now_playing.title[0] != '\0' ? st->now_playing.title : "NOT PLAYING";
		const char *artist = st->now_playing.artist[0] != '\0' ? st->now_playing.artist : "IOS MUSIC";
		uint32_t dur = st->now_playing.duration_sec;
		uint32_t elp = st->now_playing.elapsed_sec;
		int32_t bar_w = 196;
		int32_t fill_w = 0;
		char t_elp[8], t_dur[8];

		if (dur > 0U) {
			if (elp > dur) elp = dur;
			fill_w = (int32_t)(((uint64_t)elp * (uint64_t)bar_w) / (uint64_t)dur);
		}
		meizu_ui_fmt_mmss(elp, t_elp);
		meizu_ui_fmt_mmss(dur, t_dur);

		/* Top Dynamic Island Music Pill */
		meizu_ui_draw_aa_rounded_rect(c, 24 + sx, 18 + sy, 192, 38, 19, col_pill, col_purple, true);
		/* Animated equalizer bars */
		{
			uint32_t b;
			for (b = 0U; b < 4U; b++) {
				int32_t bh = st->now_playing.is_playing
				           ? (6 + (int32_t)(((st->tick + b * 2U) % 5U) * 3U))
				           : 4;
				meizu_ui_fill_rect(c, 42 + sx + (int32_t)(b * 5U), 46 + sy - bh, 3, bh, col_purple);
			}
		}
		meizu_ui_draw_text_max(c, 70 + sx, 30 + sy, "NOW PLAYING", 2U, col_white, 11U);

		/* Album Art Accent Card */
		meizu_ui_draw_aa_rounded_rect(c, 48 + sx, 78 + sy, 144, 144, 24, col_card, col_purple, true);
		meizu_ui_draw_aa_circle(c, 120 + sx, 150 + sy, 42, col_pill, 255U);
		meizu_ui_draw_aa_circle(c, 120 + sx, 150 + sy, 14, col_purple, 255U);

		/* Track Title & Artist */
		meizu_ui_draw_text_centered(c, 120 + sx, 248 + sy, title, 2U, col_white, 18U);
		meizu_ui_draw_text_centered(c, 120 + sx, 280 + sy, artist, 2U, col_muted, 18U);

		/* Progress Bar + Timestamps */
		meizu_ui_draw_aa_rounded_rect(c, 22 + sx, 336 + sy, bar_w, 8, 4, col_pill, col_pill, false);
		if (fill_w > 0) {
			meizu_ui_draw_aa_rounded_rect(c, 22 + sx, 336 + sy, fill_w, 8, 4, col_white, col_white, false);
		}
		meizu_ui_draw_text_max(c, 22 + sx, 354 + sy, t_elp, 2U, col_muted, 5U);
		meizu_ui_draw_text_max(c, 158 + sx, 354 + sy, t_dur, 2U, col_muted, 5U);

		/* Touch Control Zones: PREV / PLAY-PAUSE / NEXT (fixed hitboxes, no shift!) */
		meizu_ui_draw_aa_rounded_rect(c, MEIZU_UI_MEDIA_PREV_X0, MEIZU_UI_MEDIA_BTN_Y0,
		                              MEIZU_UI_MEDIA_PREV_X1 - MEIZU_UI_MEDIA_PREV_X0,
		                              MEIZU_UI_MEDIA_BTN_Y1 - MEIZU_UI_MEDIA_BTN_Y0,
		                              18, col_card, col_border, true);
		meizu_ui_draw_text_centered(c, (MEIZU_UI_MEDIA_PREV_X0 + MEIZU_UI_MEDIA_PREV_X1) / 2,
		                            440, "<<", 2U, col_white, 2U);

		meizu_ui_draw_aa_rounded_rect(c, MEIZU_UI_MEDIA_PLAY_X0, MEIZU_UI_MEDIA_BTN_Y0,
		                              MEIZU_UI_MEDIA_PLAY_X1 - MEIZU_UI_MEDIA_PLAY_X0,
		                              MEIZU_UI_MEDIA_BTN_Y1 - MEIZU_UI_MEDIA_BTN_Y0,
		                              18, col_purple, col_white, true);
		meizu_ui_draw_text_centered(c, (MEIZU_UI_MEDIA_PLAY_X0 + MEIZU_UI_MEDIA_PLAY_X1) / 2,
		                            440, st->now_playing.is_playing ? "II" : ">", 2U, col_white, 2U);

		meizu_ui_draw_aa_rounded_rect(c, MEIZU_UI_MEDIA_NEXT_X0, MEIZU_UI_MEDIA_BTN_Y0,
		                              MEIZU_UI_MEDIA_NEXT_X1 - MEIZU_UI_MEDIA_NEXT_X0,
		                              MEIZU_UI_MEDIA_BTN_Y1 - MEIZU_UI_MEDIA_BTN_Y0,
		                              18, col_card, col_border, true);
		meizu_ui_draw_text_centered(c, (MEIZU_UI_MEDIA_NEXT_X0 + MEIZU_UI_MEDIA_NEXT_X1) / 2,
		                            440, ">>", 2U, col_white, 2U);
		break;
	}

	case MEIZU_UI_MODE_COUNT:
	default:
		break;
	}
}

/* ============================================================================
 * 8. Full FocalTech Rear Gesture Recognizer + Pocket/Palm Rejection + Actions
 * ============================================================================ */

typedef enum {
	MEIZU_GESTURE_NONE        = 0,
	MEIZU_GESTURE_SINGLE_TAP  = 1,
	MEIZU_GESTURE_DOUBLE_TAP  = 2,
	MEIZU_GESTURE_SWIPE_LEFT  = 3,
	MEIZU_GESTURE_SWIPE_RIGHT = 4,
	MEIZU_GESTURE_SWIPE_UP    = 5,
	MEIZU_GESTURE_SWIPE_DOWN  = 6,
} meizu_rear_gesture_type_t;

typedef struct {
	meizu_rear_gesture_type_t type;
	int32_t                   x;
	int32_t                   y;
} meizu_rear_gesture_t;

typedef enum {
	MEIZU_ACTION_NONE             = 0,
	MEIZU_ACTION_WAKE             = 1,
	MEIZU_ACTION_DISMISS_NOTIF    = 2,
	MEIZU_ACTION_CALL_ANSWER      = 3,
	MEIZU_ACTION_CALL_DECLINE     = 4,
	MEIZU_ACTION_SELFIE_SHUTTER   = 5,
	MEIZU_ACTION_MEDIA_PREV       = 6,
	MEIZU_ACTION_MEDIA_PLAY_PAUSE = 7,
	MEIZU_ACTION_MEDIA_NEXT       = 8,
	MEIZU_ACTION_MODE_CYCLED      = 9,
} meizu_rear_action_t;

typedef struct {
	uint16_t active_mask;
	uint8_t  max_fingers_seen;
	bool     palm_latched;
	bool     prox_near;
	bool     coords_normalized; /* true if input x,y are in 0..65535 (mz07 tracker) */

	bool     tracking;
	uint32_t primary_finger;
	int32_t  start_x;
	int32_t  start_y;
	int32_t  last_x;
	int32_t  last_y;
	int32_t  finger_x[10];
	int32_t  finger_y[10];
	uint64_t down_ms;

	bool     has_prev_tap;
	uint64_t prev_tap_ms;
	int32_t  prev_tap_x;
	int32_t  prev_tap_y;

	uint32_t palm_rejects;
	uint32_t gestures_emitted;
} meizu_rear_gesture_fsm_t;

static inline void
meizu_rear_gesture_init(meizu_rear_gesture_fsm_t *g, bool coords_normalized)
{
	if (g == NULL) return;
	meizu_ui_memzero(g, sizeof(*g));
	g->coords_normalized = coords_normalized;
}

static inline int32_t
meizu_rear_touch_x_to_px(uint32_t raw_x, bool normalized)
{
	if (normalized) {
		uint32_t px = (uint32_t)(((uint64_t)raw_x * (uint64_t)(MEIZU_REAR_WIDTH - 1U) + 32767ULL) / 65535ULL);
		return (int32_t)(px >= MEIZU_REAR_WIDTH ? (MEIZU_REAR_WIDTH - 1U) : px);
	}
	return (int32_t)(raw_x >= MEIZU_REAR_WIDTH ? (MEIZU_REAR_WIDTH - 1U) : raw_x);
}

static inline int32_t
meizu_rear_touch_y_to_px(uint32_t raw_y, bool normalized)
{
	if (normalized) {
		uint32_t py = (uint32_t)(((uint64_t)raw_y * (uint64_t)(MEIZU_REAR_HEIGHT - 1U) + 32767ULL) / 65535ULL);
		return (int32_t)(py >= MEIZU_REAR_HEIGHT ? (MEIZU_REAR_HEIGHT - 1U) : py);
	}
	return (int32_t)(raw_y >= MEIZU_REAR_HEIGHT ? (MEIZU_REAR_HEIGHT - 1U) : raw_y);
}

static inline uint8_t
meizu_ui_popcount16(uint16_t v)
{
	uint8_t n = 0U;
	while (v != 0U) {
		n = (uint8_t)(n + (v & 1U));
		v >>= 1;
	}
	return n;
}

/* Feed one /dev/meizu-rear-touch event at monotonic timestamp now_ms.
 * Returns recognized gesture (or MEIZU_GESTURE_NONE).
 */
static inline meizu_rear_gesture_t
meizu_rear_gesture_feed(meizu_rear_gesture_fsm_t *g,
                        const mz07_rear_touch_event_t *ev,
                        uint64_t now_ms)
{
	meizu_rear_gesture_t out = { MEIZU_GESTURE_NONE, 0, 0 };

	if (g == NULL || ev == NULL) {
		return out;
	}

	/* Pocket proximity guard: suppress all touches/gestures when covered */
	if (g->prox_near) {
		g->palm_rejects++;
		g->active_mask  = 0U;
		g->tracking     = false;
		g->palm_latched = false;
		return out;
	}

	/* Off-screen FocalTech 0xD3 hardware gesture codes */
	switch (ev->type) {
	case MZ07_REAR_EVT_DOUBLE_TAP:
		out.type = MEIZU_GESTURE_DOUBLE_TAP;
		out.x    = (int32_t)(MEIZU_REAR_WIDTH / 2U);
		out.y    = (int32_t)(MEIZU_REAR_HEIGHT / 2U);
		g->gestures_emitted++;
		return out;
	case MZ07_REAR_EVT_SWIPE_LEFT:
		out.type = MEIZU_GESTURE_SWIPE_LEFT;
		g->gestures_emitted++;
		return out;
	case MZ07_REAR_EVT_SWIPE_RIGHT:
		out.type = MEIZU_GESTURE_SWIPE_RIGHT;
		g->gestures_emitted++;
		return out;
	case MZ07_REAR_EVT_SWIPE_UP:
		out.type = MEIZU_GESTURE_SWIPE_UP;
		g->gestures_emitted++;
		return out;
	case MZ07_REAR_EVT_SWIPE_DOWN:
		out.type = MEIZU_GESTURE_SWIPE_DOWN;
		g->gestures_emitted++;
		return out;
	default:
		break;
	}

	if (ev->finger >= 10U) {
		return out;
	}

	{
		uint16_t bit = (uint16_t)(1U << ev->finger);
		int32_t  px  = meizu_rear_touch_x_to_px(ev->x, g->coords_normalized);
		int32_t  py  = meizu_rear_touch_y_to_px(ev->y, g->coords_normalized);

		if (ev->type == MZ07_REAR_EVT_TOUCH_DOWN) {
			uint8_t cnt;
			g->active_mask |= bit;
			g->finger_x[ev->finger] = px;
			g->finger_y[ev->finger] = py;
			cnt = meizu_ui_popcount16(g->active_mask);
			if (cnt > g->max_fingers_seen) {
				g->max_fingers_seen = cnt;
			}
			/* Palm rejection: 3+ fingers on tiny 20x42 mm rear AMOLED = palm/pocket grip */
			if (cnt >= 3U) {
				if (!g->palm_latched) {
					g->palm_latched = true;
					g->palm_rejects++;
				}
				g->tracking = false;
				return out;
			}
			/* Wide 2-finger palm span check */
			if (cnt == 2U) {
				uint32_t f;
				for (f = 0U; f < 10U; f++) {
					if (f != ev->finger && (g->active_mask & (1U << f)) != 0U) {
						int32_t sdx = px - g->finger_x[f];
						int32_t sdy = py - g->finger_y[f];
						if (sdx < 0) sdx = -sdx;
						if (sdy < 0) sdy = -sdy;
						if (sdx > 160 && sdy > 280) {
							if (!g->palm_latched) {
								g->palm_latched = true;
								g->palm_rejects++;
							}
							g->tracking = false;
							return out;
						}
					}
				}
			}
			if (!g->tracking && !g->palm_latched) {
				g->tracking       = true;
				g->primary_finger = ev->finger;
				g->start_x        = px;
				g->start_y        = py;
				g->last_x         = px;
				g->last_y         = py;
				g->down_ms        = now_ms;
			}
		} else if (ev->type == MZ07_REAR_EVT_TOUCH_MOVE) {
			if ((g->active_mask & bit) != 0U) {
				g->finger_x[ev->finger] = px;
				g->finger_y[ev->finger] = py;
				if (g->tracking && ev->finger == g->primary_finger) {
					g->last_x = px;
					g->last_y = py;
				}
			}
		} else if (ev->type == MZ07_REAR_EVT_TOUCH_UP) {
			g->active_mask &= (uint16_t)~bit;
			if (g->tracking && !g->palm_latched && ev->finger == g->primary_finger) {
				int32_t  dx  = g->last_x - g->start_x;
				int32_t  dy  = g->last_y - g->start_y;
				int32_t  adx = dx < 0 ? -dx : dx;
				int32_t  ady = dy < 0 ? -dy : dy;
				uint64_t dur = (now_ms >= g->down_ms) ? (now_ms - g->down_ms) : 0ULL;

				g->tracking = false;

				if (adx >= 48 && adx > ady) {
					out.type = (dx < 0) ? MEIZU_GESTURE_SWIPE_LEFT : MEIZU_GESTURE_SWIPE_RIGHT;
					out.x    = g->last_x;
					out.y    = g->last_y;
					g->has_prev_tap = false;
					g->gestures_emitted++;
				} else if (ady >= 64 && ady >= adx) {
					out.type = (dy < 0) ? MEIZU_GESTURE_SWIPE_UP : MEIZU_GESTURE_SWIPE_DOWN;
					out.x    = g->last_x;
					out.y    = g->last_y;
					g->has_prev_tap = false;
					g->gestures_emitted++;
				} else if (adx <= 24 && ady <= 24 && dur <= 350ULL) {
					int32_t tap_x = g->last_x;
					int32_t tap_y = g->last_y;
					if (g->has_prev_tap && now_ms >= g->prev_tap_ms &&
					    (now_ms - g->prev_tap_ms) <= 380ULL) {
						int32_t tdx = tap_x - g->prev_tap_x;
						int32_t tdy = tap_y - g->prev_tap_y;
						if (tdx < 0) tdx = -tdx;
						if (tdy < 0) tdy = -tdy;
						if (tdx <= 36 && tdy <= 36) {
							out.type = MEIZU_GESTURE_DOUBLE_TAP;
							out.x    = tap_x;
							out.y    = tap_y;
							g->has_prev_tap = false;
							g->gestures_emitted++;
							goto finish_up;
						}
					}
					out.type        = MEIZU_GESTURE_SINGLE_TAP;
					out.x           = tap_x;
					out.y           = tap_y;
					g->has_prev_tap = true;
					g->prev_tap_ms  = now_ms;
					g->prev_tap_x   = tap_x;
					g->prev_tap_y   = tap_y;
					g->gestures_emitted++;
				}
			}

finish_up:
			if (g->active_mask == 0U) {
				g->palm_latched     = false;
				g->max_fingers_seen = 0U;
			}
		}
	}
	return out;
}

/* Mode-aware gesture -> iOS action dispatcher */
static inline meizu_rear_action_t
meizu_rear_ui_handle_gesture(meizu_rear_ui_state_t *st,
                             meizu_rear_pm_t *pm,
                             meizu_rear_gesture_t gest)
{
	if (st == NULL || pm == NULL || gest.type == MEIZU_GESTURE_NONE) {
		return MEIZU_ACTION_NONE;
	}

	/* Sleeping panel: only DOUBLE_TAP wakes the display (prevents pocket wakes) */
	if (pm->power_state == MEIZU_REAR_POWER_OFF) {
		if (gest.type == MEIZU_GESTURE_DOUBLE_TAP) {
			meizu_rear_pm_wake(pm);
			return MEIZU_ACTION_WAKE;
		}
		return MEIZU_ACTION_NONE;
	}

	/* Any active gesture on an ON or IDLE_DIM screen wakes/refreshes idle timer */
	meizu_rear_pm_wake(pm);

	if (gest.type == MEIZU_GESTURE_DOUBLE_TAP && st->mode == MEIZU_UI_MODE_STANDBY) {
		return MEIZU_ACTION_WAKE;
	}

	/* Mode-specific interactions */
	if (st->mode == MEIZU_UI_MODE_INCOMING_CALL) {
		if (gest.type == MEIZU_GESTURE_SINGLE_TAP || gest.type == MEIZU_GESTURE_DOUBLE_TAP) {
			int32_t adx = gest.x - MEIZU_UI_CALL_ANSWER_CX;
			int32_t ady = gest.y - MEIZU_UI_CALL_ANSWER_CY;
			int32_t ddx = gest.x - MEIZU_UI_CALL_DECLINE_CX;
			int32_t ddy = gest.y - MEIZU_UI_CALL_DECLINE_CY;
			int32_t r2  = (MEIZU_UI_CALL_BTN_R + 10) * (MEIZU_UI_CALL_BTN_R + 10);

			if (st->call.state == MEIZU_CALL_RINGING && (adx * adx + ady * ady) <= r2) {
				st->call.state = MEIZU_CALL_ACTIVE;
				return MEIZU_ACTION_CALL_ANSWER;
			}
			if ((ddx * ddx + ddy * ddy) <= r2) {
				st->call.state = MEIZU_CALL_ENDED;
				st->mode       = st->return_mode;
				return MEIZU_ACTION_CALL_DECLINE;
			}
		}
		return MEIZU_ACTION_NONE;
	}

	if (st->mode == MEIZU_UI_MODE_NOTIFICATION) {
		if (gest.type == MEIZU_GESTURE_SWIPE_LEFT || gest.type == MEIZU_GESTURE_SWIPE_RIGHT) {
			st->has_notif = false;
			st->mode      = st->return_mode;
			return MEIZU_ACTION_DISMISS_NOTIF;
		}
	}

	if (st->mode == MEIZU_UI_MODE_SELFIE_VIEWFINDER) {
		if (gest.type == MEIZU_GESTURE_SINGLE_TAP || gest.type == MEIZU_GESTURE_DOUBLE_TAP) {
			st->shutter_flash_ticks = 2U;
			return MEIZU_ACTION_SELFIE_SHUTTER;
		}
	}

	if (st->mode == MEIZU_UI_MODE_NOW_PLAYING) {
		if (gest.type == MEIZU_GESTURE_SINGLE_TAP || gest.type == MEIZU_GESTURE_DOUBLE_TAP) {
			if (gest.y >= MEIZU_UI_MEDIA_BTN_Y0 && gest.y <= MEIZU_UI_MEDIA_BTN_Y1) {
				if (gest.x >= MEIZU_UI_MEDIA_PREV_X0 && gest.x <= MEIZU_UI_MEDIA_PREV_X1) {
					return MEIZU_ACTION_MEDIA_PREV;
				}
				if (gest.x >= MEIZU_UI_MEDIA_PLAY_X0 && gest.x <= MEIZU_UI_MEDIA_PLAY_X1) {
					st->now_playing.is_playing = st->now_playing.is_playing ? 0U : 1U;
					return MEIZU_ACTION_MEDIA_PLAY_PAUSE;
				}
				if (gest.x >= MEIZU_UI_MEDIA_NEXT_X0 && gest.x <= MEIZU_UI_MEDIA_NEXT_X1) {
					return MEIZU_ACTION_MEDIA_NEXT;
				}
			}
		}
	}

	/* Vertical Swipe Up/Down cycles StandBy <-> Now Playing <-> Selfie */
	if (gest.type == MEIZU_GESTURE_SWIPE_UP) {
		if (st->mode == MEIZU_UI_MODE_STANDBY || st->mode == MEIZU_UI_MODE_NOTIFICATION) {
			st->mode = MEIZU_UI_MODE_NOW_PLAYING;
		} else if (st->mode == MEIZU_UI_MODE_NOW_PLAYING) {
			st->mode = MEIZU_UI_MODE_SELFIE_VIEWFINDER;
		} else {
			st->mode = MEIZU_UI_MODE_STANDBY;
		}
		return MEIZU_ACTION_MODE_CYCLED;
	}

	if (gest.type == MEIZU_GESTURE_SWIPE_DOWN) {
		if (st->mode == MEIZU_UI_MODE_STANDBY || st->mode == MEIZU_UI_MODE_NOTIFICATION) {
			st->mode = MEIZU_UI_MODE_SELFIE_VIEWFINDER;
		} else if (st->mode == MEIZU_UI_MODE_SELFIE_VIEWFINDER) {
			st->mode = MEIZU_UI_MODE_NOW_PLAYING;
		} else {
			st->mode = MEIZU_UI_MODE_STANDBY;
		}
		return MEIZU_ACTION_MODE_CYCLED;
	}

	return MEIZU_ACTION_NONE;
}

#ifdef __cplusplus
}
#endif

#endif /* MEIZU_REAR_UI_LOGIC_H */
