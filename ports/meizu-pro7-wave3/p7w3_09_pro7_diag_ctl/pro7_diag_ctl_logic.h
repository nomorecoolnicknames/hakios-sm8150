/*
 * pro7_diag_ctl_logic.h
 *
 * Pure freestanding C11 diagnostics, telemetry parser, evaluator, formatter,
 * launchd calm-profile auditor, RUCA policy checker, and bounded hardware
 * test-signal generators for Meizu PRO 7 Standard (M1792L, MT6757CD / Helio P25,
 * 8x Cortex-A53 ARMv8.0-A, Mali-T880 MP2 0x0880, RM67162 240x536 Rear AMOLED)
 * running iOS 16.5 on HakiOS / XNU-8796.
 *
 * Compiles cleanly under:
 *   - Host C11: -std=c11 -Wall -Wextra -Werror -Wpedantic (-fsanitize=address,undefined)
 *   - iOS 16.5 arm64: xnu-clang -arch arm64 -mcpu=apple-a7 -mno-outline-atomics
 *
 * Zero libc / zero libm / zero heap allocations / zero floating-point UB.
 * ZERO secrets.
 */

#ifndef PRO7_DIAG_CTL_LOGIC_H
#define PRO7_DIAG_CTL_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Target Constants & Safety Ceilings
 * ============================================================================ */

#define PRO7_DIAG_VERSION              "1.0.0"
#define PRO7_DIAG_SCHEMA_VERSION       "p7w3_09.pro7_diag.v1"
#define PRO7_TARGET_BOARD              "pro7s"
#define PRO7_TARGET_MODEL              "Meizu PRO 7 Standard (M1792L)"
#define PRO7_TARGET_SOC                "MT6757CD (Helio P25, 8x Cortex-A53, ARMv8.0-A)"

#define PRO7_MALI_EXPECTED_PROD_ID     0x0880u
#define PRO7_MALI_EXPECTED_SHADER_MASK 0x03u /* MP2: 2 shader cores */

#define PRO7_RUCA_EXPECTED_SCOPED_MODE 2
#define PRO7_RUCA_ROOT_SHA256_PIN      "d26d2d0231b7c39f92cc738512ba54103519e4405d68b5bd703e9788ca8ecf31"

/* Rear 1.91" RM67162 AMOLED geometry & ioctl ABI (exact match to meizu_rear_ui_logic.h) */
#ifndef MEIZU_REAR_WIDTH
#define MEIZU_REAR_WIDTH               240u
#endif
#ifndef MEIZU_REAR_HEIGHT
#define MEIZU_REAR_HEIGHT              536u
#endif
#ifndef MEIZU_REAR_PIXELS
#define MEIZU_REAR_PIXELS              (MEIZU_REAR_WIDTH * MEIZU_REAR_HEIGHT)
#endif
#ifndef MEIZU_REAR_RGB565_BYTES
#define MEIZU_REAR_RGB565_BYTES        (MEIZU_REAR_PIXELS * 2u) /* 257,280 B */
#endif
#define PRO7_REAR_TEST_BAR_COUNT       8u
#define PRO7_REAR_TEST_BAR_WIDTH       (MEIZU_REAR_WIDTH / PRO7_REAR_TEST_BAR_COUNT) /* 30 px */

#ifndef MEIZU_REAR_IOC_MAGIC
#define MEIZU_REAR_IOC_MAGIC           0x52u
#define MEIZU_REAR_IOC_ENCODE(dir, nr, sz) \
	(((uint32_t)(dir) << 29) | (((uint32_t)(sz) & 0x1FFFu) << 16) | \
	 (MEIZU_REAR_IOC_MAGIC << 8) | (uint32_t)(nr))
#define MEIZU_REAR_IOC_DIR_NONE        1u
#define MEIZU_REAR_IOC_DIR_OUT         2u
#define MEIZU_REAR_IOC_DIR_IN          4u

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
} pro7_rear_info_t;

typedef struct {
	uint16_t dst_x;
	uint16_t dst_y;
	uint16_t width;
	uint16_t height;
	uint32_t stride_bytes;
	uint32_t rotation;
	uint64_t user_ptr;
} pro7_rear_blit_req_t;

#define MEIZU_REAR_IOC_INFO            MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_OUT, 1u, sizeof(pro7_rear_info_t))
#define MEIZU_REAR_IOC_BLIT_RGB565     MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN,  2u, sizeof(pro7_rear_blit_req_t))
#define MEIZU_REAR_IOC_SET_BRIGHTNESS  MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN,  4u, sizeof(uint32_t))
#define MEIZU_REAR_IOC_SET_POWER       MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN,  5u, sizeof(uint32_t))
#endif /* MEIZU_REAR_IOC_MAGIC */

/* /dev/meizu-sensors ioctl ABI (exact match to mtk_pro7_sensors_logic.h) */
#ifndef MEIZU_SENSOR_IOC_GET_CAPS
typedef struct {
	uint32_t version;
	uint32_t caps_mask;
	uint32_t seq;
	uint32_t orientation;
	uint32_t flip_state;
	uint32_t last_flip_event;
	uint64_t timestamp_ns;
	int32_t  accel_mm_s2[3];
	int32_t  accel_um_s2[3];
	int32_t  gyro_mrad_s[3];
	int32_t  mag_ut[3];
	int32_t  mag_nut[3];
	int32_t  lux_milli;
	int32_t  prox_near;
	uint32_t prox_raw;
	uint32_t hall_closed;
	int32_t  temp_mdegc;
	uint32_t rear_should_wake;
	uint32_t front_should_dim;
} pro7_sensors_snapshot_t;

typedef struct {
	uint32_t version;
	uint32_t caps_mask;
	uint32_t imu_kind;
	uint32_t imu_chip_id;
	uint32_t als_chip_id;
	uint32_t prox_kind;
	uint32_t prox_chip_id;
	uint32_t mag_kind;
	uint32_t mag_chip_id;
	uint32_t i2c1_phys;
	uint32_t i2c2_phys;
	uint32_t hall_eint;
} pro7_sensors_caps_t;

#define PRO7_SENS_IOC_OUT              0x40000000UL
#define PRO7_SENS_IOC_ENCODE(dir, grp, num, len) \
	((unsigned long)((dir) | ((((unsigned long)(len)) & 0x1FFFUL) << 16) | \
	 (((unsigned long)(grp)) << 8) | ((unsigned long)(num))))

#define MEIZU_SENSOR_IOC_GET_CAPS      PRO7_SENS_IOC_ENCODE(PRO7_SENS_IOC_OUT, 'M', 1u, sizeof(pro7_sensors_caps_t))
#define MEIZU_SENSOR_IOC_GET_SNAPSHOT  PRO7_SENS_IOC_ENCODE(PRO7_SENS_IOC_OUT, 'M', 2u, sizeof(pro7_sensors_snapshot_t))
#endif /* MEIZU_SENSOR_IOC_GET_CAPS */

/* RedwoodMali IOKit Panfrost GET_PARAM ABI (exact match to mtk_mali_t880_logic.h) */
#define PRO7_MALI_IOCTL_GET_PARAM      0x44u
#define PRO7_MALI_PARAM_GPU_PROD_ID    0u
#define PRO7_MALI_PARAM_GPU_REVISION   1u
#define PRO7_MALI_PARAM_SHADER_PRESENT 2u

typedef struct {
	uint32_t param;
	uint32_t pad;
	uint64_t value;
} pro7_mali_get_param_t;

/* Safe bounded 440 Hz -18 dBFS audio test tone (48 kHz stereo S16_LE, 250 ms hard cap) */
#define PRO7_TONE_SAMPLE_RATE_HZ       48000u
#define PRO7_TONE_CHANNELS             2u
#define PRO7_TONE_FREQ_HZ              440u
#define PRO7_TONE_DURATION_MS          250u
#define PRO7_TONE_MAX_DURATION_MS      250u
#define PRO7_TONE_MAX_FRAMES           ((PRO7_TONE_SAMPLE_RATE_HZ * PRO7_TONE_MAX_DURATION_MS) / 1000u) /* 12000 */
#define PRO7_TONE_FADE_FRAMES          240u  /* 5 ms linear ramp-in / ramp-out */
#define PRO7_TONE_AMP_M18DBFS          4125  /* 32767 * 10^(-18/20) = 4125.1 */
#define PRO7_TONE_PEAK_HARD_CAP        4130  /* Hard ceiling: strictly <= -18.0 dBFS */

/* Safe bounded torch flash pulse (<= 300 ms hard cap!) */
#define PRO7_TORCH_PULSE_MAX_MS        300u
#define PRO7_TORCH_PULSE_DEFAULT_MS    200u
#define PRO7_TORCH_LEVEL_MAX_SAFE      250u  /* 25% of 1000 per-mille max */
#define PRO7_TORCH_LEVEL_DEFAULT       150u

/* Thermal evaluation thresholds (millidegrees Celsius) */
#define PRO7_THERM_WARN_MC             75000
#define PRO7_THERM_FAIL_MC             90000

/* VPROC11 safe envelope (mV) */
#define PRO7_VPROC_MIN_MV              600
#define PRO7_VPROC_MAX_MV              1250

/* ============================================================================
 * 2. Freestanding String & Bounded Buffer Helpers (Zero libc/heap)
 * ============================================================================ */

static inline size_t
pro7_strlen(const char *s)
{
	size_t n = 0u;
	if (s == NULL) {
		return 0u;
	}
	while (s[n] != '\0') {
		n++;
	}
	return n;
}

static inline void
pro7_memzero(void *ptr, size_t len)
{
	uint8_t *p = (uint8_t *)ptr;
	size_t i;
	if (p == NULL) {
		return;
	}
	for (i = 0u; i < len; i++) {
		p[i] = 0u;
	}
}

static inline void
pro7_strlcpy(char *dst, const char *src, size_t cap)
{
	size_t i = 0u;
	if (dst == NULL || cap == 0u) {
		return;
	}
	if (src == NULL) {
		dst[0] = '\0';
		return;
	}
	while (i + 1u < cap && src[i] != '\0') {
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
}

static inline bool
pro7_streq(const char *a, const char *b)
{
	size_t i = 0u;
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
pro7_strneq(const char *a, const char *b, size_t n)
{
	size_t i;
	if (a == NULL || b == NULL) {
		return false;
	}
	for (i = 0u; i < n; i++) {
		if (a[i] != b[i]) {
			return false;
		}
		if (a[i] == '\0') {
			return true;
		}
	}
	return true;
}

static inline bool
pro7_is_space(char c)
{
	return (c == ' ' || c == '\t' || c == '\r' || c == '\n');
}

static inline bool
pro7_parse_i64(const char *s, size_t len, int64_t *out)
{
	size_t i = 0u;
	bool neg = false;
	uint64_t acc = 0u;
	uint64_t base = 10u;
	bool any = false;

	if (s == NULL || out == NULL || len == 0u) {
		return false;
	}
	if (s[i] == '-') {
		neg = true;
		i++;
	} else if (s[i] == '+') {
		i++;
	}
	if (i + 1u < len && s[i] == '0' && (s[i + 1u] == 'x' || s[i + 1u] == 'X')) {
		base = 16u;
		i += 2u;
	}
	while (i < len) {
		char c = s[i];
		uint64_t digit;
		if (c >= '0' && c <= '9') {
			digit = (uint64_t)(c - '0');
		} else if (base == 16u && c >= 'a' && c <= 'f') {
			digit = (uint64_t)(c - 'a' + 10);
		} else if (base == 16u && c >= 'A' && c <= 'F') {
			digit = (uint64_t)(c - 'A' + 10);
		} else {
			break;
		}
		if (acc > (0x7FFFFFFFFFFFFFFFULL - digit) / base) {
			return false;
		}
		acc = acc * base + digit;
		any = true;
		i++;
	}
	if (!any) {
		return false;
	}
	*out = neg ? -(int64_t)acc : (int64_t)acc;
	return true;
}

static inline bool
pro7_parse_u64(const char *s, size_t len, uint64_t *out)
{
	size_t i = 0u;
	uint64_t acc = 0u;
	uint64_t base = 10u;
	bool any = false;

	if (s == NULL || out == NULL || len == 0u) {
		return false;
	}
	if (i + 1u < len && s[i] == '0' && (s[i + 1u] == 'x' || s[i + 1u] == 'X')) {
		base = 16u;
		i += 2u;
	}
	while (i < len) {
		char c = s[i];
		uint64_t digit;
		if (c >= '0' && c <= '9') {
			digit = (uint64_t)(c - '0');
		} else if (base == 16u && c >= 'a' && c <= 'f') {
			digit = (uint64_t)(c - 'a' + 10);
		} else if (base == 16u && c >= 'A' && c <= 'F') {
			digit = (uint64_t)(c - 'A' + 10);
		} else {
			break;
		}
		if (acc > (0xFFFFFFFFFFFFFFFFULL - digit) / base) {
			return false;
		}
		acc = acc * base + digit;
		any = true;
		i++;
	}
	if (!any) {
		return false;
	}
	*out = acc;
	return true;
}

/* Bounded string builder (always NUL-terminated when cap > 0, never overflows) */
typedef struct {
	char  *buf;
	size_t cap;
	size_t len;
	bool   truncated;
} pro7_strbuf_t;

static inline void
pro7_sb_init(pro7_strbuf_t *sb, char *buf, size_t cap)
{
	if (sb == NULL) {
		return;
	}
	sb->buf = buf;
	sb->cap = cap;
	sb->len = 0u;
	sb->truncated = false;
	if (buf != NULL && cap > 0u) {
		buf[0] = '\0';
	}
}

static inline void
pro7_sb_putc(pro7_strbuf_t *sb, char c)
{
	if (sb == NULL || sb->buf == NULL || sb->cap == 0u) {
		return;
	}
	if (sb->len + 1u < sb->cap) {
		sb->buf[sb->len++] = c;
		sb->buf[sb->len] = '\0';
	} else {
		sb->truncated = true;
	}
}

static inline void
pro7_sb_puts(pro7_strbuf_t *sb, const char *s)
{
	size_t i;
	if (sb == NULL || s == NULL) {
		return;
	}
	for (i = 0u; s[i] != '\0'; i++) {
		pro7_sb_putc(sb, s[i]);
	}
}

static inline void
pro7_sb_put_pad(pro7_strbuf_t *sb, const char *s, size_t width)
{
	size_t n = pro7_strlen(s);
	size_t i;
	if (s != NULL) {
		for (i = 0u; i < n && i < width; i++) {
			pro7_sb_putc(sb, s[i]);
		}
	}
	for (i = n; i < width; i++) {
		pro7_sb_putc(sb, ' ');
	}
}

static inline void
pro7_sb_put_u64(pro7_strbuf_t *sb, uint64_t v)
{
	char tmp[24];
	size_t n = 0u;
	if (v == 0u) {
		pro7_sb_putc(sb, '0');
		return;
	}
	while (v > 0u && n < sizeof(tmp)) {
		tmp[n++] = (char)('0' + (v % 10u));
		v /= 10u;
	}
	while (n > 0u) {
		pro7_sb_putc(sb, tmp[--n]);
	}
}

static inline void
pro7_sb_put_i64(pro7_strbuf_t *sb, int64_t v)
{
	uint64_t mag;
	if (v < 0) {
		pro7_sb_putc(sb, '-');
		mag = (uint64_t)(-(v + 1)) + 1u;
	} else {
		mag = (uint64_t)v;
	}
	pro7_sb_put_u64(sb, mag);
}

static inline void
pro7_sb_put_hex(pro7_strbuf_t *sb, uint64_t v, unsigned min_digits)
{
	static const char hex[] = "0123456789abcdef";
	char tmp[16];
	unsigned n = 0u;
	pro7_sb_puts(sb, "0x");
	if (v == 0u && min_digits == 0u) {
		pro7_sb_putc(sb, '0');
		return;
	}
	while ((v > 0u || n < min_digits) && n < 16u) {
		tmp[n++] = hex[v & 0xFu];
		v >>= 4;
	}
	while (n > 0u) {
		pro7_sb_putc(sb, tmp[--n]);
	}
}

/* RFC 8259 compliant JSON string emitter (quotes + full escaping) */
static inline void
pro7_sb_put_json_str(pro7_strbuf_t *sb, const char *s)
{
	static const char hex[] = "0123456789abcdef";
	size_t i;

	pro7_sb_putc(sb, '"');
	if (s != NULL) {
		for (i = 0u; s[i] != '\0'; i++) {
			unsigned char c = (unsigned char)s[i];
			switch (c) {
			case '"':  pro7_sb_puts(sb, "\\\""); break;
			case '\\': pro7_sb_puts(sb, "\\\\"); break;
			case '\b': pro7_sb_puts(sb, "\\b");  break;
			case '\f': pro7_sb_puts(sb, "\\f");  break;
			case '\n': pro7_sb_puts(sb, "\\n");  break;
			case '\r': pro7_sb_puts(sb, "\\r");  break;
			case '\t': pro7_sb_puts(sb, "\\t");  break;
			default:
				if (c < 0x20u) {
					pro7_sb_puts(sb, "\\u00");
					pro7_sb_putc(sb, hex[(c >> 4) & 0xFu]);
					pro7_sb_putc(sb, hex[c & 0xFu]);
				} else {
					pro7_sb_putc(sb, (char)c);
				}
				break;
			}
		}
	}
	pro7_sb_putc(sb, '"');
}

/* ============================================================================
 * 3. Key=Value & kern.bootargs Token Parser
 * ============================================================================ */

/* Find `key=val` in a whitespace-delimited string. Copies value (up to next
 * space/end) into `out` if non-NULL. Returns true if exact key token found.
 */
static inline bool
pro7_kv_find(const char *str, const char *key, char *out, size_t out_cap)
{
	size_t klen;
	size_t i = 0u;

	if (str == NULL || key == NULL) {
		return false;
	}
	klen = pro7_strlen(key);
	if (klen == 0u) {
		return false;
	}

	while (str[i] != '\0') {
		size_t tok_start;
		size_t tok_end;
		size_t tok_len;

		while (str[i] != '\0' && pro7_is_space(str[i])) {
			i++;
		}
		if (str[i] == '\0') {
			break;
		}
		tok_start = i;
		while (str[i] != '\0' && !pro7_is_space(str[i])) {
			i++;
		}
		tok_end = i;
		tok_len = tok_end - tok_start;

		if (tok_len > klen &&
		    pro7_strneq(&str[tok_start], key, klen) &&
		    str[tok_start + klen] == '=') {
			size_t vstart = tok_start + klen + 1u;
			size_t vlen = tok_end - vstart;
			if (out != NULL && out_cap > 0u) {
				size_t copy_n = (vlen + 1u < out_cap) ? vlen : (out_cap - 1u);
				size_t j;
				for (j = 0u; j < copy_n; j++) {
					out[j] = str[vstart + j];
				}
				out[copy_n] = '\0';
			}
			return true;
		}
	}
	return false;
}

static inline bool
pro7_kv_find_u32(const char *str, const char *key, uint32_t *out)
{
	char val[48];
	uint64_t u = 0u;
	if (!pro7_kv_find(str, key, val, sizeof(val))) {
		return false;
	}
	if (!pro7_parse_u64(val, pro7_strlen(val), &u) || u > 0xFFFFFFFFULL) {
		return false;
	}
	if (out != NULL) {
		*out = (uint32_t)u;
	}
	return true;
}

static inline bool
pro7_kv_find_i32(const char *str, const char *key, int32_t *out)
{
	char val[48];
	int64_t v = 0;
	if (!pro7_kv_find(str, key, val, sizeof(val))) {
		return false;
	}
	if (!pro7_parse_i64(val, pro7_strlen(val), &v) ||
	    v < -2147483648LL || v > 2147483647LL) {
		return false;
	}
	if (out != NULL) {
		*out = (int32_t)v;
	}
	return true;
}

/* Parsed kern.bootargs state */
typedef struct {
	bool     present;
	bool     has_vayu_ruca_scoped;
	int32_t  vayu_ruca_scoped;      /* MUST be 2 (strict RU banking/gov allowlist) */
	bool     ruca_scoped_valid;     /* has_vayu_ruca_scoped && vayu_ruca_scoped == 2 */

	uint32_t meizu_mtk;
	uint32_t meizu_fb;
	uint32_t meizu_fb_flip;
	uint32_t meizu_rear_amoled;
	uint32_t meizu_usb;
	uint32_t meizu_emmc;
	uint32_t meizu_emmc_ro;
	uint32_t meizu_touch;
	uint32_t meizu_keys;
	uint32_t meizu_batt;
	uint32_t meizu_audio;
	uint32_t meizu_hifi_dac;
	uint32_t meizu_mali;
	uint32_t meizu_mali_sync;
	uint32_t meizu_cam;
	uint32_t meizu_torch;
	uint32_t meizu_ccci;
	uint32_t meizu_connsys_bt;
	uint32_t meizu_connsys_wifi;
	uint32_t meizu_wifi;
	uint32_t meizu_cpufreq;
	uint32_t meizu_thermal;
	uint32_t meizu_sensors;
	uint32_t meizu_spi;
	uint32_t meizu_mback_cap;

	uint32_t osmesa_ext;
	uint32_t rwm_async;
	bool     has_rwm_async;
	uint32_t rwm_finish;
	bool     has_rwm_finish;
	uint32_t jetsam_mem_mb;
	uint32_t token_count;
} pro7_bootargs_parsed_t;

static inline void
pro7_parse_bootargs(const char *bootargs, pro7_bootargs_parsed_t *out)
{
	size_t i = 0u;
	int32_t s32 = 0;

	if (out == NULL) {
		return;
	}
	pro7_memzero(out, sizeof(*out));
	if (bootargs == NULL || bootargs[0] == '\0') {
		return;
	}
	out->present = true;

	while (bootargs[i] != '\0') {
		while (bootargs[i] != '\0' && pro7_is_space(bootargs[i])) {
			i++;
		}
		if (bootargs[i] == '\0') {
			break;
		}
		out->token_count++;
		while (bootargs[i] != '\0' && !pro7_is_space(bootargs[i])) {
			i++;
		}
	}

	if (pro7_kv_find_i32(bootargs, "vayu_ruca_scoped", &s32)) {
		out->has_vayu_ruca_scoped = true;
		out->vayu_ruca_scoped = s32;
		out->ruca_scoped_valid = (s32 == PRO7_RUCA_EXPECTED_SCOPED_MODE);
	}

	(void)pro7_kv_find_u32(bootargs, "meizu_mtk",          &out->meizu_mtk);
	(void)pro7_kv_find_u32(bootargs, "meizu_fb",           &out->meizu_fb);
	(void)pro7_kv_find_u32(bootargs, "meizu_fb_flip",      &out->meizu_fb_flip);
	(void)pro7_kv_find_u32(bootargs, "meizu_rear_amoled",  &out->meizu_rear_amoled);
	(void)pro7_kv_find_u32(bootargs, "meizu_usb",          &out->meizu_usb);
	(void)pro7_kv_find_u32(bootargs, "meizu_emmc",         &out->meizu_emmc);
	(void)pro7_kv_find_u32(bootargs, "meizu_emmc_ro",      &out->meizu_emmc_ro);
	(void)pro7_kv_find_u32(bootargs, "meizu_touch",        &out->meizu_touch);
	(void)pro7_kv_find_u32(bootargs, "meizu_keys",         &out->meizu_keys);
	(void)pro7_kv_find_u32(bootargs, "meizu_batt",         &out->meizu_batt);
	(void)pro7_kv_find_u32(bootargs, "meizu_audio",        &out->meizu_audio);
	(void)pro7_kv_find_u32(bootargs, "meizu_hifi_dac",     &out->meizu_hifi_dac);
	(void)pro7_kv_find_u32(bootargs, "meizu_mali",         &out->meizu_mali);
	(void)pro7_kv_find_u32(bootargs, "meizu_mali_sync",    &out->meizu_mali_sync);
	(void)pro7_kv_find_u32(bootargs, "meizu_cam",          &out->meizu_cam);
	(void)pro7_kv_find_u32(bootargs, "meizu_torch",        &out->meizu_torch);
	(void)pro7_kv_find_u32(bootargs, "meizu_ccci",         &out->meizu_ccci);
	(void)pro7_kv_find_u32(bootargs, "meizu_connsys_bt",   &out->meizu_connsys_bt);
	(void)pro7_kv_find_u32(bootargs, "meizu_connsys_wifi", &out->meizu_connsys_wifi);
	(void)pro7_kv_find_u32(bootargs, "meizu_wifi",         &out->meizu_wifi);
	(void)pro7_kv_find_u32(bootargs, "meizu_cpufreq",      &out->meizu_cpufreq);
	(void)pro7_kv_find_u32(bootargs, "meizu_thermal",      &out->meizu_thermal);
	(void)pro7_kv_find_u32(bootargs, "meizu_sensors",      &out->meizu_sensors);
	(void)pro7_kv_find_u32(bootargs, "meizu_spi",          &out->meizu_spi);
	(void)pro7_kv_find_u32(bootargs, "meizu_mback_cap",    &out->meizu_mback_cap);
	(void)pro7_kv_find_u32(bootargs, "osmesa_ext",         &out->osmesa_ext);
	if (pro7_kv_find_u32(bootargs, "rwm_async", &out->rwm_async)) {
		out->has_rwm_async = true;
	}
	if (pro7_kv_find_u32(bootargs, "rwm_finish", &out->rwm_finish)) {
		out->has_rwm_finish = true;
	}
	(void)pro7_kv_find_u32(bootargs, "jetsam_mem_mb",      &out->jetsam_mem_mb);
}

/* ============================================================================
 * 4. Parsed kern.meizu.* Sysctl Telemetry Structures
 * ============================================================================ */

/* Bitmask matching mtk_pro7_glue_shims.h */
#define PRO7_BIT_CORE          (1u << 0)
#define PRO7_BIT_FB            (1u << 1)
#define PRO7_BIT_REAR_AMOLED   (1u << 2)
#define PRO7_BIT_USB           (1u << 3)
#define PRO7_BIT_EMMC          (1u << 4)
#define PRO7_BIT_I2C           (1u << 5)
#define PRO7_BIT_TOUCH         (1u << 6)
#define PRO7_BIT_KEYS          (1u << 7)
#define PRO7_BIT_BATT          (1u << 8)
#define PRO7_BIT_AUDIO         (1u << 9)
#define PRO7_BIT_MALI          (1u << 10)
#define PRO7_BIT_CAMERA        (1u << 11)
#define PRO7_BIT_TORCH         (1u << 12)
#define PRO7_BIT_CCCI          (1u << 13)
#define PRO7_BIT_CONNSYS_BT    (1u << 14)
#define PRO7_BIT_CONNSYS_WF    (1u << 15)
#define PRO7_BIT_WIFI_GEN2     (1u << 16)
#define PRO7_BIT_CPUFREQ       (1u << 17)
#define PRO7_BIT_SENSORS       (1u << 18)
#define PRO7_BIT_SPI0          (1u << 19)
#define PRO7_BIT_MBACK_CAP     (1u << 20)

typedef struct {
	bool     valid;
	char     board[16];
	uint32_t active_mask;
	uint32_t core;
	uint32_t fb;
	uint32_t rear;
	uint32_t usb;
	uint32_t emmc;
	uint32_t i2c;
	uint32_t touch;
	uint32_t keys;
	uint32_t batt;
	uint32_t audio;
	uint32_t mali;
	uint32_t cam;
	uint32_t torch;
	uint32_t ccci;
	uint32_t bt;
	uint32_t wifi;
	uint32_t wifi_g2;
	uint32_t cpufreq;
	uint32_t sens;
	uint32_t spi;
	uint32_t mback;
} pro7_status_parsed_t;

static inline bool
pro7_parse_status_sysctl(const char *s, pro7_status_parsed_t *out)
{
	if (out == NULL) {
		return false;
	}
	pro7_memzero(out, sizeof(*out));
	if (s == NULL || s[0] == '\0') {
		return false;
	}
	if (!pro7_kv_find(s, "board", out->board, sizeof(out->board))) {
		return false;
	}
	(void)pro7_kv_find_u32(s, "mask",    &out->active_mask);
	(void)pro7_kv_find_u32(s, "core",    &out->core);
	(void)pro7_kv_find_u32(s, "fb",      &out->fb);
	(void)pro7_kv_find_u32(s, "rear",    &out->rear);
	(void)pro7_kv_find_u32(s, "usb",     &out->usb);
	(void)pro7_kv_find_u32(s, "emmc",    &out->emmc);
	(void)pro7_kv_find_u32(s, "i2c",     &out->i2c);
	(void)pro7_kv_find_u32(s, "touch",   &out->touch);
	(void)pro7_kv_find_u32(s, "keys",    &out->keys);
	(void)pro7_kv_find_u32(s, "batt",    &out->batt);
	(void)pro7_kv_find_u32(s, "audio",   &out->audio);
	(void)pro7_kv_find_u32(s, "mali",    &out->mali);
	(void)pro7_kv_find_u32(s, "cam",     &out->cam);
	(void)pro7_kv_find_u32(s, "torch",   &out->torch);
	(void)pro7_kv_find_u32(s, "ccci",    &out->ccci);
	(void)pro7_kv_find_u32(s, "bt",      &out->bt);
	(void)pro7_kv_find_u32(s, "wifi",    &out->wifi);
	(void)pro7_kv_find_u32(s, "wifi_g2", &out->wifi_g2);
	(void)pro7_kv_find_u32(s, "cpufreq", &out->cpufreq);
	(void)pro7_kv_find_u32(s, "sens",    &out->sens);
	(void)pro7_kv_find_u32(s, "spi",     &out->spi);
	(void)pro7_kv_find_u32(s, "mback",   &out->mback);
	out->valid = true;
	return true;
}

typedef struct {
	/* Raw sysctl strings (empty if unavailable) */
	bool    has_bootargs;
	char    bootargs[1024];

	bool    has_pro7_status;
	char    pro7_status[384];

	bool    has_clks_status;
	char    clks_status[256];

	bool    has_cpu_ll_mhz;
	int32_t cpu_ll_mhz;
	bool    has_cpu_l_mhz;
	int32_t cpu_l_mhz;
	bool    has_cci_mhz;
	int32_t cci_mhz;
	bool    has_mali_mhz;
	int32_t mali_mhz;

	bool    has_temp_mc;
	int32_t temp_mc;
	bool    has_gpu_temp_mc;
	int32_t gpu_temp_mc;
	bool    has_thermal_level;
	int32_t thermal_level;
	bool    has_vproc_mv;
	int32_t vproc_mv;

	bool     has_mali;
	uint32_t mali_stage;
	bool     has_mali_id;
	uint32_t mali_id;

	bool    has_emmc;
	char    emmc[256];

	bool    has_wifi;
	char    wifi[256];

	bool    has_sensors;
	char    sensors[256];

	bool    has_mback;
	char    mback[256];

	bool    has_audio_route;
	char    audio_route[256];

	bool    has_fb_stats;
	char    fb_stats[256];

	/* /dev device node presence */
	bool    dev_rear_fb;
	bool    dev_rear_touch;
	bool    dev_sensors;
	bool    dev_hakios_sensors;
	bool    dev_hakios_touch;
	bool    dev_hakios_audio;
	bool    dev_hakios_mic;
	bool    dev_hakios_camera;
	bool    dev_hakios_torch;
	bool    dev_emmc0;

	/* IOKit RedwoodMali live probe */
	bool     iokit_loaded;
	bool     redwood_mali_service;
	bool     redwood_mali_get_param_ok;
	uint64_t redwood_mali_gpu_id;
	uint64_t redwood_mali_gpu_rev;
	uint64_t redwood_mali_shader_mask;

	/* libOSMesa.8.dylib live dlopen/dlsym probe */
	bool    osmesa_loaded;
	bool    osmesa_has_rwa_finish;
	bool    osmesa_has_gl_get_string;

	/* RUCA on-disk & inject.conf verification */
	bool    ruca_dylib_exists;
	bool    ruca_inject_conf_scoped;
	bool    ruca_global_truststore_clean;

	/* Core process presence */
	bool    proc_scan_ok;
	bool    proc_springboard;
	bool    proc_backboardd;
	bool    proc_mediaserverd;
	bool    proc_mediaremoted;
	bool    proc_sweetd;
	bool    proc_meizu_rear_iosd;
	uint32_t launchd_running_hogs;
	char    launchd_first_hog[64];
} pro7_diag_raw_t;

/* ============================================================================
 * 5. 25 PRO 7 Subsystems & Verdict Evaluation Engine
 * ============================================================================ */

typedef enum {
	PRO7_VERDICT_PASS    = 0,
	PRO7_VERDICT_OPT_OFF = 1,
	PRO7_VERDICT_WARN    = 2,
	PRO7_VERDICT_FAIL    = 3
} pro7_verdict_t;

static inline const char *
pro7_verdict_str(pro7_verdict_t v)
{
	switch (v) {
	case PRO7_VERDICT_PASS:    return "PASS";
	case PRO7_VERDICT_OPT_OFF: return "OPT-OFF";
	case PRO7_VERDICT_WARN:    return "WARN";
	case PRO7_VERDICT_FAIL:    return "FAIL";
	default:                   return "FAIL";
	}
}

typedef enum {
	PRO7_SUB_CORE = 0,
	PRO7_SUB_CLKS_PINS,
	PRO7_SUB_FB_PRIMARY,
	PRO7_SUB_REAR_AMOLED,
	PRO7_SUB_USB,
	PRO7_SUB_EMMC,
	PRO7_SUB_I2C,
	PRO7_SUB_TOUCH,
	PRO7_SUB_KEYS,
	PRO7_SUB_BATTERY,
	PRO7_SUB_AUDIO,
	PRO7_SUB_MALI_GPU,
	PRO7_SUB_MESA_OSMESA,
	PRO7_SUB_CAMERA,
	PRO7_SUB_TORCH,
	PRO7_SUB_MODEM_CCCI,
	PRO7_SUB_CONNSYS_BT,
	PRO7_SUB_WIFI_MT6625L,
	PRO7_SUB_CPUFREQ_DVFS,
	PRO7_SUB_THERMAL,
	PRO7_SUB_SENSORS,
	PRO7_SUB_SPI0,
	PRO7_SUB_MBACK_CAP,
	PRO7_SUB_RUCA_POLICY,
	PRO7_SUB_IOS_DAEMONS,
	PRO7_SUB_COUNT
} pro7_subsys_id_t;

typedef struct {
	pro7_subsys_id_t id;
	const char      *key;
	const char      *label;
	pro7_verdict_t   verdict;
	char             detail[160];
} pro7_subsys_result_t;

typedef struct {
	pro7_bootargs_parsed_t bootargs;
	pro7_status_parsed_t   status;
	pro7_subsys_result_t   items[PRO7_SUB_COUNT];
	uint32_t               count_pass;
	uint32_t               count_opt_off;
	uint32_t               count_warn;
	uint32_t               count_fail;
	pro7_verdict_t         overall;
} pro7_diag_report_t;

static inline bool
pro7_mali_id_is_t880(uint64_t raw_id)
{
	return (raw_id == (uint64_t)PRO7_MALI_EXPECTED_PROD_ID) ||
	       (((raw_id >> 16) & 0xFFFFULL) == (uint64_t)PRO7_MALI_EXPECTED_PROD_ID);
}

static inline void
pro7_set_item(pro7_diag_report_t *rep, pro7_subsys_id_t id,
              const char *key, const char *label,
              pro7_verdict_t verdict, const char *detail)
{
	pro7_subsys_result_t *it = &rep->items[id];
	it->id = id;
	it->key = key;
	it->label = label;
	it->verdict = verdict;
	pro7_strlcpy(it->detail, detail != NULL ? detail : "", sizeof(it->detail));
}

static inline void
pro7_evaluate_all(const pro7_diag_raw_t *raw, pro7_diag_report_t *rep)
{
	char d[160];
	pro7_strbuf_t sb;
	size_t i;

	if (raw == NULL || rep == NULL) {
		return;
	}
	pro7_memzero(rep, sizeof(*rep));

	if (raw->has_bootargs) {
		pro7_parse_bootargs(raw->bootargs, &rep->bootargs);
	}
	if (raw->has_pro7_status) {
		(void)pro7_parse_status_sysctl(raw->pro7_status, &rep->status);
	}

	/* 1. Core (MT6757CD / SYSIRQ / WDT) */
	if (rep->status.valid && rep->status.core != 0u) {
		pro7_sb_init(&sb, d, sizeof(d));
		pro7_sb_puts(&sb, "board=");
		pro7_sb_puts(&sb, rep->status.board);
		pro7_sb_puts(&sb, " mask=");
		pro7_sb_put_hex(&sb, rep->status.active_mask, 6u);
		pro7_set_item(rep, PRO7_SUB_CORE, "core", "MT6757CD Core/SYSIRQ/WDT",
		              PRO7_VERDICT_PASS, d);
	} else if (rep->bootargs.meizu_mtk == 0u && !rep->status.valid) {
		pro7_set_item(rep, PRO7_SUB_CORE, "core", "MT6757CD Core/SYSIRQ/WDT",
		              PRO7_VERDICT_OPT_OFF, "meizu_mtk=0 (pro7_status absent)");
	} else if (rep->bootargs.meizu_mtk != 0u && (!rep->status.valid || rep->status.core == 0u)) {
		pro7_set_item(rep, PRO7_SUB_CORE, "core", "MT6757CD Core/SYSIRQ/WDT",
		              PRO7_VERDICT_FAIL, "meizu_mtk enabled in bootargs but core bit=0");
	} else {
		pro7_set_item(rep, PRO7_SUB_CORE, "core", "MT6757CD Core/SYSIRQ/WDT",
		              PRO7_VERDICT_OPT_OFF, "board=off (meizu_mtk=0)");
	}

	/* 2. Clocks & Pinmux (kern.meizu.clks_status) */
	if (raw->has_clks_status && raw->clks_status[0] != '\0') {
		uint32_t err_cnt = 0u;
		uint32_t ready = 1u;
		(void)pro7_kv_find_u32(raw->clks_status, "err", &err_cnt);
		(void)pro7_kv_find_u32(raw->clks_status, "ready", &ready);
		if (err_cnt > 0u) {
			pro7_set_item(rep, PRO7_SUB_CLKS_PINS, "clks_pins", "Clocks & Pinmux",
			              PRO7_VERDICT_FAIL, raw->clks_status);
		} else if (ready == 0u) {
			pro7_set_item(rep, PRO7_SUB_CLKS_PINS, "clks_pins", "Clocks & Pinmux",
			              PRO7_VERDICT_WARN, raw->clks_status);
		} else {
			pro7_set_item(rep, PRO7_SUB_CLKS_PINS, "clks_pins", "Clocks & Pinmux",
			              PRO7_VERDICT_PASS, raw->clks_status);
		}
	} else if (rep->status.valid && rep->status.core != 0u) {
		pro7_set_item(rep, PRO7_SUB_CLKS_PINS, "clks_pins", "Clocks & Pinmux",
		              PRO7_VERDICT_OPT_OFF, "kern.meizu.clks_status not exported");
	} else {
		pro7_set_item(rep, PRO7_SUB_CLKS_PINS, "clks_pins", "Clocks & Pinmux",
		              PRO7_VERDICT_OPT_OFF, "clock telemetry inactive");
	}

	/* 3. Primary 1080x1920 AMOLED (meizu_fb + fb_stats) */
	if (rep->status.fb != 0u || (raw->has_fb_stats && raw->fb_stats[0] != '\0')) {
		uint32_t fb_err = 0u;
		if (raw->has_fb_stats) {
			(void)pro7_kv_find_u32(raw->fb_stats, "err", &fb_err);
		}
		if (fb_err > 0u) {
			pro7_set_item(rep, PRO7_SUB_FB_PRIMARY, "fb_primary", "Primary 1080x1920 AMOLED",
			              PRO7_VERDICT_FAIL, raw->fb_stats);
		} else if (raw->has_fb_stats && raw->fb_stats[0] != '\0') {
			pro7_set_item(rep, PRO7_SUB_FB_PRIMARY, "fb_primary", "Primary 1080x1920 AMOLED",
			              PRO7_VERDICT_PASS, raw->fb_stats);
		} else {
			pro7_set_item(rep, PRO7_SUB_FB_PRIMARY, "fb_primary", "Primary 1080x1920 AMOLED",
			              PRO7_VERDICT_PASS, "DSI0 OVL0 active (fb=1)");
		}
	} else if (rep->bootargs.meizu_fb != 0u) {
		pro7_set_item(rep, PRO7_SUB_FB_PRIMARY, "fb_primary", "Primary 1080x1920 AMOLED",
		              PRO7_VERDICT_WARN, "meizu_fb=1 requested but fb=0 in pro7_status");
	} else {
		pro7_set_item(rep, PRO7_SUB_FB_PRIMARY, "fb_primary", "Primary 1080x1920 AMOLED",
		              PRO7_VERDICT_OPT_OFF, "meizu_fb=0");
	}

	/* 4. Rear 1.91" RM67162 240x536 AMOLED */
	if (rep->status.rear != 0u || raw->dev_rear_fb) {
		if (!raw->dev_rear_fb) {
			pro7_set_item(rep, PRO7_SUB_REAR_AMOLED, "rear_amoled", "Rear 1.91\" RM67162 AMOLED",
			              PRO7_VERDICT_FAIL, "rear=1 but /dev/meizu-rear-fb missing");
		} else if (raw->proc_scan_ok && !raw->proc_meizu_rear_iosd) {
			pro7_set_item(rep, PRO7_SUB_REAR_AMOLED, "rear_amoled", "Rear 1.91\" RM67162 AMOLED",
			              PRO7_VERDICT_WARN, "/dev/meizu-rear-fb present, meizu_rear_iosd not running");
		} else {
			pro7_set_item(rep, PRO7_SUB_REAR_AMOLED, "rear_amoled", "Rear 1.91\" RM67162 AMOLED",
			              PRO7_VERDICT_PASS, "/dev/meizu-rear-fb + meizu_rear_iosd online (240x536)");
		}
	} else if (rep->bootargs.meizu_rear_amoled != 0u) {
		pro7_set_item(rep, PRO7_SUB_REAR_AMOLED, "rear_amoled", "Rear 1.91\" RM67162 AMOLED",
		              PRO7_VERDICT_FAIL, "meizu_rear_amoled=1 requested but /dev/meizu-rear-fb absent");
	} else {
		pro7_set_item(rep, PRO7_SUB_REAR_AMOLED, "rear_amoled", "Rear 1.91\" RM67162 AMOLED",
		              PRO7_VERDICT_OPT_OFF, "meizu_rear_amoled=0");
	}

	/* 5. USB MTU3/MUSB Gadget */
	if (rep->status.usb != 0u) {
		if (raw->proc_scan_ok && !raw->proc_sweetd) {
			pro7_set_item(rep, PRO7_SUB_USB, "usb", "USB MTU3/MUSB Gadget",
			              PRO7_VERDICT_WARN, "usb=1 active, sweetd not detected");
		} else {
			pro7_set_item(rep, PRO7_SUB_USB, "usb", "USB MTU3/MUSB Gadget",
			              PRO7_VERDICT_PASS, "usb=1 active (10.11.0.2 sweetd online)");
		}
	} else if (rep->bootargs.meizu_usb != 0u) {
		pro7_set_item(rep, PRO7_SUB_USB, "usb", "USB MTU3/MUSB Gadget",
		              PRO7_VERDICT_FAIL, "meizu_usb requested but usb=0");
	} else {
		pro7_set_item(rep, PRO7_SUB_USB, "usb", "USB MTU3/MUSB Gadget",
		              PRO7_VERDICT_OPT_OFF, "meizu_usb=0");
	}

	/* 6. eMMC MSDC0 */
	if (rep->status.emmc != 0u || (raw->has_emmc && raw->emmc[0] != '\0')) {
		uint32_t err_cnt = 0u;
		if (raw->has_emmc) {
			(void)pro7_kv_find_u32(raw->emmc, "err", &err_cnt);
		}
		if (err_cnt > 0u) {
			pro7_set_item(rep, PRO7_SUB_EMMC, "emmc", "MSDC0 eMMC Storage",
			              PRO7_VERDICT_FAIL, raw->emmc);
		} else if (raw->has_emmc && raw->emmc[0] != '\0') {
			pro7_set_item(rep, PRO7_SUB_EMMC, "emmc", "MSDC0 eMMC Storage",
			              PRO7_VERDICT_PASS, raw->emmc);
		} else {
			pro7_set_item(rep, PRO7_SUB_EMMC, "emmc", "MSDC0 eMMC Storage",
			              PRO7_VERDICT_PASS, raw->dev_emmc0 ? "emmc=1 (/dev/emmc0)" : "emmc=1");
		}
	} else if (rep->bootargs.meizu_emmc != 0u) {
		pro7_set_item(rep, PRO7_SUB_EMMC, "emmc", "MSDC0 eMMC Storage",
		              PRO7_VERDICT_FAIL, "meizu_emmc requested but emmc=0");
	} else {
		pro7_set_item(rep, PRO7_SUB_EMMC, "emmc", "MSDC0 eMMC Storage",
		              PRO7_VERDICT_OPT_OFF, "meizu_emmc=0 (RAM root)");
	}

	/* 7. I2C Controllers (0..5) */
	if (rep->status.i2c != 0u) {
		pro7_set_item(rep, PRO7_SUB_I2C, "i2c", "MT65xx I2C Buses 0..5",
		              PRO7_VERDICT_PASS, "i2c=1 (I2C1 0x11014000 / I2C2 0x11015000)");
	} else {
		pro7_set_item(rep, PRO7_SUB_I2C, "i2c", "MT65xx I2C Buses 0..5",
		              PRO7_VERDICT_OPT_OFF, "i2c=0 (no I2C clients opted in)");
	}

	/* 8. Touch (Front + Rear FocalTech) */
	if (rep->status.touch != 0u || raw->dev_hakios_touch) {
		if (raw->dev_hakios_touch && raw->dev_rear_touch) {
			pro7_set_item(rep, PRO7_SUB_TOUCH, "touch", "Front+Rear FocalTech Touch",
			              PRO7_VERDICT_PASS, "/dev/hakios-touch + /dev/meizu-rear-touch");
		} else if (raw->dev_hakios_touch) {
			pro7_set_item(rep, PRO7_SUB_TOUCH, "touch", "Front+Rear FocalTech Touch",
			              PRO7_VERDICT_PASS, "/dev/hakios-touch active");
		} else {
			pro7_set_item(rep, PRO7_SUB_TOUCH, "touch", "Front+Rear FocalTech Touch",
			              PRO7_VERDICT_WARN, "touch=1 but /dev/hakios-touch missing");
		}
	} else if (rep->bootargs.meizu_touch != 0u) {
		pro7_set_item(rep, PRO7_SUB_TOUCH, "touch", "Front+Rear FocalTech Touch",
		              PRO7_VERDICT_FAIL, "meizu_touch=1 requested but touch=0");
	} else {
		pro7_set_item(rep, PRO7_SUB_TOUCH, "touch", "Front+Rear FocalTech Touch",
		              PRO7_VERDICT_OPT_OFF, "meizu_touch=0");
	}

	/* 9. Keys (PMIC Power / Volume / Home) */
	if (rep->status.keys != 0u) {
		pro7_set_item(rep, PRO7_SUB_KEYS, "keys", "PMIC Power/Vol/Home Keys",
		              PRO7_VERDICT_PASS, "keys=1 active");
	} else if (rep->bootargs.meizu_keys != 0u) {
		pro7_set_item(rep, PRO7_SUB_KEYS, "keys", "PMIC Power/Vol/Home Keys",
		              PRO7_VERDICT_FAIL, "meizu_keys=1 requested but keys=0");
	} else {
		pro7_set_item(rep, PRO7_SUB_KEYS, "keys", "PMIC Power/Vol/Home Keys",
		              PRO7_VERDICT_OPT_OFF, "meizu_keys=0");
	}

	/* 10. Battery & PWRAP (MT6355 + BQ27532) */
	if (rep->status.batt != 0u) {
		pro7_set_item(rep, PRO7_SUB_BATTERY, "battery", "PWRAP MT6355 + BQ27532",
		              PRO7_VERDICT_PASS, "batt=1 telemetry active");
	} else if (rep->bootargs.meizu_batt != 0u) {
		pro7_set_item(rep, PRO7_SUB_BATTERY, "battery", "PWRAP MT6355 + BQ27532",
		              PRO7_VERDICT_FAIL, "meizu_batt=1 requested but batt=0");
	} else {
		pro7_set_item(rep, PRO7_SUB_BATTERY, "battery", "PWRAP MT6355 + BQ27532",
		              PRO7_VERDICT_OPT_OFF, "meizu_batt=0");
	}

	/* 11. Audio (MTK AFE + CS43130 Hi-Fi DAC) */
	if (rep->status.audio != 0u || raw->dev_hakios_audio ||
	    (raw->has_audio_route && raw->audio_route[0] != '\0')) {
		uint32_t aerr = 0u;
		if (raw->has_audio_route) {
			(void)pro7_kv_find_u32(raw->audio_route, "err", &aerr);
		}
		if (aerr > 0u) {
			pro7_set_item(rep, PRO7_SUB_AUDIO, "audio", "MTK AFE + CS43130 DAC",
			              PRO7_VERDICT_FAIL, raw->audio_route);
		} else if (!raw->dev_hakios_audio) {
			pro7_set_item(rep, PRO7_SUB_AUDIO, "audio", "MTK AFE + CS43130 DAC",
			              PRO7_VERDICT_WARN, "audio=1 but /dev/hakios-audio absent");
		} else if (raw->has_audio_route && raw->audio_route[0] != '\0') {
			pro7_set_item(rep, PRO7_SUB_AUDIO, "audio", "MTK AFE + CS43130 DAC",
			              PRO7_VERDICT_PASS, raw->audio_route);
		} else {
			pro7_set_item(rep, PRO7_SUB_AUDIO, "audio", "MTK AFE + CS43130 DAC",
			              PRO7_VERDICT_PASS,
			              raw->dev_hakios_mic ? "/dev/hakios-audio + /dev/hakios-mic" : "/dev/hakios-audio");
		}
	} else if (rep->bootargs.meizu_audio != 0u) {
		pro7_set_item(rep, PRO7_SUB_AUDIO, "audio", "MTK AFE + CS43130 DAC",
		              PRO7_VERDICT_FAIL, "meizu_audio requested but audio=0");
	} else {
		pro7_set_item(rep, PRO7_SUB_AUDIO, "audio", "MTK AFE + CS43130 DAC",
		              PRO7_VERDICT_OPT_OFF, "meizu_audio=0");
	}

	/* 12. Mali-T880 MP2 GPU (Midgard v5 0x0880 + RedwoodMali IOKit) */
	if (rep->status.mali != 0u || (raw->has_mali && raw->mali_stage > 0u) || raw->redwood_mali_service) {
		uint64_t effective_id = raw->redwood_mali_get_param_ok ? raw->redwood_mali_gpu_id :
		                        (raw->has_mali_id ? (uint64_t)raw->mali_id : 0ULL);
		pro7_sb_init(&sb, d, sizeof(d));
		pro7_sb_puts(&sb, "stage=");
		pro7_sb_put_u64(&sb, raw->mali_stage);
		pro7_sb_puts(&sb, " id=");
		pro7_sb_put_hex(&sb, effective_id, 4u);
		if (raw->has_mali_mhz && raw->mali_mhz > 0) {
			pro7_sb_puts(&sb, " clk=");
			pro7_sb_put_i64(&sb, raw->mali_mhz);
			pro7_sb_puts(&sb, "MHz");
		}
		if (raw->redwood_mali_get_param_ok) {
			pro7_sb_puts(&sb, " IOKit=OK");
		} else if (raw->redwood_mali_service) {
			pro7_sb_puts(&sb, " IOKit=OPEN_ERR");
		}
		if (effective_id != 0ULL && !pro7_mali_id_is_t880(effective_id)) {
			pro7_set_item(rep, PRO7_SUB_MALI_GPU, "mali_gpu", "Mali-T880 MP2 (0x0880)",
			              PRO7_VERDICT_FAIL, d);
		} else if (effective_id == 0ULL) {
			pro7_set_item(rep, PRO7_SUB_MALI_GPU, "mali_gpu", "Mali-T880 MP2 (0x0880)",
			              PRO7_VERDICT_WARN, d);
		} else if (rep->bootargs.has_rwm_async && rep->bootargs.rwm_async != 0u) {
			pro7_sb_puts(&sb, " WARN:rwm_async!=0");
			pro7_set_item(rep, PRO7_SUB_MALI_GPU, "mali_gpu", "Mali-T880 MP2 (0x0880)",
			              PRO7_VERDICT_WARN, d);
		} else {
			pro7_set_item(rep, PRO7_SUB_MALI_GPU, "mali_gpu", "Mali-T880 MP2 (0x0880)",
			              PRO7_VERDICT_PASS, d);
		}
	} else if (rep->bootargs.meizu_mali != 0u) {
		pro7_set_item(rep, PRO7_SUB_MALI_GPU, "mali_gpu", "Mali-T880 MP2 (0x0880)",
		              PRO7_VERDICT_FAIL, "meizu_mali requested but RedwoodMali/sysctl offline");
	} else {
		pro7_set_item(rep, PRO7_SUB_MALI_GPU, "mali_gpu", "Mali-T880 MP2 (0x0880)",
		              PRO7_VERDICT_OPT_OFF, "meizu_mali=0");
	}

	/* 13. Mesa Panfrost / libOSMesa.8.dylib */
	if (raw->osmesa_loaded) {
		if (raw->osmesa_has_rwa_finish && raw->osmesa_has_gl_get_string) {
			pro7_set_item(rep, PRO7_SUB_MESA_OSMESA, "mesa_osmesa", "Mesa libOSMesa.8.dylib",
			              PRO7_VERDICT_PASS, "dlopen OK (rwa_finish + glGetString resolved)");
		} else {
			pro7_set_item(rep, PRO7_SUB_MESA_OSMESA, "mesa_osmesa", "Mesa libOSMesa.8.dylib",
			              PRO7_VERDICT_FAIL, "libOSMesa loaded but missing rwa_finish/glGetString");
		}
	} else if (rep->bootargs.osmesa_ext != 0u) {
		pro7_set_item(rep, PRO7_SUB_MESA_OSMESA, "mesa_osmesa", "Mesa libOSMesa.8.dylib",
		              PRO7_VERDICT_FAIL, "osmesa_ext=1 but /redwood/lib/libOSMesa.8.dylib load failed");
	} else {
		pro7_set_item(rep, PRO7_SUB_MESA_OSMESA, "mesa_osmesa", "Mesa libOSMesa.8.dylib",
		              PRO7_VERDICT_OPT_OFF, "osmesa_ext=0 / library not staged");
	}

	/* 14. Camera SENINF / IMX386 */
	if (rep->status.cam != 0u || raw->dev_hakios_camera) {
		pro7_set_item(rep, PRO7_SUB_CAMERA, "camera", "SENINF/IMX386 Dual Camera",
		              raw->dev_hakios_camera ? PRO7_VERDICT_PASS : PRO7_VERDICT_WARN,
		              raw->dev_hakios_camera ? "/dev/hakios-camera active" : "cam=1, /dev/hakios-camera missing");
	} else if (rep->bootargs.meizu_cam != 0u) {
		pro7_set_item(rep, PRO7_SUB_CAMERA, "camera", "SENINF/IMX386 Dual Camera",
		              PRO7_VERDICT_FAIL, "meizu_cam requested but cam=0");
	} else {
		pro7_set_item(rep, PRO7_SUB_CAMERA, "camera", "SENINF/IMX386 Dual Camera",
		              PRO7_VERDICT_OPT_OFF, "meizu_cam=0");
	}

	/* 15. Torch RT5081 Flash LED */
	if (rep->status.torch != 0u || raw->dev_hakios_torch) {
		pro7_set_item(rep, PRO7_SUB_TORCH, "torch", "RT5081 Flash LED Torch",
		              raw->dev_hakios_torch ? PRO7_VERDICT_PASS : PRO7_VERDICT_WARN,
		              raw->dev_hakios_torch ? "/dev/hakios-torch ready (<=300ms diag cap)" :
		                                      "torch=1, /dev/hakios-torch missing");
	} else if (rep->bootargs.meizu_torch != 0u) {
		pro7_set_item(rep, PRO7_SUB_TORCH, "torch", "RT5081 Flash LED Torch",
		              PRO7_VERDICT_FAIL, "meizu_torch=1 requested but /dev/hakios-torch absent");
	} else {
		pro7_set_item(rep, PRO7_SUB_TORCH, "torch", "RT5081 Flash LED Torch",
		              PRO7_VERDICT_OPT_OFF, "meizu_torch=0");
	}

	/* 16. Modem ECCCI/CLDMA */
	if (rep->status.ccci != 0u) {
		pro7_set_item(rep, PRO7_SUB_MODEM_CCCI, "modem_ccci", "ECCCI/CLDMA Modem",
		              PRO7_VERDICT_PASS, "ccci=1 active");
	} else if (rep->bootargs.meizu_ccci != 0u) {
		pro7_set_item(rep, PRO7_SUB_MODEM_CCCI, "modem_ccci", "ECCCI/CLDMA Modem",
		              PRO7_VERDICT_FAIL, "meizu_ccci requested but ccci=0");
	} else {
		pro7_set_item(rep, PRO7_SUB_MODEM_CCCI, "modem_ccci", "ECCCI/CLDMA Modem",
		              PRO7_VERDICT_OPT_OFF, "meizu_ccci=0");
	}

	/* 17. CONNSYS Bluetooth */
	if (rep->status.bt != 0u) {
		pro7_set_item(rep, PRO7_SUB_CONNSYS_BT, "connsys_bt", "CONNSYS BTIF Bluetooth",
		              PRO7_VERDICT_PASS, "bt=1 active");
	} else if (rep->bootargs.meizu_connsys_bt != 0u) {
		pro7_set_item(rep, PRO7_SUB_CONNSYS_BT, "connsys_bt", "CONNSYS BTIF Bluetooth",
		              PRO7_VERDICT_FAIL, "meizu_connsys_bt requested but bt=0");
	} else {
		pro7_set_item(rep, PRO7_SUB_CONNSYS_BT, "connsys_bt", "CONNSYS BTIF Bluetooth",
		              PRO7_VERDICT_OPT_OFF, "meizu_connsys_bt=0");
	}

	/* 18. Wi-Fi MT6625L (CONSYS_6757 wlan/gen2) */
	if (rep->status.wifi_g2 != 0u || rep->status.wifi != 0u ||
	    (raw->has_wifi && raw->wifi[0] != '\0')) {
		uint32_t wf_en = 0u;
		uint32_t wf_fw = 0u;
		int32_t  wf_st = 0;
		bool has_en = raw->has_wifi && pro7_kv_find_u32(raw->wifi, "enabled", &wf_en);
		(void)pro7_kv_find_u32(raw->wifi, "fw_up", &wf_fw);
		(void)pro7_kv_find_i32(raw->wifi, "status", &wf_st);

		if (has_en && wf_en == 0u && rep->status.wifi == 0u && rep->status.wifi_g2 == 0u) {
			pro7_set_item(rep, PRO7_SUB_WIFI_MT6625L, "wifi_mt6625l", "MT6625L Wi-Fi (wlan/gen2)",
			              PRO7_VERDICT_OPT_OFF, "enabled=0 (meizu_wifi=0)");
		} else if (wf_st < 0) {
			pro7_set_item(rep, PRO7_SUB_WIFI_MT6625L, "wifi_mt6625l", "MT6625L Wi-Fi (wlan/gen2)",
			              PRO7_VERDICT_FAIL, raw->wifi);
		} else if (has_en && wf_en != 0u && wf_fw == 0u) {
			pro7_set_item(rep, PRO7_SUB_WIFI_MT6625L, "wifi_mt6625l", "MT6625L Wi-Fi (wlan/gen2)",
			              PRO7_VERDICT_WARN, raw->wifi);
		} else {
			pro7_set_item(rep, PRO7_SUB_WIFI_MT6625L, "wifi_mt6625l", "MT6625L Wi-Fi (wlan/gen2)",
			              PRO7_VERDICT_PASS,
			              (raw->has_wifi && raw->wifi[0] != '\0') ? raw->wifi : "connsys wifi=1");
		}
	} else if (rep->bootargs.meizu_wifi != 0u || rep->bootargs.meizu_connsys_wifi != 0u) {
		pro7_set_item(rep, PRO7_SUB_WIFI_MT6625L, "wifi_mt6625l", "MT6625L Wi-Fi (wlan/gen2)",
		              PRO7_VERDICT_FAIL, "wifi bootarg set but telemetry absent");
	} else {
		pro7_set_item(rep, PRO7_SUB_WIFI_MT6625L, "wifi_mt6625l", "MT6625L Wi-Fi (wlan/gen2)",
		              PRO7_VERDICT_OPT_OFF, "meizu_wifi=0");
	}

	/* 19. CPUFreq & MT6355 VPROC11 DVFS */
	if (rep->status.cpufreq != 0u || raw->has_cpu_ll_mhz || raw->has_cpu_l_mhz) {
		pro7_verdict_t v = PRO7_VERDICT_PASS;
		pro7_sb_init(&sb, d, sizeof(d));
		pro7_sb_puts(&sb, "LL=");
		pro7_sb_put_i64(&sb, raw->cpu_ll_mhz);
		pro7_sb_puts(&sb, "MHz L=");
		pro7_sb_put_i64(&sb, raw->cpu_l_mhz);
		pro7_sb_puts(&sb, "MHz CCI=");
		pro7_sb_put_i64(&sb, raw->cci_mhz);
		pro7_sb_puts(&sb, "MHz Vproc=");
		pro7_sb_put_i64(&sb, raw->vproc_mv);
		pro7_sb_puts(&sb, "mV");
		if (raw->has_vproc_mv && raw->vproc_mv > 0 &&
		    (raw->vproc_mv < PRO7_VPROC_MIN_MV || raw->vproc_mv > PRO7_VPROC_MAX_MV)) {
			v = PRO7_VERDICT_FAIL;
		} else if ((raw->has_cpu_ll_mhz && raw->cpu_ll_mhz <= 0) ||
		           (raw->has_cpu_l_mhz && raw->cpu_l_mhz <= 0)) {
			v = PRO7_VERDICT_WARN;
		}
		pro7_set_item(rep, PRO7_SUB_CPUFREQ_DVFS, "cpufreq_dvfs", "CPUFreq LL/L/CCI + VPROC11",
		              v, d);
	} else if (rep->bootargs.meizu_cpufreq != 0u) {
		pro7_set_item(rep, PRO7_SUB_CPUFREQ_DVFS, "cpufreq_dvfs", "CPUFreq LL/L/CCI + VPROC11",
		              PRO7_VERDICT_FAIL, "meizu_cpufreq requested but sysctls absent");
	} else {
		pro7_set_item(rep, PRO7_SUB_CPUFREQ_DVFS, "cpufreq_dvfs", "CPUFreq LL/L/CCI + VPROC11",
		              PRO7_VERDICT_OPT_OFF, "meizu_cpufreq=0");
	}

	/* 20. Thermal (MT6757 4-Bank THERM_CTRL) */
	if (raw->has_temp_mc || raw->has_thermal_level) {
		pro7_verdict_t v = PRO7_VERDICT_PASS;
		int32_t peak = raw->temp_mc;
		if (raw->has_gpu_temp_mc && raw->gpu_temp_mc > peak) {
			peak = raw->gpu_temp_mc;
		}
		pro7_sb_init(&sb, d, sizeof(d));
		pro7_sb_puts(&sb, "soc=");
		pro7_sb_put_i64(&sb, raw->temp_mc / 1000);
		pro7_sb_putc(&sb, '.');
		pro7_sb_put_i64(&sb, (raw->temp_mc >= 0 ? raw->temp_mc : -raw->temp_mc) % 1000 / 100);
		pro7_sb_puts(&sb, "C gpu=");
		pro7_sb_put_i64(&sb, raw->gpu_temp_mc / 1000);
		pro7_sb_putc(&sb, '.');
		pro7_sb_put_i64(&sb, (raw->gpu_temp_mc >= 0 ? raw->gpu_temp_mc : -raw->gpu_temp_mc) % 1000 / 100);
		pro7_sb_puts(&sb, "C lvl=");
		pro7_sb_put_i64(&sb, raw->thermal_level);

		if (peak >= PRO7_THERM_FAIL_MC || raw->thermal_level >= 3) {
			v = PRO7_VERDICT_FAIL;
		} else if (peak >= PRO7_THERM_WARN_MC || raw->thermal_level >= 2) {
			v = PRO7_VERDICT_WARN;
		}
		pro7_set_item(rep, PRO7_SUB_THERMAL, "thermal", "MT6757 4-Bank Thermal", v, d);
	} else if (rep->bootargs.meizu_thermal != 0u) {
		pro7_set_item(rep, PRO7_SUB_THERMAL, "thermal", "MT6757 4-Bank Thermal",
		              PRO7_VERDICT_FAIL, "meizu_thermal=1 requested but temp_mc absent");
	} else {
		pro7_set_item(rep, PRO7_SUB_THERMAL, "thermal", "MT6757 4-Bank Thermal",
		              PRO7_VERDICT_OPT_OFF, "meizu_thermal=0");
	}

	/* 21. Physical Sensors Hub (ICM-20608-D / BH1745 / STK3311 / MMC3530 / Hall) */
	if (rep->status.sens != 0u || raw->dev_sensors ||
	    (raw->has_sensors && raw->sensors[0] != '\0')) {
		uint32_t sen_en = 0u;
		uint32_t caps = 0u;
		bool has_en = raw->has_sensors && pro7_kv_find_u32(raw->sensors, "en", &sen_en);
		(void)pro7_kv_find_u32(raw->sensors, "caps", &caps);
		if (has_en && sen_en == 0u && rep->status.sens == 0u) {
			pro7_set_item(rep, PRO7_SUB_SENSORS, "sensors", "Sensors (IMU/ALS/PS/Mag/Hall)",
			              PRO7_VERDICT_OPT_OFF, "en=0 (meizu_sensors=0)");
		} else if (!raw->dev_sensors && !raw->dev_hakios_sensors) {
			pro7_set_item(rep, PRO7_SUB_SENSORS, "sensors", "Sensors (IMU/ALS/PS/Mag/Hall)",
			              PRO7_VERDICT_WARN, "sensors sysctl active but /dev/meizu-sensors absent");
		} else if (has_en && sen_en != 0u && caps == 0u) {
			pro7_set_item(rep, PRO7_SUB_SENSORS, "sensors", "Sensors (IMU/ALS/PS/Mag/Hall)",
			              PRO7_VERDICT_WARN, "en=1 but caps=0x0 (no chips probed)");
		} else {
			pro7_set_item(rep, PRO7_SUB_SENSORS, "sensors", "Sensors (IMU/ALS/PS/Mag/Hall)",
			              PRO7_VERDICT_PASS,
			              (raw->has_sensors && raw->sensors[0] != '\0') ? raw->sensors : "/dev/meizu-sensors online");
		}
	} else if (rep->bootargs.meizu_sensors != 0u) {
		pro7_set_item(rep, PRO7_SUB_SENSORS, "sensors", "Sensors (IMU/ALS/PS/Mag/Hall)",
		              PRO7_VERDICT_FAIL, "meizu_sensors=1 requested but /dev/meizu-sensors absent");
	} else {
		pro7_set_item(rep, PRO7_SUB_SENSORS, "sensors", "Sensors (IMU/ALS/PS/Mag/Hall)",
		              PRO7_VERDICT_OPT_OFF, "meizu_sensors=0");
	}

	/* 22. SPI0 (Goodix Finger/mTouch Bus) */
	if (rep->status.spi != 0u) {
		pro7_set_item(rep, PRO7_SUB_SPI0, "spi0", "MT6757 SPI0 Goodix Bus",
		              PRO7_VERDICT_PASS, "spi=1 active");
	} else if (rep->bootargs.meizu_spi != 0u) {
		pro7_set_item(rep, PRO7_SUB_SPI0, "spi0", "MT6757 SPI0 Goodix Bus",
		              PRO7_VERDICT_FAIL, "meizu_spi=1 requested but spi=0");
	} else {
		pro7_set_item(rep, PRO7_SUB_SPI0, "spi0", "MT6757 SPI0 Goodix Bus",
		              PRO7_VERDICT_OPT_OFF, "meizu_spi=0");
	}

	/* 23. mBack Capacitive + Goodix HomeKey */
	if (rep->status.mback != 0u || (raw->has_mback && raw->mback[0] != '\0')) {
		uint32_t cap = 0u, phys = 0u, probe = 0u, stuck = 0u;
		bool has_cap = raw->has_mback && pro7_kv_find_u32(raw->mback, "cap", &cap);
		(void)pro7_kv_find_u32(raw->mback, "phys", &phys);
		(void)pro7_kv_find_u32(raw->mback, "probe", &probe);
		(void)pro7_kv_find_u32(raw->mback, "stuck", &stuck);

		if (has_cap && cap == 0u && phys == 0u && rep->status.mback == 0u) {
			pro7_set_item(rep, PRO7_SUB_MBACK_CAP, "mback_cap", "mBack Capacitive/HomeKey",
			              PRO7_VERDICT_OPT_OFF, "cap=0 phys=0");
		} else if (stuck > 0u) {
			pro7_set_item(rep, PRO7_SUB_MBACK_CAP, "mback_cap", "mBack Capacitive/HomeKey",
			              PRO7_VERDICT_WARN, raw->mback);
		} else if (has_cap && cap != 0u && probe == 0u) {
			pro7_set_item(rep, PRO7_SUB_MBACK_CAP, "mback_cap", "mBack Capacitive/HomeKey",
			              PRO7_VERDICT_WARN, raw->mback);
		} else {
			pro7_set_item(rep, PRO7_SUB_MBACK_CAP, "mback_cap", "mBack Capacitive/HomeKey",
			              PRO7_VERDICT_PASS,
			              (raw->has_mback && raw->mback[0] != '\0') ? raw->mback : "mback=1 active");
		}
	} else if (rep->bootargs.meizu_mback_cap != 0u) {
		pro7_set_item(rep, PRO7_SUB_MBACK_CAP, "mback_cap", "mBack Capacitive/HomeKey",
		              PRO7_VERDICT_FAIL, "meizu_mback_cap=1 requested but sysctl absent");
	} else {
		pro7_set_item(rep, PRO7_SUB_MBACK_CAP, "mback_cap", "mBack Capacitive/HomeKey",
		              PRO7_VERDICT_OPT_OFF, "meizu_mback_cap=0");
	}

	/* 24. Scoped Russian CA Policy (vayu_ruca_scoped=2) */
	if (rep->bootargs.ruca_scoped_valid) {
		if (!raw->ruca_global_truststore_clean) {
			pro7_set_item(rep, PRO7_SUB_RUCA_POLICY, "ruca_policy", "RUCA Scoped Policy (=2)",
			              PRO7_VERDICT_FAIL, "vayu_ruca_scoped=2 BUT global TrustStore polluted");
		} else if (!raw->ruca_dylib_exists) {
			pro7_set_item(rep, PRO7_SUB_RUCA_POLICY, "ruca_policy", "RUCA Scoped Policy (=2)",
			              PRO7_VERDICT_WARN, "vayu_ruca_scoped=2 set, /redwood/lib/libhakios.ruca.dylib absent");
		} else if (!raw->ruca_inject_conf_scoped) {
			pro7_set_item(rep, PRO7_SUB_RUCA_POLICY, "ruca_policy", "RUCA Scoped Policy (=2)",
			              PRO7_VERDICT_WARN, "vayu_ruca_scoped=2 + dylib OK, inject.conf rule unverified");
		} else {
			pro7_set_item(rep, PRO7_SUB_RUCA_POLICY, "ruca_policy", "RUCA Scoped Policy (=2)",
			              PRO7_VERDICT_PASS, "vayu_ruca_scoped=2 + libhakios.ruca.dylib + scoped inject.conf");
		}
	} else if (rep->bootargs.has_vayu_ruca_scoped) {
		pro7_sb_init(&sb, d, sizeof(d));
		pro7_sb_puts(&sb, "vayu_ruca_scoped=");
		pro7_sb_put_i64(&sb, rep->bootargs.vayu_ruca_scoped);
		pro7_sb_puts(&sb, " (MUST be 2!)");
		pro7_set_item(rep, PRO7_SUB_RUCA_POLICY, "ruca_policy", "RUCA Scoped Policy (=2)",
		              PRO7_VERDICT_FAIL, d);
	} else if (raw->has_bootargs) {
		pro7_set_item(rep, PRO7_SUB_RUCA_POLICY, "ruca_policy", "RUCA Scoped Policy (=2)",
		              PRO7_VERDICT_WARN, "vayu_ruca_scoped=2 missing from kern.bootargs");
	} else {
		pro7_set_item(rep, PRO7_SUB_RUCA_POLICY, "ruca_policy", "RUCA Scoped Policy (=2)",
		              PRO7_VERDICT_OPT_OFF, "kern.bootargs unavailable (host mode)");
	}

	/* 25. iOS 16.5 & HakiOS Core Daemons + Calm Launchd Audit */
	if (raw->proc_scan_ok) {
		if (raw->proc_mediaserverd && !raw->proc_mediaremoted) {
			pro7_set_item(rep, PRO7_SUB_IOS_DAEMONS, "ios_daemons", "iOS Daemons & Calm Launchd",
			              PRO7_VERDICT_FAIL, "CRITICAL: mediaserverd running without mediaremoted (220% SB spin!)");
		} else if (raw->launchd_running_hogs > 0u) {
			pro7_sb_init(&sb, d, sizeof(d));
			pro7_sb_put_u64(&sb, raw->launchd_running_hogs);
			pro7_sb_puts(&sb, " disabled A53 hog(s) running (e.g. ");
			pro7_sb_puts(&sb, raw->launchd_first_hog);
			pro7_sb_putc(&sb, ')');
			pro7_set_item(rep, PRO7_SUB_IOS_DAEMONS, "ios_daemons", "iOS Daemons & Calm Launchd",
			              PRO7_VERDICT_WARN, d);
		} else if (!raw->proc_springboard || !raw->proc_sweetd) {
			pro7_sb_init(&sb, d, sizeof(d));
			pro7_sb_puts(&sb, "SB=");
			pro7_sb_putc(&sb, raw->proc_springboard ? '1' : '0');
			pro7_sb_puts(&sb, " mediaremoted=");
			pro7_sb_putc(&sb, raw->proc_mediaremoted ? '1' : '0');
			pro7_sb_puts(&sb, " sweetd=");
			pro7_sb_putc(&sb, raw->proc_sweetd ? '1' : '0');
			pro7_sb_puts(&sb, " rear=");
			pro7_sb_putc(&sb, raw->proc_meizu_rear_iosd ? '1' : '0');
			pro7_set_item(rep, PRO7_SUB_IOS_DAEMONS, "ios_daemons", "iOS Daemons & Calm Launchd",
			              PRO7_VERDICT_WARN, d);
		} else {
			pro7_sb_init(&sb, d, sizeof(d));
			pro7_sb_puts(&sb, "SB=1 mediaremoted=");
			pro7_sb_putc(&sb, raw->proc_mediaremoted ? '1' : '0');
			pro7_sb_puts(&sb, " sweetd=1 rear=");
			pro7_sb_putc(&sb, raw->proc_meizu_rear_iosd ? '1' : '0');
			pro7_sb_puts(&sb, " hogs=0/49");
			pro7_set_item(rep, PRO7_SUB_IOS_DAEMONS, "ios_daemons", "iOS Daemons & Calm Launchd",
			              PRO7_VERDICT_PASS, d);
		}
	} else {
		pro7_set_item(rep, PRO7_SUB_IOS_DAEMONS, "ios_daemons", "iOS Daemons & Calm Launchd",
		              PRO7_VERDICT_OPT_OFF, "process scan unavailable");
	}

	/* Aggregate summary counts & overall verdict */
	rep->overall = PRO7_VERDICT_PASS;
	for (i = 0u; i < (size_t)PRO7_SUB_COUNT; i++) {
		switch (rep->items[i].verdict) {
		case PRO7_VERDICT_PASS:    rep->count_pass++;    break;
		case PRO7_VERDICT_OPT_OFF: rep->count_opt_off++; break;
		case PRO7_VERDICT_WARN:
			rep->count_warn++;
			if (rep->overall < PRO7_VERDICT_WARN) {
				rep->overall = PRO7_VERDICT_WARN;
			}
			break;
		case PRO7_VERDICT_FAIL:
			rep->count_fail++;
			rep->overall = PRO7_VERDICT_FAIL;
			break;
		}
	}
	if (rep->count_pass == 0u && rep->count_warn == 0u && rep->count_fail == 0u) {
		rep->overall = PRO7_VERDICT_OPT_OFF;
	}
}

/* ============================================================================
 * 6. Launchd Calm Profile Registry (49 Disabled Hogs + 67 Protected Daemons)
 *    Exact match to p7_08_pro7_ios16_bundle/pro7_launchd_calm.json
 * ============================================================================ */

#define PRO7_LAUNCHD_DISABLED_HOG_COUNT 49u
#define PRO7_LAUNCHD_PROTECTED_COUNT    67u

static inline const char *
pro7_launchd_disabled_hog(size_t idx)
{
	static const char *const hogs[PRO7_LAUNCHD_DISABLED_HOG_COUNT] = {
		"com.apple.fileindexerd",
		"com.apple.corespotlightd",
		"com.apple.searchd",
		"com.apple.spotlightknowledged",
		"com.apple.linkd",
		"com.apple.photoanalysisd",
		"com.apple.mediaanalysisd",
		"com.apple.aned",
		"com.apple.intelligenceplatformd",
		"com.apple.modelmanagerd",
		"com.apple.cloudd",
		"com.apple.icloudmailagent",
		"com.apple.parsec-fbf",
		"com.apple.osanalytics.osanalyticshelper",
		"com.apple.osanalytics.osanalyticshelper.agent",
		"com.apple.awdd",
		"com.apple.symptomsd",
		"com.apple.ReportCrash",
		"com.apple.ReportCrash.Root",
		"com.apple.ReportCrashService",
		"com.apple.assistantd",
		"com.apple.siriknowledged",
		"com.apple.suggestd",
		"com.apple.proactived",
		"com.apple.proactiveeventtrackerd",
		"com.apple.triald",
		"com.apple.tipsd",
		"com.apple.duetexpertd",
		"com.apple.coreduetd",
		"com.apple.biomed",
		"com.apple.biomeagent",
		"com.apple.routined",
		"com.apple.fitcored",
		"com.apple.nanoregistryd",
		"com.apple.nanoprefsyncd",
		"com.apple.pairedsyncd",
		"com.apple.homed",
		"com.apple.audioaccessoryd",
		"com.apple.terminusd",
		"com.apple.aonsensed",
		"com.apple.deviceaccessd",
		"com.apple.IOMFB_FDR_Loader",
		"com.apple.prngseedd",
		"com.apple.accessibility.axassetsd",
		"com.apple.mobile.softwareupdated",
		"com.apple.softwareupdateservicesd",
		"com.apple.OTATaskingAgent",
		"com.apple.OTACrashCopier",
		"com.apple.watchdogd"
	};
	return (idx < PRO7_LAUNCHD_DISABLED_HOG_COUNT) ? hogs[idx] : NULL;
}

static inline const char *
pro7_launchd_protected_daemon(size_t idx)
{
	static const char *const prot[PRO7_LAUNCHD_PROTECTED_COUNT] = {
		"launchd",
		"SpringBoard",
		"backboardd",
		"mediaserverd",
		"mediaremoted",
		"bluetoothd",
		"mDNSResponder",
		"mDNSResponder.reloaded",
		"mDNSResponderHelper",
		"sharingd",
		"rapportd",
		"sapd",
		"sapd.real",
		"akd",
		"fairplayd",
		"fairplayd.H2",
		"mobileactivationd",
		"sweetd",
		"vayu_lockdown_bridge",
		"ctshimd",
		"apphangd",
		"net_test",
		"meizu_rear_iosd",
		"MiRemote",
		"cfprefsd",
		"notifyd",
		"logd",
		"syslogd",
		"distnoted",
		"containermanagerd",
		"containermanagerd_system",
		"runningboardd",
		"assertiond",
		"usernoted",
		"securityd",
		"keybagd",
		"trustd",
		"lsd",
		"installd",
		"mobileassetd",
		"nsurlsessiond",
		"wifid",
		"configd",
		"bootpd",
		"MobileInternetSharing",
		"lockdownd",
		"afcd",
		"usbmuxd",
		"CommCenter",
		"AppStore",
		"appstored",
		"itunesstored",
		"amsaccountsd",
		"storekitd",
		"audiomxd",
		"coreaudiod",
		"cameracaptured",
		"assetsd",
		"photolibraryd",
		"replayd",
		"biometrickitd",
		"vayu_biod",
		"passcoded",
		"Preferences",
		"MobileSafari",
		"PosterBoard",
		"PaperBoard"
	};
	return (idx < PRO7_LAUNCHD_PROTECTED_COUNT) ? prot[idx] : NULL;
}

/* Extract the short binary suffix of a reverse-DNS launchd label, e.g.
 * "com.apple.photoanalysisd" -> "photoanalysisd".
 */
static inline const char *
pro7_label_basename(const char *label)
{
	const char *last = label;
	size_t i;
	if (label == NULL) {
		return "";
	}
	for (i = 0u; label[i] != '\0'; i++) {
		if (label[i] == '.' && label[i + 1u] != '\0') {
			last = &label[i + 1u];
		}
	}
	return last;
}

/* Match a running process `comm` (potentially truncated to 15 chars on Darwin
 * kinfo_proc.p_comm) against a target daemon name or launchd label.
 */
static inline bool
pro7_proc_matches_name(const char *comm, const char *target_name)
{
	size_t clen, tlen;
	if (comm == NULL || target_name == NULL || comm[0] == '\0' || target_name[0] == '\0') {
		return false;
	}
	if (pro7_streq(comm, target_name)) {
		return true;
	}
	clen = pro7_strlen(comm);
	tlen = pro7_strlen(target_name);
	/* Darwin MAXCOMLEN is 16 (15 chars + NUL) */
	if (clen == 15u && tlen > 15u && pro7_strneq(comm, target_name, 15u)) {
		return true;
	}
	return false;
}

/* Returns true if `comm` matches any of the 49 disabled A53 background hogs,
 * while ensuring we NEVER false-positive on any of the 67 protected daemons.
 */
static inline bool
pro7_is_disabled_hog_proc(const char *comm, const char **matched_label_out)
{
	size_t i;
	if (comm == NULL || comm[0] == '\0') {
		return false;
	}
	for (i = 0u; i < PRO7_LAUNCHD_PROTECTED_COUNT; i++) {
		if (pro7_proc_matches_name(comm, pro7_launchd_protected_daemon(i))) {
			return false;
		}
	}
	for (i = 0u; i < PRO7_LAUNCHD_DISABLED_HOG_COUNT; i++) {
		const char *lbl = pro7_launchd_disabled_hog(i);
		const char *base = pro7_label_basename(lbl);
		/* Skip generic suffixes like "Root" or "agent" unless full label matches */
		if (pro7_streq(comm, lbl)) {
			if (matched_label_out != NULL) {
				*matched_label_out = lbl;
			}
			return true;
		}
		if (!pro7_streq(base, "Root") && !pro7_streq(base, "agent") &&
		    pro7_proc_matches_name(comm, base)) {
			if (matched_label_out != NULL) {
				*matched_label_out = lbl;
			}
			return true;
		}
	}
	return false;
}

/* ============================================================================
 * 7. Table & JSON Formatters (ANSI / Plain + Strict RFC 8259 JSON)
 * ============================================================================ */

static inline const char *
pro7_verdict_ansi_prefix(pro7_verdict_t v)
{
	switch (v) {
	case PRO7_VERDICT_PASS:    return "\x1b[32m"; /* green */
	case PRO7_VERDICT_OPT_OFF: return "\x1b[36m"; /* cyan */
	case PRO7_VERDICT_WARN:    return "\x1b[33m"; /* yellow */
	case PRO7_VERDICT_FAIL:    return "\x1b[31m"; /* red */
	default:                   return "\x1b[31m";
	}
}

static inline size_t
pro7_format_table(const pro7_diag_report_t *rep, bool use_ansi,
                  char *out_buf, size_t out_cap)
{
	pro7_strbuf_t sb;
	size_t i;

	if (rep == NULL || out_buf == NULL || out_cap == 0u) {
		return 0u;
	}
	pro7_sb_init(&sb, out_buf, out_cap);

	pro7_sb_puts(&sb, "=== Meizu PRO 7 Diagnostics (pro7_diag_ctl v" PRO7_DIAG_VERSION ") ===\n");
	pro7_sb_puts(&sb, "Target : " PRO7_TARGET_MODEL " | " PRO7_TARGET_SOC "\n");
	pro7_sb_puts(&sb, "Summary: PASS=");
	pro7_sb_put_u64(&sb, rep->count_pass);
	pro7_sb_puts(&sb, " OPT-OFF=");
	pro7_sb_put_u64(&sb, rep->count_opt_off);
	pro7_sb_puts(&sb, " WARN=");
	pro7_sb_put_u64(&sb, rep->count_warn);
	pro7_sb_puts(&sb, " FAIL=");
	pro7_sb_put_u64(&sb, rep->count_fail);
	pro7_sb_puts(&sb, " | OVERALL=");
	if (use_ansi) {
		pro7_sb_puts(&sb, pro7_verdict_ansi_prefix(rep->overall));
	}
	pro7_sb_puts(&sb, pro7_verdict_str(rep->overall));
	if (use_ansi) {
		pro7_sb_puts(&sb, "\x1b[0m");
	}
	pro7_sb_putc(&sb, '\n');

	pro7_sb_puts(&sb, "-----------------------------------------------------------------------------------------------\n");
	pro7_sb_puts(&sb, "SUBSYSTEM                      VERDICT  DETAILS\n");
	pro7_sb_puts(&sb, "-----------------------------------------------------------------------------------------------\n");

	for (i = 0u; i < (size_t)PRO7_SUB_COUNT; i++) {
		const pro7_subsys_result_t *it = &rep->items[i];
		pro7_sb_put_pad(&sb, it->label != NULL ? it->label : "", 30u);
		pro7_sb_putc(&sb, ' ');
		if (use_ansi) {
			pro7_sb_puts(&sb, pro7_verdict_ansi_prefix(it->verdict));
		}
		pro7_sb_put_pad(&sb, pro7_verdict_str(it->verdict), 8u);
		if (use_ansi) {
			pro7_sb_puts(&sb, "\x1b[0m");
		}
		pro7_sb_putc(&sb, ' ');
		pro7_sb_puts(&sb, it->detail);
		pro7_sb_putc(&sb, '\n');
	}
	pro7_sb_puts(&sb, "-----------------------------------------------------------------------------------------------\n");
	return sb.len;
}

static inline size_t
pro7_format_json(const pro7_diag_raw_t *raw, const pro7_diag_report_t *rep,
                 bool dry_run, char *out_buf, size_t out_cap)
{
	pro7_strbuf_t sb;
	size_t i;

	if (raw == NULL || rep == NULL || out_buf == NULL || out_cap == 0u) {
		return 0u;
	}
	pro7_sb_init(&sb, out_buf, out_cap);

	pro7_sb_puts(&sb, "{\n");
	pro7_sb_puts(&sb, "  \"schema_version\": \"" PRO7_DIAG_SCHEMA_VERSION "\",\n");
	pro7_sb_puts(&sb, "  \"tool_version\": \"" PRO7_DIAG_VERSION "\",\n");
	pro7_sb_puts(&sb, "  \"target\": \"" PRO7_TARGET_BOARD "\",\n");
	pro7_sb_puts(&sb, "  \"device\": \"" PRO7_TARGET_MODEL "\",\n");
	pro7_sb_puts(&sb, "  \"soc\": \"" PRO7_TARGET_SOC "\",\n");
	pro7_sb_puts(&sb, "  \"dry_run\": ");
	pro7_sb_puts(&sb, dry_run ? "true" : "false");
	pro7_sb_puts(&sb, ",\n");

	pro7_sb_puts(&sb, "  \"summary\": {\n");
	pro7_sb_puts(&sb, "    \"overall\": ");
	pro7_sb_put_json_str(&sb, pro7_verdict_str(rep->overall));
	pro7_sb_puts(&sb, ",\n    \"total\": ");
	pro7_sb_put_u64(&sb, (uint64_t)PRO7_SUB_COUNT);
	pro7_sb_puts(&sb, ",\n    \"pass\": ");
	pro7_sb_put_u64(&sb, rep->count_pass);
	pro7_sb_puts(&sb, ",\n    \"opt_off\": ");
	pro7_sb_put_u64(&sb, rep->count_opt_off);
	pro7_sb_puts(&sb, ",\n    \"warn\": ");
	pro7_sb_put_u64(&sb, rep->count_warn);
	pro7_sb_puts(&sb, ",\n    \"fail\": ");
	pro7_sb_put_u64(&sb, rep->count_fail);
	pro7_sb_puts(&sb, "\n  },\n");

	pro7_sb_puts(&sb, "  \"bootargs\": {\n");
	pro7_sb_puts(&sb, "    \"present\": ");
	pro7_sb_puts(&sb, rep->bootargs.present ? "true" : "false");
	pro7_sb_puts(&sb, ",\n    \"vayu_ruca_scoped\": ");
	pro7_sb_put_i64(&sb, rep->bootargs.has_vayu_ruca_scoped ? rep->bootargs.vayu_ruca_scoped : -1);
	pro7_sb_puts(&sb, ",\n    \"ruca_scoped_valid\": ");
	pro7_sb_puts(&sb, rep->bootargs.ruca_scoped_valid ? "true" : "false");
	pro7_sb_puts(&sb, ",\n    \"jetsam_mem_mb\": ");
	pro7_sb_put_u64(&sb, rep->bootargs.jetsam_mem_mb);
	pro7_sb_puts(&sb, ",\n    \"token_count\": ");
	pro7_sb_put_u64(&sb, rep->bootargs.token_count);
	pro7_sb_puts(&sb, "\n  },\n");

	pro7_sb_puts(&sb, "  \"telemetry\": {\n");
	pro7_sb_puts(&sb, "    \"board\": ");
	pro7_sb_put_json_str(&sb, rep->status.valid ? rep->status.board : "unknown");
	pro7_sb_puts(&sb, ",\n    \"active_mask\": ");
	pro7_sb_put_u64(&sb, rep->status.active_mask);
	pro7_sb_puts(&sb, ",\n    \"cpu_ll_mhz\": ");
	pro7_sb_put_i64(&sb, raw->has_cpu_ll_mhz ? raw->cpu_ll_mhz : 0);
	pro7_sb_puts(&sb, ",\n    \"cpu_l_mhz\": ");
	pro7_sb_put_i64(&sb, raw->has_cpu_l_mhz ? raw->cpu_l_mhz : 0);
	pro7_sb_puts(&sb, ",\n    \"cci_mhz\": ");
	pro7_sb_put_i64(&sb, raw->has_cci_mhz ? raw->cci_mhz : 0);
	pro7_sb_puts(&sb, ",\n    \"mali_mhz\": ");
	pro7_sb_put_i64(&sb, raw->has_mali_mhz ? raw->mali_mhz : 0);
	pro7_sb_puts(&sb, ",\n    \"temp_mc\": ");
	pro7_sb_put_i64(&sb, raw->has_temp_mc ? raw->temp_mc : 0);
	pro7_sb_puts(&sb, ",\n    \"gpu_temp_mc\": ");
	pro7_sb_put_i64(&sb, raw->has_gpu_temp_mc ? raw->gpu_temp_mc : 0);
	pro7_sb_puts(&sb, ",\n    \"thermal_level\": ");
	pro7_sb_put_i64(&sb, raw->has_thermal_level ? raw->thermal_level : 0);
	pro7_sb_puts(&sb, ",\n    \"vproc_mv\": ");
	pro7_sb_put_i64(&sb, raw->has_vproc_mv ? raw->vproc_mv : 0);
	pro7_sb_puts(&sb, ",\n    \"mali_gpu_id\": ");
	pro7_sb_put_u64(&sb, raw->redwood_mali_get_param_ok ? raw->redwood_mali_gpu_id :
	                     (raw->has_mali_id ? (uint64_t)raw->mali_id : 0ULL));
	pro7_sb_puts(&sb, ",\n    \"osmesa_rwa_finish\": ");
	pro7_sb_puts(&sb, raw->osmesa_has_rwa_finish ? "true" : "false");
	pro7_sb_puts(&sb, ",\n    \"osmesa_gl_get_string\": ");
	pro7_sb_puts(&sb, raw->osmesa_has_gl_get_string ? "true" : "false");
	pro7_sb_puts(&sb, "\n  },\n");

	pro7_sb_puts(&sb, "  \"subsystems\": [\n");
	for (i = 0u; i < (size_t)PRO7_SUB_COUNT; i++) {
		const pro7_subsys_result_t *it = &rep->items[i];
		pro7_sb_puts(&sb, "    {\"key\": ");
		pro7_sb_put_json_str(&sb, it->key);
		pro7_sb_puts(&sb, ", \"label\": ");
		pro7_sb_put_json_str(&sb, it->label);
		pro7_sb_puts(&sb, ", \"verdict\": ");
		pro7_sb_put_json_str(&sb, pro7_verdict_str(it->verdict));
		pro7_sb_puts(&sb, ", \"detail\": ");
		pro7_sb_put_json_str(&sb, it->detail);
		pro7_sb_puts(&sb, (i + 1u < (size_t)PRO7_SUB_COUNT) ? "},\n" : "}\n");
	}
	pro7_sb_puts(&sb, "  ]\n}\n");
	return sb.len;
}

/* ============================================================================
 * 8. Safe Bounded 440 Hz -18 dBFS Stereo S16_LE PCM Tone Generator
 *    Zero floating-point, zero libm, linear fade-in/out, hard 250 ms & peak cap
 * ============================================================================ */

/* Exact Q15 quarter-wave sine LUT: sin(i * pi / 128) * 32767 for i = 0..64 */
static inline int16_t
pro7_sine_q15(uint32_t phase_u16)
{
	static const uint16_t q_lut[65] = {
		    0u,   804u,  1608u,  2410u,  3212u,  4011u,  4808u,  5602u,
		 6393u,  7179u,  7962u,  8739u,  9512u, 10278u, 11039u, 11793u,
		12539u, 13279u, 14010u, 14732u, 15446u, 16151u, 16846u, 17530u,
		18204u, 18868u, 19519u, 20159u, 20787u, 21403u, 22005u, 22594u,
		23170u, 23731u, 24279u, 24811u, 25329u, 25832u, 26319u, 26790u,
		27245u, 27683u, 28105u, 28510u, 28898u, 29268u, 29621u, 29956u,
		30273u, 30571u, 30852u, 31113u, 31356u, 31580u, 31785u, 31971u,
		32137u, 32285u, 32412u, 32521u, 32609u, 32678u, 32728u, 32757u,
		32767u
	};
	uint32_t p = phase_u16 & 0xFFFFu;
	uint32_t quad = p >> 14;
	uint32_t pos = p & 0x3FFFu;
	uint32_t idx;
	uint32_t frac;
	int32_t val;

	if (quad == 1u || quad == 3u) {
		pos = 16384u - pos;
	}
	idx = pos >> 8;
	frac = pos & 0xFFu;
	if (idx >= 64u) {
		val = (int32_t)q_lut[64];
	} else {
		int32_t a = (int32_t)q_lut[idx];
		int32_t b = (int32_t)q_lut[idx + 1u];
		val = a + (((b - a) * (int32_t)frac) >> 8);
	}
	return (quad >= 2u) ? (int16_t)(-val) : (int16_t)val;
}

typedef struct {
	uint32_t frames_generated;
	uint32_t duration_ms;
	int16_t  peak_abs;
	uint32_t zero_crossings;
} pro7_tone_stats_t;

/* Generate 440 Hz stereo S16_LE PCM at -18 dBFS (hard-capped <= 250 ms & <= 4130 peak).
 * `pcm_out` must hold at least `max_frames * 2` int16_t elements.
 * Returns number of stereo frames written.
 */
static inline uint32_t
pro7_generate_test_tone_s16le(int16_t *pcm_out, uint32_t max_frames,
                              uint32_t requested_ms, pro7_tone_stats_t *stats_out)
{
	uint32_t clamped_ms;
	uint32_t total_frames;
	uint32_t f;
	int16_t peak = 0;
	int16_t prev = 0;
	uint32_t zc = 0u;

	if (pcm_out == NULL || max_frames == 0u) {
		if (stats_out != NULL) {
			pro7_memzero(stats_out, sizeof(*stats_out));
		}
		return 0u;
	}
	clamped_ms = (requested_ms == 0u) ? PRO7_TONE_DURATION_MS : requested_ms;
	if (clamped_ms > PRO7_TONE_MAX_DURATION_MS) {
		clamped_ms = PRO7_TONE_MAX_DURATION_MS;
	}
	total_frames = (PRO7_TONE_SAMPLE_RATE_HZ * clamped_ms) / 1000u;
	if (total_frames > PRO7_TONE_MAX_FRAMES) {
		total_frames = PRO7_TONE_MAX_FRAMES;
	}
	if (total_frames > max_frames) {
		total_frames = max_frames;
	}

	for (f = 0u; f < total_frames; f++) {
		uint32_t phase = (uint32_t)((((uint64_t)f * (uint64_t)PRO7_TONE_FREQ_HZ * 65536ULL) /
		                             (uint64_t)PRO7_TONE_SAMPLE_RATE_HZ) & 0xFFFFULL);
		int32_t s_q15 = (int32_t)pro7_sine_q15(phase);
		int32_t sample = (s_q15 * (int32_t)PRO7_TONE_AMP_M18DBFS) / 32767;

		/* Smooth 5 ms linear fade-in / fade-out envelope (click/pop free) */
		if (f < PRO7_TONE_FADE_FRAMES) {
			sample = (sample * (int32_t)f) / (int32_t)PRO7_TONE_FADE_FRAMES;
		} else if (total_frames > PRO7_TONE_FADE_FRAMES &&
		           f >= total_frames - PRO7_TONE_FADE_FRAMES) {
			uint32_t rem = (total_frames - 1u) - f;
			sample = (sample * (int32_t)rem) / (int32_t)PRO7_TONE_FADE_FRAMES;
		}

		/* Absolute hard amplitude clamp (<= -18 dBFS) */
		if (sample > PRO7_TONE_PEAK_HARD_CAP) {
			sample = PRO7_TONE_PEAK_HARD_CAP;
		} else if (sample < -PRO7_TONE_PEAK_HARD_CAP) {
			sample = -PRO7_TONE_PEAK_HARD_CAP;
		}

		{
			int16_t s16 = (int16_t)sample;
			int16_t a16 = (s16 < 0) ? (int16_t)(-s16) : s16;
			if (a16 > peak) {
				peak = a16;
			}
			if (f > 0u && ((prev < 0 && s16 >= 0) || (prev >= 0 && s16 < 0))) {
				zc++;
			}
			prev = s16;
			pcm_out[f * 2u]      = s16; /* Left */
			pcm_out[f * 2u + 1u] = s16; /* Right */
		}
	}

	if (stats_out != NULL) {
		stats_out->frames_generated = total_frames;
		stats_out->duration_ms      = (total_frames * 1000u) / PRO7_TONE_SAMPLE_RATE_HZ;
		stats_out->peak_abs         = peak;
		stats_out->zero_crossings   = zc;
	}
	return total_frames;
}

/* ============================================================================
 * 9. Rear 1.91" AMOLED 8-Bar 240x536 RGB565 Test Card Generator
 *    75% EBU broadcast bars (AMOLED-safe APL ~96/255 < 140 burn-in cap)
 * ============================================================================ */

static inline uint16_t
pro7_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
	return (uint16_t)((((uint16_t)(r & 0xF8u)) << 8) |
	                  (((uint16_t)(g & 0xFCu)) << 3) |
	                  (((uint16_t)b) >> 3));
}

/* Canonical 8-bar RGB565 palette at 75% (0xC0) intensity:
 * 0:White 1:Yellow 2:Cyan 3:Green 4:Magenta 5:Red 6:Blue 7:Black
 */
static inline uint16_t
pro7_rear_bar_color(uint32_t bar_idx)
{
	static const uint16_t bars[PRO7_REAR_TEST_BAR_COUNT] = {
		0xC618u, /* 0: 75% White   (192, 192, 192) */
		0xC600u, /* 1: 75% Yellow  (192, 192,   0) */
		0x0618u, /* 2: 75% Cyan    (  0, 192, 192) */
		0x0600u, /* 3: 75% Green   (  0, 192,   0) */
		0xC018u, /* 4: 75% Magenta (192,   0, 192) */
		0xC000u, /* 5: 75% Red     (192,   0,   0) */
		0x0018u, /* 6: 75% Blue    (  0,   0, 192) */
		0x0000u  /* 7: Black       (  0,   0,   0) */
	};
	return (bar_idx < PRO7_REAR_TEST_BAR_COUNT) ? bars[bar_idx] : 0x0000u;
}

/* Fills a 240x536 RGB565 buffer with 8 vertical 30-px color bars (0..7)
 * and returns the computed average pixel luminance (0..255).
 */
static inline uint32_t
pro7_generate_rear_test_card_rgb565(uint16_t *fb, size_t pixel_cap)
{
	uint32_t x, y;
	uint64_t luma_sum = 0ULL;

	if (fb == NULL || pixel_cap < (size_t)MEIZU_REAR_PIXELS) {
		return 0u;
	}

	for (y = 0u; y < MEIZU_REAR_HEIGHT; y++) {
		uint16_t *row = &fb[y * MEIZU_REAR_WIDTH];
		for (x = 0u; x < MEIZU_REAR_WIDTH; x++) {
			uint32_t bar = x / PRO7_REAR_TEST_BAR_WIDTH;
			uint16_t px = pro7_rear_bar_color(bar);
			uint32_t r = ((uint32_t)((px >> 11) & 0x1Fu) * 255u) / 31u;
			uint32_t g = ((uint32_t)((px >> 5) & 0x3Fu) * 255u) / 63u;
			uint32_t b = ((uint32_t)(px & 0x1Fu) * 255u) / 31u;
			row[x] = px;
			luma_sum += (uint64_t)((r * 77u + g * 150u + b * 29u) >> 8);
		}
	}
	return (uint32_t)(luma_sum / (uint64_t)MEIZU_REAR_PIXELS);
}

/* ============================================================================
 * 10. Bounded Torch Pulse Safety Planner (<= 300 ms Hard Cap!)
 * ============================================================================ */

typedef struct {
	uint32_t requested_ms;
	uint32_t effective_ms;    /* Strictly clamped to [1..300] ms when active */
	uint32_t requested_level;
	uint32_t effective_level; /* Strictly clamped to [1..250] per-mille when active */
	bool     clamped_ms;
	bool     clamped_level;
	bool     active;
} pro7_torch_pulse_plan_t;

static inline void
pro7_plan_torch_pulse(uint32_t req_ms, uint32_t req_level,
                      pro7_torch_pulse_plan_t *plan)
{
	if (plan == NULL) {
		return;
	}
	pro7_memzero(plan, sizeof(*plan));
	plan->requested_ms    = req_ms;
	plan->requested_level = req_level;

	if (req_ms == 0u || req_level == 0u) {
		plan->active = false;
		return;
	}

	plan->active = true;
	if (req_ms > PRO7_TORCH_PULSE_MAX_MS) {
		plan->effective_ms = PRO7_TORCH_PULSE_MAX_MS;
		plan->clamped_ms = true;
	} else {
		plan->effective_ms = req_ms;
	}

	if (req_level > PRO7_TORCH_LEVEL_MAX_SAFE) {
		plan->effective_level = PRO7_TORCH_LEVEL_MAX_SAFE;
		plan->clamped_level = true;
	} else {
		plan->effective_level = req_level;
	}
}

/* ============================================================================
 * 11. Synthetic Healthy PRO 7 Snapshot Builder (for --dry-run & unit tests)
 * ============================================================================ */

static inline void
pro7_fill_dryrun_snapshot(pro7_diag_raw_t *raw)
{
	if (raw == NULL) {
		return;
	}
	pro7_memzero(raw, sizeof(*raw));

	raw->has_bootargs = true;
	pro7_strlcpy(raw->bootargs,
	    "meizu_mtk=1 meizu_fb=1 meizu_fb_flip=1 fb_w=1080 fb_h=1920 fbscale=2 fbfit=3 "
	    "meizu_rear_amoled=1 meizu_usb=1 meizu_emmc=1 meizu_emmc_ro=1 meizu_touch=1 "
	    "meizu_keys=1 meizu_batt=1 meizu_audio=1 meizu_hifi_dac=1 meizu_mali=2 "
	    "meizu_mali_sync=1 rwm_async=0 rwm_finish=1 osmesa_ext=1 meizu_cam=0 "
	    "meizu_torch=0 meizu_ccci=0 meizu_connsys_bt=2 meizu_wifi=1 meizu_cpufreq=1 "
	    "meizu_thermal=1 meizu_sensors=1 meizu_spi=1 meizu_mback_cap=1 "
	    "jetsam_mem_mb=4096 vayu_ruca_scoped=2",
	    sizeof(raw->bootargs));

	raw->has_pro7_status = true;
	pro7_strlcpy(raw->pro7_status,
	    "board=pro7 mask=0x1f47ff core=1 fb=1 rear=1 usb=1 emmc=1 i2c=1 touch=1 "
	    "keys=1 batt=1 audio=1 mali=1 cam=0 torch=0 ccci=0 bt=1 wifi=0 wifi_g2=1 "
	    "cpufreq=1 sens=1 spi=1 mback=1",
	    sizeof(raw->pro7_status));

	raw->has_clks_status = true;
	pro7_strlcpy(raw->clks_status, "ready=1 clks_ok=14 pins_ok=18 err=0",
	             sizeof(raw->clks_status));

	raw->has_cpu_ll_mhz = true; raw->cpu_ll_mhz = 1638;
	raw->has_cpu_l_mhz  = true; raw->cpu_l_mhz  = 2340;
	raw->has_cci_mhz    = true; raw->cci_mhz    = 988;
	raw->has_mali_mhz   = true; raw->mali_mhz   = 900;

	raw->has_temp_mc       = true; raw->temp_mc       = 41200;
	raw->has_gpu_temp_mc   = true; raw->gpu_temp_mc   = 39500;
	raw->has_thermal_level = true; raw->thermal_level = 0;
	raw->has_vproc_mv      = true; raw->vproc_mv      = 1050;

	raw->has_mali    = true; raw->mali_stage = 6u;
	raw->has_mali_id = true; raw->mali_id    = 0x08802000u;

	raw->has_emmc = true;
	pro7_strlcpy(raw->emmc,
	    "meizu-emmc: part=userdata mode=ro+ramcow xfer=dma rd=1420(68MB) wr=0(0MB) cow_dirty=12 err=0 retry=0",
	    sizeof(raw->emmc));

	raw->has_wifi = true;
	pro7_strlcpy(raw->wifi,
	    "enabled=1 target_step=12 done_step=12 consys_id=0x6757 wcir_id=0x6625 drv_own=1 fw_up=1 bss=3 status=0",
	    sizeof(raw->wifi));

	raw->has_sensors = true;
	pro7_strlcpy(raw->sensors,
	    "en=1 flip_wake=1 hz=50 caps=0x7f imu=1(0xae) als=0xe0 prox=1(0x15) mag=1(0x09) a=0,0,9807 g=0,0,0 lux=245000 ps=0 hall=0 orient=1 flip=0 rear_wake=0 seq=128",
	    sizeof(raw->sensors));

	raw->has_mback = true;
	pro7_strlcpy(raw->mback,
	    "cap=1 phys=1 tap=back long=siri state=0 probe=1 vid=0x47 back=4 home=2 glitch=0 stuck=0",
	    sizeof(raw->mback));

	raw->has_audio_route = true;
	pro7_strlcpy(raw->audio_route, "route=hp_cs43130 dac=1 rate=48000 fmt=s16le err=0",
	             sizeof(raw->audio_route));

	raw->has_fb_stats = true;
	pro7_strlcpy(raw->fb_stats, "w=1080 h=1920 stride=4352 flips=3600 vsync=60 bl=180 err=0",
	             sizeof(raw->fb_stats));

	raw->dev_rear_fb        = true;
	raw->dev_rear_touch     = true;
	raw->dev_sensors        = true;
	raw->dev_hakios_sensors = true;
	raw->dev_hakios_touch   = true;
	raw->dev_hakios_audio   = true;
	raw->dev_hakios_mic     = true;
	raw->dev_hakios_camera  = false;
	raw->dev_hakios_torch   = false;
	raw->dev_emmc0          = true;

	raw->iokit_loaded              = true;
	raw->redwood_mali_service      = true;
	raw->redwood_mali_get_param_ok = true;
	raw->redwood_mali_gpu_id       = 0x0880ULL;
	raw->redwood_mali_gpu_rev      = 0x0010ULL;
	raw->redwood_mali_shader_mask  = 0x0003ULL;

	raw->osmesa_loaded            = true;
	raw->osmesa_has_rwa_finish    = true;
	raw->osmesa_has_gl_get_string = true;

	raw->ruca_dylib_exists           = true;
	raw->ruca_inject_conf_scoped     = true;
	raw->ruca_global_truststore_clean = true;

	raw->proc_scan_ok         = true;
	raw->proc_springboard     = true;
	raw->proc_backboardd      = true;
	raw->proc_mediaserverd    = true;
	raw->proc_mediaremoted    = true;
	raw->proc_sweetd          = true;
	raw->proc_meizu_rear_iosd = true;
	raw->launchd_running_hogs = 0u;
}

#ifdef __cplusplus
}
#endif

#endif /* PRO7_DIAG_CTL_LOGIC_H */
