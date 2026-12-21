/*
 * mtk_pro7_a53_sched_jetsam_logic.h
 *
 * Pure freestanding C11 logic for Meizu PRO 7 (MT6757CD / Helio P25, 8x Cortex-A53,
 * 4 GB LPDDR4X, ARM Mali-T880 MP2) iOS 16.5 Fluency, Jetsam & Strict RUCA/Outdoor Policy:
 *   1. Asymmetric Cortex-A53 Cluster Policy:
 *        - Cluster LL (cpu 0..3, MPIDR 0x000..0x003, up to 1.638 GHz): background/eco
 *        - Cluster L  (cpu 4..7, MPIDR 0x100..0x103, up to 2.340 GHz): UI/media/FG + burst
 *   2. 4 GB LPDDR4X Jetsam Band & 16 KB Page Budget Calculator (OOM-panic prevention)
 *   3. CoreAnimation Gaussian Blur Clamp (<= 8.0 radius + 1/4-res area downsample)
 *   4. Lock-free Fixed-Bucket Frame-Time p50/p95/p99 ms Histogram Tracker
 *   5. Backported F46-01 Strict Russian CA (mode=2, RU-only) & F45-10 Outdoor Wi-Fi
 *      Fail-CLOSED / LTE Failover Policy Engine
 *
 * Freestanding C11 / XNU-8796 (-DKERNEL) / Objective-C ARC / Host ASan+UBSan safe.
 * Zero heap allocations, zero external libc dependencies, zero secrets.
 *
 * Strictly opt-in: meizu_a53_tune=0 (default) produces ZERO overhead on vayu/QEMU.
 */

#ifndef _MTK_PRO7_A53_SCHED_JETSAM_LOGIC_H_
#define _MTK_PRO7_A53_SCHED_JETSAM_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 0. Freestanding String & Boot-Arg Helpers
 * ============================================================================ */

static inline size_t
pro7_strlen(const char *s)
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
pro7_mem_eq(const char *a, const char *b, size_t n)
{
	for (size_t i = 0U; i < n; i++) {
		if (a[i] != b[i]) {
			return false;
		}
	}
	return true;
}

static inline bool
pro7_streq(const char *a, const char *b)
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

static inline char
pro7_tolower(char c)
{
	if (c >= 'A' && c <= 'Z') {
		return (char)(c + ('a' - 'A'));
	}
	return c;
}

static inline bool
pro7_streq_ci(const char *a, const char *b)
{
	size_t i = 0U;
	if (a == NULL || b == NULL) {
		return false;
	}
	while (a[i] != '\0' && b[i] != '\0') {
		if (pro7_tolower(a[i]) != pro7_tolower(b[i])) {
			return false;
		}
		i++;
	}
	return a[i] == b[i];
}

static inline bool
pro7_is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static inline bool
pro7_is_kv_delim(char c)
{
	return c == '\0' || pro7_is_space(c) || c == ',' || c == ';' || c == ')';
}

/*
 * Last-wins boot-arg parser matching XNU PE_parse_boot_argn semantics.
 * Returns true if `name=VALUE` was found (writing VALUE to `*out_val`), false otherwise.
 */
static inline bool
pro7_parse_bootarg_u32(const char *bootargs, const char *name, uint32_t *out_val)
{
	size_t nlen;
	const char *p;
	bool found = false;
	uint32_t result = 0U;

	if (bootargs == NULL || name == NULL) {
		return false;
	}
	nlen = pro7_strlen(name);
	if (nlen == 0U) {
		return false;
	}
	p = bootargs;
	while (*p != '\0') {
		const char *e;
		size_t tlen;
		while (pro7_is_space(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		e = p;
		while (*e != '\0' && !pro7_is_space(*e)) {
			e++;
		}
		tlen = (size_t)(e - p);
		if (tlen > nlen + 1U && pro7_mem_eq(p, name, nlen) && p[nlen] == '=') {
			const char *q = p + nlen + 1U;
			uint32_t v = 0U;
			bool any_digit = false;
			bool overflow = false;
			while (q < e && *q >= '0' && *q <= '9') {
				uint32_t d = (uint32_t)(*q - '0');
				if (v > (0xFFFFFFFFU - d) / 10U) {
					overflow = true;
					break;
				}
				v = v * 10U + d;
				any_digit = true;
				q++;
			}
			if (any_digit && !overflow && q == e) {
				result = v;
				found = true;
			}
		}
		p = e;
	}
	if (found && out_val != NULL) {
		*out_val = result;
	}
	return found;
}

/* ============================================================================
 * 1. Asymmetric Cortex-A53 Cluster Policy (MT6757CD: LL 1.638 vs L 2.340 GHz)
 * ============================================================================ */

#define PRO7_CPU_COUNT                  8U
#define PRO7_CLUSTER_LL_CPU_MASK        0x0FU   /* cpu 0..3, MPIDR 0x000..0x003 */
#define PRO7_CLUSTER_L_CPU_MASK         0xF0U   /* cpu 4..7, MPIDR 0x100..0x103 */
#define PRO7_ALL_CPU_MASK               0xFFU

#define PRO7_CLUSTER_LL_MAX_MHZ         1638U
#define PRO7_CLUSTER_L_MAX_MHZ          2340U
#define PRO7_CLUSTER_L_BURST_UI_MS      250U
#define PRO7_CLUSTER_L_BURST_MEDIA_MS   150U
#define PRO7_BURST_MIN_INTERVAL_MS      40U

typedef enum {
	PRO7_TIER_BYPASS            = 0,  /* meizu_a53_tune=0: 0 overhead pass-through */
	PRO7_TIER_CLUSTER_L_HIGH    = 1,  /* cpu 4..7 @ 2.340 GHz + cpufreq boost */
	PRO7_TIER_CLUSTER_BALANCED  = 2,  /* essential IPC daemons (no forced boost) */
	PRO7_TIER_CLUSTER_LL_ECO    = 3   /* cpu 0..3 @ 1.638 GHz, zero burst */
} pro7_sched_tier_t;

typedef enum {
	PRO7_QOS_DEFAULT            = 0,
	PRO7_QOS_BACKGROUND         = 1,
	PRO7_QOS_UTILITY            = 2,
	PRO7_QOS_USER_INITIATED     = 3,
	PRO7_QOS_USER_INTERACTIVE   = 4
} pro7_qos_hint_t;

typedef struct {
	pro7_sched_tier_t tier;
	uint32_t          preferred_cpu_mask;
	uint32_t          fallback_cpu_mask;
	uint32_t          burst_duration_ms;
	pro7_qos_hint_t   qos_hint;
	bool              trigger_cpufreq_boost;
} pro7_sched_decision_t;

typedef struct {
	uint64_t last_boost_ms;
	uint64_t boost_until_ms;
	uint32_t total_boosts;
	uint32_t suppressed_rate;
	uint32_t suppressed_thermal;
	uint32_t suppressed_display_off;
} pro7_burst_limiter_t;

static inline bool
pro7_is_critical_ui_process(const char *name)
{
	static const char *const kUiProcs[] = {
		"SpringBoard",
		"backboardd",
		"Camera",
		"MobileSafari",
		"AppStore",
		"Preferences",
		"MobilePhone",
		"MobileSMS",
		"MobileMail",
		"MobileSlideShow",
		"Music",
		"Files",
		"MobileNotes",
		"PosterBoard",
		"PaperBoard"
	};
	for (size_t i = 0U; i < sizeof(kUiProcs) / sizeof(kUiProcs[0]); i++) {
		if (pro7_streq(name, kUiProcs[i])) {
			return true;
		}
	}
	return false;
}

static inline bool
pro7_is_critical_media_process(const char *name)
{
	static const char *const kMediaProcs[] = {
		"mediaserverd",
		"mediaremoted",
		"meizu_rear_iosd",
		"cameracaptured",
		"audiomxd",
		"coreaudiod",
		"replayd"
	};
	for (size_t i = 0U; i < sizeof(kMediaProcs) / sizeof(kMediaProcs[0]); i++) {
		if (pro7_streq(name, kMediaProcs[i])) {
			return true;
		}
	}
	return false;
}

static inline bool
pro7_is_balanced_system_daemon(const char *name)
{
	static const char *const kSysProcs[] = {
		"launchd",
		"runningboardd",
		"assertiond",
		"cfprefsd",
		"notifyd",
		"securityd",
		"trustd",
		"keybagd",
		"wifid",
		"configd",
		"mDNSResponder",
		"mDNSResponderHelper",
		"bluetoothd",
		"sharingd",
		"rapportd",
		"CommCenter",
		"sweetd",
		"ctshimd",
		"apphangd",
		"vayu_lockdown_bridge",
		"vayu_biod",
		"biometrickitd",
		"containermanagerd",
		"containermanagerd_system",
		"lsd",
		"installd",
		"nsurlsessiond",
		"appstored",
		"itunesstored",
		"fairplayd.H2",
		"mobileactivationd",
		"akd",
		"sapd",
		"logd",
		"syslogd",
		"distnoted",
		"lockdownd",
		"usbmuxd",
		"afcd",
		"powerd",
		"sleepd"
	};
	for (size_t i = 0U; i < sizeof(kSysProcs) / sizeof(kSysProcs[0]); i++) {
		if (pro7_streq(name, kSysProcs[i])) {
			return true;
		}
	}
	return false;
}

static inline bool
pro7_is_background_eco_daemon(const char *name)
{
	static const char *const kEcoProcs[] = {
		"fileindexerd",
		"corespotlightd",
		"searchd",
		"spotlightknowledged",
		"linkd",
		"photoanalysisd",
		"mediaanalysisd",
		"aned",
		"intelligenceplatformd",
		"modelmanagerd",
		"cloudd",
		"icloudmailagent",
		"parsec-fbf",
		"osanalyticshelper",
		"awdd",
		"symptomsd",
		"ReportCrash",
		"assistantd",
		"siriknowledged",
		"suggestd",
		"proactived",
		"proactiveeventtrackerd",
		"triald",
		"tipsd",
		"duetexpertd",
		"coreduetd",
		"biomed",
		"biomeagent",
		"routined",
		"fitcored",
		"homed",
		"mobileassetd",
		"assetsd",
		"photolibraryd",
		"chronod",
		"net_test"
	};
	for (size_t i = 0U; i < sizeof(kEcoProcs) / sizeof(kEcoProcs[0]); i++) {
		if (pro7_streq(name, kEcoProcs[i])) {
			return true;
		}
	}
	return false;
}

/*
 * Classify a process into MT6757CD Cluster L (2.340 GHz) vs Balanced vs Cluster LL (1.638 GHz).
 * When `tune_enabled == false`, immediately returns PRO7_TIER_BYPASS (zero overhead).
 */
static inline pro7_sched_decision_t
pro7_classify_process(bool tune_enabled, const char *proc_name,
    bool is_foreground, uint32_t custom_ui_boost_ms)
{
	pro7_sched_decision_t dec;
	uint32_t ui_boost = (custom_ui_boost_ms > 0U && custom_ui_boost_ms <= 1000U)
	                    ? custom_ui_boost_ms
	                    : PRO7_CLUSTER_L_BURST_UI_MS;

	dec.tier = PRO7_TIER_BYPASS;
	dec.preferred_cpu_mask = PRO7_ALL_CPU_MASK;
	dec.fallback_cpu_mask = PRO7_ALL_CPU_MASK;
	dec.burst_duration_ms = 0U;
	dec.qos_hint = PRO7_QOS_DEFAULT;
	dec.trigger_cpufreq_boost = false;

	if (!tune_enabled || proc_name == NULL || proc_name[0] == '\0') {
		return dec;
	}

	if (pro7_is_critical_ui_process(proc_name)) {
		dec.tier = PRO7_TIER_CLUSTER_L_HIGH;
		dec.preferred_cpu_mask = PRO7_CLUSTER_L_CPU_MASK;
		dec.fallback_cpu_mask = PRO7_ALL_CPU_MASK;
		dec.burst_duration_ms = ui_boost;
		dec.qos_hint = PRO7_QOS_USER_INTERACTIVE;
		dec.trigger_cpufreq_boost = true;
		return dec;
	}

	if (pro7_is_critical_media_process(proc_name)) {
		dec.tier = PRO7_TIER_CLUSTER_L_HIGH;
		dec.preferred_cpu_mask = PRO7_CLUSTER_L_CPU_MASK;
		dec.fallback_cpu_mask = PRO7_ALL_CPU_MASK;
		dec.burst_duration_ms = PRO7_CLUSTER_L_BURST_MEDIA_MS;
		dec.qos_hint = PRO7_QOS_USER_INTERACTIVE;
		dec.trigger_cpufreq_boost = true;
		return dec;
	}

	if (pro7_is_background_eco_daemon(proc_name)) {
		dec.tier = PRO7_TIER_CLUSTER_LL_ECO;
		dec.preferred_cpu_mask = PRO7_CLUSTER_LL_CPU_MASK;
		dec.fallback_cpu_mask = PRO7_CLUSTER_LL_CPU_MASK;
		dec.burst_duration_ms = 0U;
		dec.qos_hint = PRO7_QOS_BACKGROUND;
		dec.trigger_cpufreq_boost = false;
		return dec;
	}

	if (is_foreground) {
		/* Active foreground 3rd-party apps (banks, Safari tabs, messengers) get Cluster L */
		dec.tier = PRO7_TIER_CLUSTER_L_HIGH;
		dec.preferred_cpu_mask = PRO7_CLUSTER_L_CPU_MASK;
		dec.fallback_cpu_mask = PRO7_ALL_CPU_MASK;
		dec.burst_duration_ms = ui_boost;
		dec.qos_hint = PRO7_QOS_USER_INTERACTIVE;
		dec.trigger_cpufreq_boost = true;
		return dec;
	}

	if (pro7_is_balanced_system_daemon(proc_name)) {
		dec.tier = PRO7_TIER_CLUSTER_BALANCED;
		dec.preferred_cpu_mask = PRO7_ALL_CPU_MASK;
		dec.fallback_cpu_mask = PRO7_ALL_CPU_MASK;
		dec.burst_duration_ms = 0U;
		dec.qos_hint = PRO7_QOS_USER_INITIATED;
		dec.trigger_cpufreq_boost = false;
		return dec;
	}

	/* Default unknown background daemon/cached app -> Cluster LL eco (never steals Cluster L) */
	dec.tier = PRO7_TIER_CLUSTER_LL_ECO;
	dec.preferred_cpu_mask = PRO7_CLUSTER_LL_CPU_MASK;
	dec.fallback_cpu_mask = PRO7_ALL_CPU_MASK;
	dec.burst_duration_ms = 0U;
	dec.qos_hint = PRO7_QOS_UTILITY;
	dec.trigger_cpufreq_boost = false;
	return dec;
}

static inline void
pro7_burst_limiter_init(pro7_burst_limiter_t *bl)
{
	if (bl == NULL) {
		return;
	}
	bl->last_boost_ms = 0ULL;
	bl->boost_until_ms = 0ULL;
	bl->total_boosts = 0U;
	bl->suppressed_rate = 0U;
	bl->suppressed_thermal = 0U;
	bl->suppressed_display_off = 0U;
}

/*
 * Decide whether to invoke meizu_pro7_cpufreq_boost(duration_ms).
 * Strictly suppressed when tune_enabled == false, display_off == true,
 * thermal_stage >= 2 (>= 80 C), tier != CLUSTER_L_HIGH, or rate-limited (< 40 ms).
 */
static inline uint32_t
pro7_burst_limiter_eval(bool tune_enabled, pro7_burst_limiter_t *bl,
    const pro7_sched_decision_t *dec, uint64_t now_ms,
    uint32_t thermal_stage, bool display_off)
{
	if (!tune_enabled || bl == NULL || dec == NULL) {
		return 0U;
	}
	if (!dec->trigger_cpufreq_boost || dec->tier != PRO7_TIER_CLUSTER_L_HIGH ||
	    dec->burst_duration_ms == 0U) {
		return 0U;
	}
	if (display_off) {
		bl->suppressed_display_off++;
		return 0U;
	}
	if (thermal_stage >= 2U) {
		bl->suppressed_thermal++;
		return 0U;
	}
	if (bl->total_boosts > 0U && now_ms >= bl->last_boost_ms &&
	    (now_ms - bl->last_boost_ms) < (uint64_t)PRO7_BURST_MIN_INTERVAL_MS) {
		bl->suppressed_rate++;
		return 0U;
	}
	bl->last_boost_ms = now_ms;
	if (now_ms + (uint64_t)dec->burst_duration_ms > bl->boost_until_ms) {
		bl->boost_until_ms = now_ms + (uint64_t)dec->burst_duration_ms;
	}
	bl->total_boosts++;
	return dec->burst_duration_ms;
}

/* ============================================================================
 * 2. 4 GB LPDDR4X Jetsam Band & 16 KB Page Budget Calculator
 * ============================================================================ */

#define PRO7_PAGE_SIZE_BYTES            16384U  /* XNU ARM64 16 KB page */
#define PRO7_PAGES_PER_MB               64U     /* 1048576 / 16384 = 64 pages/MiB */
#define PRO7_RAM_4GB_MB                 4096U

/* Exact 4 GB LPDDR4X MiB budgets for Meizu PRO 7 */
#define PRO7_JETSAM_SB_MB               384U    /* SpringBoard pinned critical */
#define PRO7_JETSAM_BB_MB               256U    /* backboardd pinned critical */
#define PRO7_JETSAM_FG_APP_MB           768U    /* Active foreground app */
#define PRO7_JETSAM_BG_CACHED_MB        128U    /* Background cached app */
#define PRO7_JETSAM_IDLE_MIN_MB         32U     /* Eco / low-priority idle daemon */
#define PRO7_JETSAM_IDLE_MAX_MB         48U     /* Essential idle daemon */
#define PRO7_JETSAM_EMERG_FREE_MB       192U    /* Emergency free-page watermark */

/* XNU Jetsam priority bands (matching bsd/sys/kern_memorystatus.h) */
#define PRO7_JETSAM_PRIO_IDLE           0
#define PRO7_JETSAM_PRIO_BACKGROUND     30
#define PRO7_JETSAM_PRIO_FOREGROUND     100
#define PRO7_JETSAM_PRIO_CRITICAL_SYS   150
#define PRO7_JETSAM_PRIO_PINNED_CRIT    190

typedef enum {
	PRO7_MEM_PRESSURE_NORMAL            = 0,
	PRO7_MEM_PRESSURE_WARN_TRIM_IDLE    = 1,
	PRO7_MEM_PRESSURE_CRITICAL_EVICT_BG = 2,
	PRO7_MEM_PRESSURE_EMERGENCY_PINNED  = 3
} pro7_mem_pressure_t;

typedef struct {
	uint32_t total_ram_mb;
	uint32_t total_pages;

	uint32_t kernel_wired_mb;
	uint32_t kernel_wired_pages;

	uint32_t springboard_mb;
	uint32_t springboard_pages;

	uint32_t backboardd_mb;
	uint32_t backboardd_pages;

	uint32_t system_daemons_mb;
	uint32_t system_daemons_pages;

	uint32_t fg_app_mb;
	uint32_t fg_app_pages;

	uint32_t bg_cached_app_mb;
	uint32_t bg_cached_app_pages;

	uint32_t idle_daemon_min_mb;
	uint32_t idle_daemon_min_pages;
	uint32_t idle_daemon_max_mb;
	uint32_t idle_daemon_max_pages;

	uint32_t emergency_free_mb;
	uint32_t emergency_free_pages;

	uint32_t warn_free_pages;
	uint32_t critical_free_pages;

	uint32_t fixed_and_fg_subtotal_mb;
	uint32_t bg_and_idle_pool_mb;
	uint32_t max_bg_cached_slots;
	bool     valid;
} pro7_jetsam_budget_t;

typedef struct {
	uint32_t limit_mb;
	uint32_t limit_pages;
	int      priority_band;
	bool     pinned_critical;
} pro7_jetsam_proc_limit_t;

static inline uint32_t
pro7_mb_to_pages(uint32_t mb)
{
	return mb * PRO7_PAGES_PER_MB;
}

static inline bool
pro7_jetsam_compute_budget(uint32_t total_ram_mb, bool emmc_root,
    uint32_t cow_mb, pro7_jetsam_budget_t *out)
{
	uint32_t kernel_wired_mb;
	uint32_t sys_daemons_mb;
	uint32_t sb_mb, bb_mb, fg_mb, bg_mb, idle_min_mb, idle_max_mb, emerg_mb;
	uint32_t subtotal_mb;

	if (out == NULL) {
		return false;
	}
	if (total_ram_mb < 2048U || total_ram_mb > 16384U) {
		out->valid = false;
		return false;
	}
	if (cow_mb > 512U) {
		cow_mb = 512U;
	}

	/*
	 * With emmc_root=1 (PRO 7 standard daily profile), XNU wires ~89 MB + COW (64 MB) +
	 * 24 MB DSI0/DSI1 VRAM + 79 MB driver/zone overhead = 256 MB total kernel reserve.
	 * Without emmc_root (RAM-only bring-up), ramdisk wires up to 1536 MB on 4 GB.
	 */
	if (emmc_root) {
		kernel_wired_mb = 192U + cow_mb; /* 256 MB when cow_mb == 64 */
	} else {
		kernel_wired_mb = 1536U;
	}

	sb_mb       = PRO7_JETSAM_SB_MB;         /* 384 MB */
	bb_mb       = PRO7_JETSAM_BB_MB;         /* 256 MB */
	fg_mb       = PRO7_JETSAM_FG_APP_MB;     /* 768 MB */
	bg_mb       = PRO7_JETSAM_BG_CACHED_MB;  /* 128 MB */
	idle_min_mb = PRO7_JETSAM_IDLE_MIN_MB;   /*  32 MB */
	idle_max_mb = PRO7_JETSAM_IDLE_MAX_MB;   /*  48 MB */
	emerg_mb    = PRO7_JETSAM_EMERG_FREE_MB; /* 192 MB */
	sys_daemons_mb = 384U;                   /* mediaserverd + core iOS daemons */

	/* Graceful scale-down ONLY if RAM < 4096 MB or ramdisk mode exceeds total */
	subtotal_mb = kernel_wired_mb + sb_mb + bb_mb + sys_daemons_mb + fg_mb + emerg_mb;
	if (subtotal_mb > total_ram_mb) {
		/* Keep pinned critical + emergency watermark intact; trim fg/sys proportionally */
		if (total_ram_mb < kernel_wired_mb + sb_mb + bb_mb + emerg_mb + 256U) {
			out->valid = false;
			return false;
		}
		uint32_t avail = total_ram_mb - (kernel_wired_mb + sb_mb + bb_mb + emerg_mb);
		sys_daemons_mb = avail / 3U;
		fg_mb = avail - sys_daemons_mb;
		if (fg_mb > PRO7_JETSAM_FG_APP_MB) {
			fg_mb = PRO7_JETSAM_FG_APP_MB;
		}
		subtotal_mb = kernel_wired_mb + sb_mb + bb_mb + sys_daemons_mb + fg_mb + emerg_mb;
	}

	out->total_ram_mb             = total_ram_mb;
	out->total_pages              = pro7_mb_to_pages(total_ram_mb);
	out->kernel_wired_mb          = kernel_wired_mb;
	out->kernel_wired_pages       = pro7_mb_to_pages(kernel_wired_mb);
	out->springboard_mb           = sb_mb;
	out->springboard_pages        = pro7_mb_to_pages(sb_mb);
	out->backboardd_mb            = bb_mb;
	out->backboardd_pages         = pro7_mb_to_pages(bb_mb);
	out->system_daemons_mb        = sys_daemons_mb;
	out->system_daemons_pages     = pro7_mb_to_pages(sys_daemons_mb);
	out->fg_app_mb                = fg_mb;
	out->fg_app_pages             = pro7_mb_to_pages(fg_mb);
	out->bg_cached_app_mb         = bg_mb;
	out->bg_cached_app_pages      = pro7_mb_to_pages(bg_mb);
	out->idle_daemon_min_mb       = idle_min_mb;
	out->idle_daemon_min_pages    = pro7_mb_to_pages(idle_min_mb);
	out->idle_daemon_max_mb       = idle_max_mb;
	out->idle_daemon_max_pages    = pro7_mb_to_pages(idle_max_mb);
	out->emergency_free_mb        = emerg_mb;
	out->emergency_free_pages     = pro7_mb_to_pages(emerg_mb);
	/* Warning threshold = 2x emergency watermark (384 MB), critical = 1.25x (240 MB) */
	out->warn_free_pages          = pro7_mb_to_pages(emerg_mb * 2U);
	out->critical_free_pages      = pro7_mb_to_pages(emerg_mb + (emerg_mb / 4U));
	out->fixed_and_fg_subtotal_mb = subtotal_mb;
	out->bg_and_idle_pool_mb      = total_ram_mb - subtotal_mb;
	out->max_bg_cached_slots      = (bg_mb > 0U) ? (out->bg_and_idle_pool_mb / bg_mb) : 0U;
	out->valid                    = (subtotal_mb <= total_ram_mb);
	return out->valid;
}

static inline bool
pro7_jetsam_lookup_process(const pro7_jetsam_budget_t *b, const char *proc_name,
    bool is_foreground, pro7_jetsam_proc_limit_t *out)
{
	if (b == NULL || !b->valid || proc_name == NULL || proc_name[0] == '\0' || out == NULL) {
		return false;
	}
	if (pro7_streq(proc_name, "SpringBoard")) {
		out->limit_mb        = b->springboard_mb;
		out->limit_pages     = b->springboard_pages;
		out->priority_band   = PRO7_JETSAM_PRIO_PINNED_CRIT;
		out->pinned_critical = true;
		return true;
	}
	if (pro7_streq(proc_name, "backboardd")) {
		out->limit_mb        = b->backboardd_mb;
		out->limit_pages     = b->backboardd_pages;
		out->priority_band   = PRO7_JETSAM_PRIO_PINNED_CRIT;
		out->pinned_critical = true;
		return true;
	}
	if (pro7_is_critical_media_process(proc_name)) {
		out->limit_mb        = b->bg_cached_app_mb; /* 128 MB for mediaserverd/rear_iosd */
		out->limit_pages     = b->bg_cached_app_pages;
		out->priority_band   = PRO7_JETSAM_PRIO_CRITICAL_SYS;
		out->pinned_critical = false;
		return true;
	}
	if (is_foreground || pro7_is_critical_ui_process(proc_name)) {
		out->limit_mb        = b->fg_app_mb;
		out->limit_pages     = b->fg_app_pages;
		out->priority_band   = PRO7_JETSAM_PRIO_FOREGROUND;
		out->pinned_critical = false;
		return true;
	}
	if (pro7_is_balanced_system_daemon(proc_name)) {
		out->limit_mb        = b->idle_daemon_max_mb; /* 48 MB essential idle daemon */
		out->limit_pages     = b->idle_daemon_max_pages;
		out->priority_band   = PRO7_JETSAM_PRIO_CRITICAL_SYS;
		out->pinned_critical = false;
		return true;
	}
	if (pro7_is_background_eco_daemon(proc_name)) {
		out->limit_mb        = b->idle_daemon_min_mb; /* 32 MB eco/idle daemon */
		out->limit_pages     = b->idle_daemon_min_pages;
		out->priority_band   = PRO7_JETSAM_PRIO_IDLE;
		out->pinned_critical = false;
		return true;
	}
	/* Background cached application */
	out->limit_mb        = b->bg_cached_app_mb;
	out->limit_pages     = b->bg_cached_app_pages;
	out->priority_band   = PRO7_JETSAM_PRIO_BACKGROUND;
	out->pinned_critical = false;
	return true;
}

static inline pro7_mem_pressure_t
pro7_jetsam_eval_pressure(const pro7_jetsam_budget_t *b, uint32_t free_pages)
{
	if (b == NULL || !b->valid) {
		return PRO7_MEM_PRESSURE_NORMAL;
	}
	if (free_pages <= b->emergency_free_pages) {
		return PRO7_MEM_PRESSURE_EMERGENCY_PINNED;
	}
	if (free_pages <= b->critical_free_pages) {
		return PRO7_MEM_PRESSURE_CRITICAL_EVICT_BG;
	}
	if (free_pages <= b->warn_free_pages) {
		return PRO7_MEM_PRESSURE_WARN_TRIM_IDLE;
	}
	return PRO7_MEM_PRESSURE_NORMAL;
}

/*
 * Determine if a process at `priority_band` / `pinned_critical` may be Jetsam-evicted
 * under `pressure`. Pinned critical processes (SpringBoard, backboardd) are NEVER evicted.
 */
static inline bool
pro7_jetsam_may_evict(pro7_mem_pressure_t pressure, int priority_band, bool pinned_critical)
{
	if (pinned_critical || priority_band >= PRO7_JETSAM_PRIO_PINNED_CRIT) {
		return false;
	}
	if (pressure == PRO7_MEM_PRESSURE_NORMAL) {
		return false;
	}
	if (pressure == PRO7_MEM_PRESSURE_WARN_TRIM_IDLE) {
		return priority_band <= PRO7_JETSAM_PRIO_IDLE;
	}
	if (pressure == PRO7_MEM_PRESSURE_CRITICAL_EVICT_BG) {
		return priority_band <= PRO7_JETSAM_PRIO_BACKGROUND;
	}
	/* EMERGENCY_PINNED: evict everything below PINNED_CRIT (incl. non-pinned BG/FG) to prevent kernel OOM panic */
	return priority_band < PRO7_JETSAM_PRIO_PINNED_CRIT;
}

/* ============================================================================
 * 3. CoreAnimation Gaussian Blur Clamp & 1/4-Res Downsample Math
 * ============================================================================ */

#define PRO7_BLUR_MAX_RADIUS_X100       800U    /* 8.00 px max Gaussian blur radius */
#define PRO7_BLUR_QUARTER_RES_SCALE_X100 50U    /* 0.50 linear => 0.5*0.5 = 0.25 (1/4-res area, 4x fillrate cut) */

typedef struct {
	double   out_radius;
	double   out_backdrop_scale;
	uint32_t area_reduction_x100;     /* e.g. 400 = 4.00x fewer pixels shaded */
	uint32_t total_fillrate_gain_x100;/* area_reduction * tap_reduction */
	bool     radius_clamped;
	bool     scale_clamped;
	bool     use_low_quality_hint;
} pro7_blur_decision_t;

static inline bool
pro7_double_is_finite_nonneg(double v)
{
	return (v == v) && (v >= 0.0) && (v <= 10000.0);
}

static inline pro7_blur_decision_t
pro7_blur_clamp_params(bool fast_blur_en, double req_radius, double req_scale)
{
	pro7_blur_decision_t d;
	double clean_r = pro7_double_is_finite_nonneg(req_radius) ? req_radius : 0.0;
	double clean_s = (pro7_double_is_finite_nonneg(req_scale) && req_scale > 0.0)
	                 ? req_scale
	                 : 1.0;

	d.out_radius = clean_r;
	d.out_backdrop_scale = clean_s;
	d.area_reduction_x100 = 100U;
	d.total_fillrate_gain_x100 = 100U;
	d.radius_clamped = false;
	d.scale_clamped = false;
	d.use_low_quality_hint = false;

	if (!fast_blur_en) {
		return d;
	}

	if (clean_r > 8.0) {
		d.out_radius = 8.0;
		d.radius_clamped = true;
	}
	/* 0.5 linear scale = 0.25 pixel area (1/4-res downsample), never upscale smaller values */
	if (clean_s > 0.5) {
		d.out_backdrop_scale = 0.5;
		d.scale_clamped = true;
	}
	d.use_low_quality_hint = true;

	{
		double area_gain = (clean_s * clean_s) / (d.out_backdrop_scale * d.out_backdrop_scale);
		double tap_gain = (d.out_radius > 0.0 && clean_r > d.out_radius)
		                  ? (clean_r / d.out_radius)
		                  : 1.0;
		double total_gain = area_gain * tap_gain;
		if (area_gain > 1000.0) area_gain = 1000.0;
		if (total_gain > 10000.0) total_gain = 10000.0;
		d.area_reduction_x100 = (uint32_t)(area_gain * 100.0 + 0.5);
		d.total_fillrate_gain_x100 = (uint32_t)(total_gain * 100.0 + 0.5);
	}
	return d;
}

/* ============================================================================
 * 4. Fixed-Bucket Frame-Time p50 / p95 / p99 ms Histogram Tracker
 * ============================================================================ */

#define PRO7_FRAME_HIST_BUCKETS         128U    /* 0.0..63.5 ms in 0.5 ms (500 us) steps */
#define PRO7_FRAME_HIST_STEP_US         500U
#define PRO7_FRAME_JANK_US              16667U  /* > 60 Hz budget */
#define PRO7_FRAME_SEVERE_JANK_US       33333U  /* > 30 Hz budget (dropped >= 2 frames) */

typedef struct {
	uint32_t buckets[PRO7_FRAME_HIST_BUCKETS];
	uint64_t total_frames;
	uint64_t total_us;
	uint32_t min_us;
	uint32_t max_us;
	uint32_t jank_frames;
	uint32_t severe_jank_frames;
} pro7_frame_hist_t;

typedef struct {
	uint64_t frames;
	uint32_t p50_ms_x10;
	uint32_t p95_ms_x10;
	uint32_t p99_ms_x10;
	uint32_t avg_ms_x10;
	uint32_t est_fps_x10;
	uint32_t jank_pct_x10;
	uint32_t severe_jank_frames;
} pro7_frame_summary_t;

static inline void
pro7_frame_hist_reset(pro7_frame_hist_t *h)
{
	if (h == NULL) {
		return;
	}
	for (uint32_t i = 0U; i < PRO7_FRAME_HIST_BUCKETS; i++) {
		h->buckets[i] = 0U;
	}
	h->total_frames = 0ULL;
	h->total_us = 0ULL;
	h->min_us = 0xFFFFFFFFU;
	h->max_us = 0U;
	h->jank_frames = 0U;
	h->severe_jank_frames = 0U;
}

static inline void
pro7_frame_hist_record_us(pro7_frame_hist_t *h, uint32_t frame_us)
{
	uint32_t idx;
	if (h == NULL) {
		return;
	}
	/* Guard against absurd pause gaps (e.g. screen sleep > 500 ms) */
	if (frame_us > 500000U) {
		frame_us = 500000U;
	}
	idx = frame_us / PRO7_FRAME_HIST_STEP_US;
	if (idx >= PRO7_FRAME_HIST_BUCKETS) {
		idx = PRO7_FRAME_HIST_BUCKETS - 1U;
	}
	h->buckets[idx]++;
	h->total_frames++;
	h->total_us += (uint64_t)frame_us;
	if (frame_us < h->min_us) {
		h->min_us = frame_us;
	}
	if (frame_us > h->max_us) {
		h->max_us = frame_us;
	}
	if (frame_us > PRO7_FRAME_JANK_US) {
		h->jank_frames++;
	}
	if (frame_us > PRO7_FRAME_SEVERE_JANK_US) {
		h->severe_jank_frames++;
	}
}

/*
 * Returns the requested percentile (1..100) in tenths of a millisecond (e.g., 165 = 16.5 ms).
 */
static inline uint32_t
pro7_frame_hist_percentile_ms_x10(const pro7_frame_hist_t *h, uint32_t pct)
{
	uint64_t target;
	uint64_t acc = 0ULL;

	if (h == NULL || h->total_frames == 0ULL) {
		return 0U;
	}
	if (pct == 0U) {
		pct = 1U;
	}
	if (pct > 100U) {
		pct = 100U;
	}
	/* Ceiling rank: (total_frames * pct + 99) / 100 */
	target = (h->total_frames * (uint64_t)pct + 99ULL) / 100ULL;
	if (target == 0ULL) {
		target = 1ULL;
	}
	for (uint32_t i = 0U; i < PRO7_FRAME_HIST_BUCKETS; i++) {
		acc += (uint64_t)h->buckets[i];
		if (acc >= target) {
			/* Bucket i spans [i*0.5 ms, (i+1)*0.5 ms) -> report midpoint (i*5 + 2.5 ~ i*5) */
			return i * 5U;
		}
	}
	return (PRO7_FRAME_HIST_BUCKETS - 1U) * 5U;
}

static inline void
pro7_frame_hist_summarize(const pro7_frame_hist_t *h, pro7_frame_summary_t *out)
{
	if (out == NULL) {
		return;
	}
	out->frames = 0ULL;
	out->p50_ms_x10 = 0U;
	out->p95_ms_x10 = 0U;
	out->p99_ms_x10 = 0U;
	out->avg_ms_x10 = 0U;
	out->est_fps_x10 = 0U;
	out->jank_pct_x10 = 0U;
	out->severe_jank_frames = 0U;

	if (h == NULL || h->total_frames == 0ULL) {
		return;
	}
	out->frames = h->total_frames;
	out->p50_ms_x10 = pro7_frame_hist_percentile_ms_x10(h, 50U);
	out->p95_ms_x10 = pro7_frame_hist_percentile_ms_x10(h, 95U);
	out->p99_ms_x10 = pro7_frame_hist_percentile_ms_x10(h, 99U);
	out->avg_ms_x10 = (uint32_t)((h->total_us / h->total_frames) / 100ULL);
	if (out->avg_ms_x10 > 0U) {
		out->est_fps_x10 = 100000U / out->avg_ms_x10;
	}
	out->jank_pct_x10 = (uint32_t)(((uint64_t)h->jank_frames * 1000ULL) / h->total_frames);
	out->severe_jank_frames = h->severe_jank_frames;
}

/* ============================================================================
 * 5. Backported F46-01 Strict Russian CA (Mode 2) & F45-10 Outdoor Fail-CLOSED
 * ============================================================================ */

#define PRO7_RUCA_MODE_OFF              0U
#define PRO7_RUCA_MODE_STRICT_RU        2U
#define PRO7_RUCA_MAX_HOST_LEN          253U
#define PRO7_RUCA_MAX_LABEL_LEN         63U

#define PRO7_RUCA_ROOT_SHA256_HEX \
	"d26d2d0231b7c39f92cc738512ba54103519e4405d68b5bd703e9788ca8ecf31"
#define PRO7_RUCA_SUB2024_SHA256_HEX \
	"2155785036c900dbb5f1bb2a1569c80c55595bd6bf94867a29bbddbc7d88a3f2"

typedef enum {
	PRO7_RUCA_OK = 0,
	PRO7_RUCA_REJ_DISABLED = 1,
	PRO7_RUCA_REJ_EMPTY = 2,
	PRO7_RUCA_REJ_EMBEDDED_NUL = 3,
	PRO7_RUCA_REJ_TOO_LONG = 4,
	PRO7_RUCA_REJ_BAD_CHAR = 5,
	PRO7_RUCA_REJ_BAD_LABEL = 6,
	PRO7_RUCA_REJ_IP_LITERAL = 7,
	PRO7_RUCA_REJ_NOT_RU_TLD = 8,
	PRO7_RUCA_REJ_GLOBAL_BRAND = 9,
	PRO7_RUCA_REJ_NOT_ALLOWLISTED = 10
} pro7_ruca_rc_t;

static inline bool
pro7_ruca_host_matches_domain(const char *host, size_t len, const char *domain)
{
	size_t dlen = pro7_strlen(domain);
	if (dlen == 0U || len < dlen) {
		return false;
	}
	if (len == dlen) {
		return pro7_mem_eq(host, domain, dlen);
	}
	if (host[len - dlen - 1U] != '.') {
		return false;
	}
	return pro7_mem_eq(host + (len - dlen), domain, dlen);
}

static inline bool
pro7_ruca_is_strict_ru_domain(const char *norm, size_t len)
{
	/* Exact F46-01 / F41-09 strict Russian gov/bank/NSPK/Mir allowlist */
	static const char *const kStrictDomains[] = {
		"gosuslugi.ru", "gosuslugi.xn--p1ai", "gov.ru", "nalog.ru",
		"mos.ru", "cbr.ru", "pochta.ru", "rzd.ru", "esia.gosuslugi.ru",
		"xn--d1abbgf6aiiy.xn--p1ai",
		"xn--c1aaceme9acfqh.xn--p1ai",
		"xn--80aesfpebagmfblc0a.xn--p1ai",
		"nspk.ru", "mirpayonline.ru", "mironline.ru", "privetmir.ru",
		"sberbank.ru", "sber.ru", "sberdevices.ru",
		"tbank.ru", "tinkoff.ru",
		"vtb.ru", "vtb24.ru",
		"alfabank.ru", "alfa-bank.ru",
		"gazprombank.ru", "psbank.ru", "rshb.ru", "pochtabank.ru",
		"sovcombank.ru", "open.ru", "raiffeisen.ru", "mkb.ru",
		"rosbank.ru", "uralsib.ru", "akbars.ru", "mtsbank.ru",
		"ozon.ru", "wildberries.ru", "wb.ru",
		"yandex.ru", "ya.ru", "vk.ru", "mail.ru", "rbc.ru",
		"megafon.ru", "mts.ru", "beeline.ru", "tele2.ru", "t2.ru", "rt.ru"
	};
	for (size_t i = 0U; i < sizeof(kStrictDomains) / sizeof(kStrictDomains[0]); i++) {
		if (pro7_ruca_host_matches_domain(norm, len, kStrictDomains[i])) {
			return true;
		}
	}
	return false;
}

static inline bool
pro7_ruca_is_denied_global_brand(const char *sld, size_t sld_len)
{
	static const char *const kDenied[] = {
		"google", "googleapis", "gstatic", "gmail", "youtube", "android",
		"apple", "icloud", "mzstatic", "aaplimg",
		"telegram", "github", "gitlab", "whatsapp", "signal", "discord",
		"cloudflare", "openai", "anthropic", "microsoft", "amazon", "meta",
		"facebook", "instagram", "twitter", "netflix", "spotify", "paypal"
	};
	for (size_t i = 0U; i < sizeof(kDenied) / sizeof(kDenied[0]); i++) {
		size_t blen = pro7_strlen(kDenied[i]);
		if (sld_len == blen && pro7_mem_eq(sld, kDenied[i], blen)) {
			return true;
		}
	}
	return false;
}

static inline pro7_ruca_rc_t
pro7_ruca_validate_host_strict(const char *raw, size_t raw_len, uint32_t mode,
    char *norm_out, size_t norm_sz)
{
	static const char *const kRuTlds[] = {
		".ru", ".su", ".xn--p1ai", ".moscow", ".xn--80adxhks", ".tatar", ".xn--p1acf"
	};
	size_t len;
	size_t label_start = 0U;
	size_t label_count = 0U;
	size_t all_digit_labels = 0U;
	bool last_all_digits = false;
	size_t matched_tld_len = 0U;

	if (mode == PRO7_RUCA_MODE_OFF) {
		return PRO7_RUCA_REJ_DISABLED;
	}
	if (raw == NULL || raw_len == 0U || norm_out == NULL || norm_sz < 2U) {
		return PRO7_RUCA_REJ_EMPTY;
	}
	for (size_t i = 0U; i < raw_len; i++) {
		if (raw[i] == '\0') {
			return PRO7_RUCA_REJ_EMBEDDED_NUL;
		}
	}
	len = raw_len;
	if (raw[len - 1U] == '.') {
		len--;
		if (len == 0U) {
			return PRO7_RUCA_REJ_BAD_LABEL;
		}
	}
	if (len > PRO7_RUCA_MAX_HOST_LEN || len >= norm_sz) {
		return PRO7_RUCA_REJ_TOO_LONG;
	}
	if (raw[0] == '.' || raw[len - 1U] == '.') {
		return PRO7_RUCA_REJ_BAD_LABEL;
	}
	for (size_t i = 0U; i < len; i++) {
		unsigned char c = (unsigned char)raw[i];
		if (c == ':') {
			return PRO7_RUCA_REJ_IP_LITERAL;
		}
		if (c >= 'A' && c <= 'Z') {
			c = (unsigned char)(c - 'A' + 'a');
		}
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.')) {
			return PRO7_RUCA_REJ_BAD_CHAR;
		}
		norm_out[i] = (char)c;
	}
	norm_out[len] = '\0';

	for (size_t i = 0U; i <= len; i++) {
		if (i == len || norm_out[i] == '.') {
			size_t llen = i - label_start;
			bool all_digits = true;
			if (llen == 0U || llen > PRO7_RUCA_MAX_LABEL_LEN) {
				return PRO7_RUCA_REJ_BAD_LABEL;
			}
			if (norm_out[label_start] == '-' || norm_out[i - 1U] == '-') {
				return PRO7_RUCA_REJ_BAD_LABEL;
			}
			for (size_t j = label_start; j < i; j++) {
				if (norm_out[j] < '0' || norm_out[j] > '9') {
					all_digits = false;
					break;
				}
			}
			label_count++;
			if (all_digits) {
				all_digit_labels++;
			}
			last_all_digits = all_digits;
			label_start = i + 1U;
		}
	}
	if (label_count < 2U) {
		return PRO7_RUCA_REJ_NOT_RU_TLD;
	}
	if (all_digit_labels == label_count || last_all_digits) {
		return PRO7_RUCA_REJ_IP_LITERAL;
	}

	for (size_t i = 0U; i < sizeof(kRuTlds) / sizeof(kRuTlds[0]); i++) {
		size_t slen = pro7_strlen(kRuTlds[i]);
		if (len > slen && pro7_mem_eq(norm_out + (len - slen), kRuTlds[i], slen)) {
			matched_tld_len = slen;
			break;
		}
	}
	if (matched_tld_len == 0U) {
		return PRO7_RUCA_REJ_NOT_RU_TLD;
	}

	/* Anti-MITM global-brand denylist check on SLD */
	{
		size_t end = len - matched_tld_len;
		size_t start = end;
		if (end == 0U || norm_out[end] != '.') {
			return PRO7_RUCA_REJ_BAD_LABEL;
		}
		while (start > 0U && norm_out[start - 1U] != '.') {
			start--;
		}
		if (pro7_ruca_is_denied_global_brand(norm_out + start, end - start)) {
			return PRO7_RUCA_REJ_GLOBAL_BRAND;
		}
	}

	/* Strict Mode 2 (default fail-strict on PRO 7): ONLY explicit Russian services */
	if (mode >= PRO7_RUCA_MODE_STRICT_RU) {
		if (!pro7_ruca_is_strict_ru_domain(norm_out, len)) {
			return PRO7_RUCA_REJ_NOT_ALLOWLISTED;
		}
	}
	return PRO7_RUCA_OK;
}

/* F45-10 Backport: Outdoor Wi-Fi Fail-CLOSED & Stale configd Scrubbing */
#define PRO7_WIFI_SCRUB_DEBOUNCE_TICKS  2U
#define PRO7_WIFI_SCRUB_COOLDOWN_TICKS  5U

typedef struct {
	bool     prev_sta_linked;
	uint32_t unlinked_stale_ticks;
	uint32_t scrub_cooldown_ticks;
	uint32_t total_scrubs;
} pro7_outdoor_wifi_state_t;

typedef struct {
	bool scrub_now;
	bool link_drop_edge;
	bool set_en0_inactive;
	bool remove_en0_ipv4;
	bool promote_pdp_ip0_first;
} pro7_outdoor_wifi_action_t;

static inline bool
pro7_wifi_sta_linked_fail_closed(int sysctl_rc, const char *buf, size_t len)
{
	static const char kTok[] = "state=4";
	const size_t kLen = 7U;
	if (sysctl_rc != 0 || buf == NULL || len < kLen) {
		return false; /* Strict FAIL-CLOSED on any error/empty */
	}
	for (size_t i = 0U; i + kLen <= len; i++) {
		if (buf[i] == '\0') {
			break;
		}
		if (i > 0U && !pro7_is_kv_delim(buf[i - 1U]) && buf[i - 1U] != '(') {
			continue;
		}
		if (pro7_mem_eq(buf + i, kTok, kLen)) {
			char after = (i + kLen < len) ? buf[i + kLen] : '\0';
			if (pro7_is_kv_delim(after)) {
				return true;
			}
		}
	}
	return false;
}

static inline bool
pro7_outdoor_service_is_en0_wifi(const char *svc_uuid, const char *cell_svc_uuid,
    const char *if_name)
{
	if (svc_uuid == NULL || svc_uuid[0] == '\0' || if_name == NULL) {
		return false;
	}
	if (cell_svc_uuid != NULL && pro7_streq(svc_uuid, cell_svc_uuid)) {
		return false;
	}
	return pro7_streq(if_name, "en0");
}

static inline pro7_outdoor_wifi_action_t
pro7_outdoor_wifi_scrub_step(bool failover_en, pro7_outdoor_wifi_state_t *st,
    bool wifi_sta_linked, bool en0_link_active, bool en0_has_ip,
    bool wifi_svc_stale)
{
	pro7_outdoor_wifi_action_t act = { false, false, false, false, false };
	bool dropped_edge;
	bool has_stale;

	if (!failover_en || st == NULL) {
		return act;
	}
	if (wifi_sta_linked) {
		st->prev_sta_linked = true;
		st->unlinked_stale_ticks = 0U;
		st->scrub_cooldown_ticks = 0U;
		return act;
	}
	dropped_edge = st->prev_sta_linked;
	st->prev_sta_linked = false;
	has_stale = en0_link_active || en0_has_ip || wifi_svc_stale;
	if (!has_stale) {
		st->unlinked_stale_ticks = 0U;
		if (st->scrub_cooldown_ticks > 0U) {
			st->scrub_cooldown_ticks--;
		}
		return act;
	}
	if (st->unlinked_stale_ticks < 1000U) {
		st->unlinked_stale_ticks++;
	}
	if (dropped_edge ||
	    (st->unlinked_stale_ticks >= PRO7_WIFI_SCRUB_DEBOUNCE_TICKS &&
	     st->scrub_cooldown_ticks == 0U)) {
		act.scrub_now = true;
		act.link_drop_edge = dropped_edge;
		act.set_en0_inactive = en0_link_active || dropped_edge;
		act.remove_en0_ipv4 = en0_has_ip;
		act.promote_pdp_ip0_first = true;
		st->scrub_cooldown_ticks = PRO7_WIFI_SCRUB_COOLDOWN_TICKS;
		st->total_scrubs++;
	} else if (st->scrub_cooldown_ticks > 0U) {
		st->scrub_cooldown_ticks--;
	}
	return act;
}

#ifdef __cplusplus
}
#endif

#endif /* _MTK_PRO7_A53_SCHED_JETSAM_LOGIC_H_ */
