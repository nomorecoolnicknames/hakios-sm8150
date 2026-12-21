/*
 * pro7_diag_ctl.c
 *
 * Native iOS 16.5 ARMv8.0-A On-Device Diagnostics, Interactive Hardware Test &
 * Telemetry CLI (`/redwood/bin/pro7_diag_ctl`) for Meizu PRO 7 Standard
 * (M1792L, MT6757CD / Helio P25, Mali-T880 MP2 0x0880, RM67162 240x536 Rear AMOLED).
 *
 * Subcommands / Modes:
 *   pro7_diag_ctl status [--json] [--no-color]
 *   pro7_diag_ctl --dry-run [--json] [--no-color]
 *   pro7_diag_ctl --test-rear [--dry-run] [--json]
 *   pro7_diag_ctl --test-sensors [--dry-run] [--json]
 *   pro7_diag_ctl --test-mali [--dry-run] [--json]
 *   pro7_diag_ctl --test-audio [--dry-run] [--json]
 *   pro7_diag_ctl --test-torch [--ms N] [--level N] [--dry-run] [--json]
 *   pro7_diag_ctl --test-ruca [--dry-run] [--json]
 *   pro7_diag_ctl --audit-launchd [--dry-run] [--json]
 *
 * Safety:
 *   - Read-only in `status`, `--test-mali`, `--test-ruca`, `--audit-launchd`.
 *   - Interactive hardware tests gracefully skip when /dev device nodes are absent.
 *   - Audio test tone hard-capped to 250 ms, 440 Hz, -18 dBFS (peak <= 4130).
 *   - Torch flash pulse hard-capped to <= 300 ms and always turns OFF before exit.
 *   - ZERO secrets. ZERO private IOKit link dependencies (uses dlopen/dlsym).
 */

#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#else
#define _DARWIN_C_SOURCE
#endif

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif

#include "pro7_diag_ctl_logic.h"

/* Static buffers for zero-heap hardware tests and formatting */
static uint16_t g_rear_test_fb[MEIZU_REAR_PIXELS] __attribute__((aligned(4096)));
static int16_t  g_audio_tone_pcm[PRO7_TONE_MAX_FRAMES * PRO7_TONE_CHANNELS];
static char     g_out_buf[32768];

typedef enum {
	MODE_STATUS = 0,
	MODE_TEST_REAR,
	MODE_TEST_SENSORS,
	MODE_TEST_MALI,
	MODE_TEST_AUDIO,
	MODE_TEST_TORCH,
	MODE_TEST_RUCA,
	MODE_AUDIT_LAUNCHD
} cli_mode_t;

static void
sleep_ms(uint32_t ms)
{
	struct timespec ts;
	ts.tv_sec  = (time_t)(ms / 1000u);
	ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
	(void)nanosleep(&ts, NULL);
}

static bool
path_is_dev_node(const char *path)
{
	struct stat st;
	if (path == NULL || stat(path, &st) != 0) {
		return false;
	}
	return S_ISCHR(st.st_mode) || S_ISBLK(st.st_mode);
}

static bool
path_is_readable_file(const char *path)
{
	struct stat st;
	if (path == NULL || stat(path, &st) != 0) {
		return false;
	}
	return S_ISREG(st.st_mode) && (access(path, R_OK) == 0);
}

/* ============================================================================
 * 1. Live Sysctl Readers (Darwin / iOS 16.5)
 * ============================================================================ */

#ifdef __APPLE__
static bool
read_sysctl_str(const char *name, char *out, size_t cap)
{
	size_t sz;
	if (name == NULL || out == NULL || cap < 2u) {
		return false;
	}
	sz = cap - 1u;
	memset(out, 0, cap);
	if (sysctlbyname(name, out, &sz, NULL, 0) != 0) {
		out[0] = '\0';
		return false;
	}
	out[cap - 1u] = '\0';
	return true;
}

static bool
read_sysctl_i32(const char *name, int32_t *out)
{
	int val = 0;
	size_t sz = sizeof(val);
	if (name == NULL || out == NULL) {
		return false;
	}
	if (sysctlbyname(name, &val, &sz, NULL, 0) != 0 || sz < sizeof(val)) {
		return false;
	}
	*out = (int32_t)val;
	return true;
}

static bool
read_sysctl_u32(const char *name, uint32_t *out)
{
	unsigned int val = 0u;
	size_t sz = sizeof(val);
	if (name == NULL || out == NULL) {
		return false;
	}
	if (sysctlbyname(name, &val, &sz, NULL, 0) != 0 || sz < sizeof(val)) {
		return false;
	}
	*out = (uint32_t)val;
	return true;
}
#endif

/* ============================================================================
 * 2. Live IOKit RedwoodMali Probe (dlopen, ZERO private IOKit headers/linking)
 * ============================================================================ */

static void
probe_redwood_mali_iokit(pro7_diag_raw_t *raw)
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
	io_obj_t svc = 0u;
	io_obj_t conn = 0u;

	handle = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_LAZY);
	if (handle == NULL) {
		return;
	}
	raw->iokit_loaded = true;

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
	svc = p_get_svc(0u /* kIOMainPortDefault */, match_dict);
	if (svc == 0u) {
		(void)dlclose(handle);
		return;
	}
	raw->redwood_mali_service = true;

	if (p_open(svc, mach_task_self(), 0u, &conn) == KERN_SUCCESS && conn != 0u) {
		pro7_mali_get_param_t req;
		pro7_mali_get_param_t resp;
		size_t resp_sz;

		/* Query GPU_PROD_ID (param=0, expect 0x0880) */
		memset(&req, 0, sizeof(req));
		memset(&resp, 0, sizeof(resp));
		req.param = PRO7_MALI_PARAM_GPU_PROD_ID;
		resp_sz = sizeof(resp);
		if (p_call_struct(conn, PRO7_MALI_IOCTL_GET_PARAM, &req, sizeof(req),
		                  &resp, &resp_sz) == KERN_SUCCESS &&
		    resp_sz >= sizeof(resp)) {
			raw->redwood_mali_get_param_ok = true;
			raw->redwood_mali_gpu_id = resp.value;
		}

		/* Query GPU_REVISION (param=1) */
		memset(&req, 0, sizeof(req));
		memset(&resp, 0, sizeof(resp));
		req.param = PRO7_MALI_PARAM_GPU_REVISION;
		resp_sz = sizeof(resp);
		if (p_call_struct(conn, PRO7_MALI_IOCTL_GET_PARAM, &req, sizeof(req),
		                  &resp, &resp_sz) == KERN_SUCCESS &&
		    resp_sz >= sizeof(resp)) {
			raw->redwood_mali_gpu_rev = resp.value;
		}

		/* Query SHADER_PRESENT (param=2, expect 0x3 for MP2) */
		memset(&req, 0, sizeof(req));
		memset(&resp, 0, sizeof(resp));
		req.param = PRO7_MALI_PARAM_SHADER_PRESENT;
		resp_sz = sizeof(resp);
		if (p_call_struct(conn, PRO7_MALI_IOCTL_GET_PARAM, &req, sizeof(req),
		                  &resp, &resp_sz) == KERN_SUCCESS &&
		    resp_sz >= sizeof(resp)) {
			raw->redwood_mali_shader_mask = resp.value;
		}

		(void)p_close(conn);
	}
	(void)p_release(svc);
	(void)dlclose(handle);
#else
	(void)raw;
#endif
}

/* ============================================================================
 * 3. Live libOSMesa.8.dylib Probe (dlopen + dlsym rwa_finish & glGetString)
 * ============================================================================ */

static void
probe_osmesa(pro7_diag_raw_t *raw)
{
	void *handle = dlopen("/redwood/lib/libOSMesa.8.dylib", RTLD_LAZY);
	if (handle == NULL) {
		return;
	}
	raw->osmesa_loaded            = true;
	raw->osmesa_has_rwa_finish    = (dlsym(handle, "rwa_finish") != NULL);
	raw->osmesa_has_gl_get_string = (dlsym(handle, "glGetString") != NULL);
	(void)dlclose(handle);
}

/* ============================================================================
 * 4. RUCA Scoped Policy On-Disk Audit
 * ============================================================================ */

static void
probe_ruca_files(pro7_diag_raw_t *raw)
{
	FILE *fp;
	char line[256];

	raw->ruca_dylib_exists = path_is_readable_file("/redwood/lib/libhakios.ruca.dylib");
	raw->ruca_global_truststore_clean = true;
	raw->ruca_inject_conf_scoped = false;

	fp = fopen("/redwood/etc/inject.conf", "r");
	if (fp != NULL) {
		bool saw_ruca = false;
		bool saw_wildcard = false;
		while (fgets(line, (int)sizeof(line), fp) != NULL) {
			if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') {
				continue;
			}
			if (strstr(line, "libhakios.ruca.dylib") != NULL) {
				saw_ruca = true;
				if (strstr(line, " *") != NULL || strstr(line, "\t*") != NULL) {
					saw_wildcard = true;
				}
			}
		}
		(void)fclose(fp);
		if (saw_ruca && !saw_wildcard) {
			raw->ruca_inject_conf_scoped = true;
		}
	}
}

/* ============================================================================
 * 5. Process Presence & Launchd Calm Profile Scanner
 * ============================================================================ */

static void
account_process_name(pro7_diag_raw_t *raw, const char *comm)
{
	const char *hog_lbl = NULL;
	if (comm == NULL || comm[0] == '\0') {
		return;
	}
	if (pro7_proc_matches_name(comm, "SpringBoard"))     raw->proc_springboard     = true;
	if (pro7_proc_matches_name(comm, "backboardd"))      raw->proc_backboardd      = true;
	if (pro7_proc_matches_name(comm, "mediaserverd"))    raw->proc_mediaserverd    = true;
	if (pro7_proc_matches_name(comm, "mediaremoted"))    raw->proc_mediaremoted    = true;
	if (pro7_proc_matches_name(comm, "sweetd"))          raw->proc_sweetd          = true;
	if (pro7_proc_matches_name(comm, "meizu_rear_iosd")) raw->proc_meizu_rear_iosd = true;

	if (pro7_is_disabled_hog_proc(comm, &hog_lbl)) {
		raw->launchd_running_hogs++;
		if (raw->launchd_first_hog[0] == '\0' && hog_lbl != NULL) {
			pro7_strlcpy(raw->launchd_first_hog, hog_lbl, sizeof(raw->launchd_first_hog));
		}
	}
}

static void
probe_processes(pro7_diag_raw_t *raw)
{
#ifdef __APPLE__
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0 };
	size_t sz = 0u;
	struct kinfo_proc *procs = NULL;
	size_t count, i;

	if (sysctl(mib, 4u, NULL, &sz, NULL, 0u) != 0 || sz == 0u) {
		return;
	}
	sz += sz / 8u + sizeof(struct kinfo_proc) * 16u;
	procs = (struct kinfo_proc *)malloc(sz);
	if (procs == NULL) {
		return;
	}
	if (sysctl(mib, 4u, procs, &sz, NULL, 0u) != 0) {
		free(procs);
		return;
	}
	raw->proc_scan_ok = true;
	count = sz / sizeof(struct kinfo_proc);
	for (i = 0u; i < count; i++) {
		char comm[32];
		memset(comm, 0, sizeof(comm));
		memcpy(comm, procs[i].kp_proc.p_comm, sizeof(procs[i].kp_proc.p_comm));
		comm[sizeof(comm) - 1u] = '\0';
		account_process_name(raw, comm);
	}
	free(procs);
#else
	DIR *dir = opendir("/proc");
	struct dirent *ent;
	if (dir == NULL) {
		return;
	}
	raw->proc_scan_ok = true;
	while ((ent = readdir(dir)) != NULL) {
		char path[128];
		char comm[64];
		FILE *fp;
		if (ent->d_name[0] < '0' || ent->d_name[0] > '9') {
			continue;
		}
		if (snprintf(path, sizeof(path), "/proc/%s/comm", ent->d_name) >= (int)sizeof(path)) {
			continue;
		}
		fp = fopen(path, "r");
		if (fp == NULL) {
			continue;
		}
		if (fgets(comm, (int)sizeof(comm), fp) != NULL) {
			size_t n = strlen(comm);
			while (n > 0u && (comm[n - 1u] == '\n' || comm[n - 1u] == '\r')) {
				comm[--n] = '\0';
			}
			account_process_name(raw, comm);
		}
		(void)fclose(fp);
	}
	(void)closedir(dir);
#endif
}

/* ============================================================================
 * 6. Full Live Telemetry Collector
 * ============================================================================ */

static void
collect_live_telemetry(pro7_diag_raw_t *raw)
{
	pro7_memzero(raw, sizeof(*raw));

#ifdef __APPLE__
	raw->has_bootargs      = read_sysctl_str("kern.bootargs",             raw->bootargs,    sizeof(raw->bootargs));
	raw->has_pro7_status   = read_sysctl_str("kern.meizu.pro7_status",    raw->pro7_status, sizeof(raw->pro7_status));
	raw->has_clks_status   = read_sysctl_str("kern.meizu.clks_status",    raw->clks_status, sizeof(raw->clks_status));
	raw->has_cpu_ll_mhz    = read_sysctl_i32("kern.meizu.cpu_ll_mhz",     &raw->cpu_ll_mhz);
	raw->has_cpu_l_mhz     = read_sysctl_i32("kern.meizu.cpu_l_mhz",      &raw->cpu_l_mhz);
	raw->has_cci_mhz       = read_sysctl_i32("kern.meizu.cci_mhz",        &raw->cci_mhz);
	raw->has_mali_mhz      = read_sysctl_i32("kern.meizu.mali_mhz",       &raw->mali_mhz);
	raw->has_temp_mc       = read_sysctl_i32("kern.meizu.temp_mc",        &raw->temp_mc);
	raw->has_gpu_temp_mc   = read_sysctl_i32("kern.meizu.gpu_temp_mc",    &raw->gpu_temp_mc);
	raw->has_thermal_level = read_sysctl_i32("kern.meizu.thermal_level",  &raw->thermal_level);
	raw->has_vproc_mv      = read_sysctl_i32("kern.meizu.vproc_mv",       &raw->vproc_mv);
	raw->has_mali          = read_sysctl_u32("kern.meizu.mali",           &raw->mali_stage);
	if (!raw->has_mali) {
		raw->has_mali = read_sysctl_u32("kern.redwood.mali", &raw->mali_stage);
	}
	raw->has_mali_id       = read_sysctl_u32("kern.meizu.mali_id",        &raw->mali_id);
	if (!raw->has_mali_id) {
		raw->has_mali_id = read_sysctl_u32("kern.redwood.mali_id", &raw->mali_id);
	}
	raw->has_emmc          = read_sysctl_str("kern.meizu.emmc",           raw->emmc,        sizeof(raw->emmc));
	raw->has_wifi          = read_sysctl_str("kern.meizu.wifi",           raw->wifi,        sizeof(raw->wifi));
	raw->has_sensors       = read_sysctl_str("kern.meizu.sensors",        raw->sensors,     sizeof(raw->sensors));
	raw->has_mback         = read_sysctl_str("kern.meizu.mback",          raw->mback,       sizeof(raw->mback));
	raw->has_audio_route   = read_sysctl_str("kern.meizu.audio_route",    raw->audio_route, sizeof(raw->audio_route));
	raw->has_fb_stats      = read_sysctl_str("kern.meizu.fb_stats",       raw->fb_stats,    sizeof(raw->fb_stats));
#endif

	raw->dev_rear_fb        = path_is_dev_node("/dev/meizu-rear-fb");
	raw->dev_rear_touch     = path_is_dev_node("/dev/meizu-rear-touch");
	raw->dev_sensors        = path_is_dev_node("/dev/meizu-sensors");
	raw->dev_hakios_sensors = path_is_dev_node("/dev/hakios-sensors");
	raw->dev_hakios_touch   = path_is_dev_node("/dev/hakios-touch");
	raw->dev_hakios_audio   = path_is_dev_node("/dev/hakios-audio");
	raw->dev_hakios_mic     = path_is_dev_node("/dev/hakios-mic");
	raw->dev_hakios_camera  = path_is_dev_node("/dev/hakios-camera");
	raw->dev_hakios_torch   = path_is_dev_node("/dev/hakios-torch");
	raw->dev_emmc0          = path_is_dev_node("/dev/emmc0") || path_is_dev_node("/dev/remmc0");

	probe_redwood_mali_iokit(raw);
	probe_osmesa(raw);
	probe_ruca_files(raw);
	probe_processes(raw);
}

/* ============================================================================
 * 7. Interactive Safe Hardware Test Handlers
 * ============================================================================ */

static int
run_test_rear(bool dry_run, bool as_json)
{
	uint32_t avg_luma = pro7_generate_rear_test_card_rgb565(g_rear_test_fb, MEIZU_REAR_PIXELS);
	const char *status = "PASS";
	char detail[192];

	if (dry_run) {
		snprintf(detail, sizeof(detail),
		         "dry-run: 8-bar 240x536 RGB565 card generated (%u B, avg_luma=%u/255, bar0=0x%04x bar7=0x%04x)",
		         (unsigned)MEIZU_REAR_RGB565_BYTES, avg_luma,
		         (unsigned)g_rear_test_fb[0],
		         (unsigned)g_rear_test_fb[MEIZU_REAR_WIDTH - 1u]);
	} else {
		int fd = open("/dev/meizu-rear-fb", O_RDWR | O_NONBLOCK);
		if (fd < 0) {
			status = "OPT-OFF";
			snprintf(detail, sizeof(detail),
			         "/dev/meizu-rear-fb unavailable (%s); boot with meizu_rear_amoled=1",
			         strerror(errno));
		} else {
			uint32_t pwr = 1u;
			pro7_rear_blit_req_t req;
			memset(&req, 0, sizeof(req));
			req.dst_x        = 0u;
			req.dst_y        = 0u;
			req.width        = (uint16_t)MEIZU_REAR_WIDTH;
			req.height       = (uint16_t)MEIZU_REAR_HEIGHT;
			req.stride_bytes = MEIZU_REAR_WIDTH * 2u;
			req.rotation     = 0u;
			req.user_ptr     = (uint64_t)(uintptr_t)g_rear_test_fb;

			(void)ioctl(fd, (unsigned long)MEIZU_REAR_IOC_SET_POWER, &pwr);
			if (ioctl(fd, (unsigned long)MEIZU_REAR_IOC_BLIT_RGB565, &req) != 0) {
				status = "FAIL";
				snprintf(detail, sizeof(detail),
				         "MEIZU_REAR_IOC_BLIT_RGB565 failed: %s", strerror(errno));
			} else {
				snprintf(detail, sizeof(detail),
				         "blitted 8-bar 240x536 RGB565 card to /dev/meizu-rear-fb (avg_luma=%u/255)",
				         avg_luma);
			}
			(void)close(fd);
		}
	}

	if (as_json) {
		pro7_strbuf_t sb;
		pro7_sb_init(&sb, g_out_buf, sizeof(g_out_buf));
		pro7_sb_puts(&sb, "{\"test\":\"rear_amoled\",\"dry_run\":");
		pro7_sb_puts(&sb, dry_run ? "true" : "false");
		pro7_sb_puts(&sb, ",\"verdict\":");
		pro7_sb_put_json_str(&sb, status);
		pro7_sb_puts(&sb, ",\"width\":240,\"height\":536,\"bars\":8,\"avg_luma\":");
		pro7_sb_put_u64(&sb, avg_luma);
		pro7_sb_puts(&sb, ",\"detail\":");
		pro7_sb_put_json_str(&sb, detail);
		pro7_sb_puts(&sb, "}\n");
		fputs(g_out_buf, stdout);
	} else {
		printf("[test-rear] %s: %s\n", status, detail);
	}
	return pro7_streq(status, "FAIL") ? 1 : 0;
}

static int
run_test_sensors(bool dry_run, bool as_json)
{
	pro7_sensors_snapshot_t samples[5];
	pro7_sensors_caps_t caps;
	uint32_t count = 0u;
	const char *status = "PASS";
	char detail[192];
	uint32_t i;

	memset(samples, 0, sizeof(samples));
	memset(&caps, 0, sizeof(caps));

	if (dry_run) {
		caps.version      = 1u;
		caps.caps_mask    = 0x7Fu;
		caps.imu_kind     = 1u;
		caps.imu_chip_id  = 0xAEu;
		caps.als_chip_id  = 0xE0u;
		caps.prox_kind    = 1u;
		caps.prox_chip_id = 0x15u;
		caps.mag_kind     = 1u;
		caps.mag_chip_id  = 0x09u;
		for (i = 0u; i < 5u; i++) {
			samples[i].version        = 1u;
			samples[i].caps_mask      = 0x7Fu;
			samples[i].seq            = i + 1u;
			samples[i].accel_mm_s2[0] = (int32_t)(i * 2u);
			samples[i].accel_mm_s2[1] = -4;
			samples[i].accel_mm_s2[2] = 9807;
			samples[i].gyro_mrad_s[0] = 0;
			samples[i].gyro_mrad_s[1] = 1;
			samples[i].gyro_mrad_s[2] = 0;
			samples[i].lux_milli      = 245000 + (int32_t)(i * 500u);
			samples[i].prox_near      = 0;
			samples[i].hall_closed    = 0u;
			samples[i].temp_mdegc     = 31200;
		}
		count = 5u;
		snprintf(detail, sizeof(detail),
		         "dry-run: 5 synthetic ICM-20608-D(0xAE)/BH1745(0xE0)/STK3311(0x15)/MMC3530(0x09) samples");
	} else {
		int fd = open("/dev/meizu-sensors", O_RDONLY | O_NONBLOCK);
		if (fd < 0) {
			status = "OPT-OFF";
			snprintf(detail, sizeof(detail),
			         "/dev/meizu-sensors unavailable (%s); boot with meizu_sensors=1",
			         strerror(errno));
		} else {
			(void)ioctl(fd, MEIZU_SENSOR_IOC_GET_CAPS, &caps);
			for (i = 0u; i < 5u; i++) {
				if (ioctl(fd, MEIZU_SENSOR_IOC_GET_SNAPSHOT, &samples[count]) == 0) {
					count++;
				} else {
					ssize_t r = read(fd, &samples[count], sizeof(samples[count]));
					if (r == (ssize_t)sizeof(samples[count])) {
						count++;
					}
				}
				if (i + 1u < 5u) {
					sleep_ms(20u);
				}
			}
			(void)close(fd);
			if (count == 0u) {
				status = "FAIL";
				snprintf(detail, sizeof(detail), "failed reading samples from /dev/meizu-sensors");
			} else {
				snprintf(detail, sizeof(detail),
				         "read %u/5 samples from /dev/meizu-sensors (caps=0x%x imu=0x%02x)",
				         count, caps.caps_mask, caps.imu_chip_id);
			}
		}
	}

	if (as_json) {
		pro7_strbuf_t sb;
		pro7_sb_init(&sb, g_out_buf, sizeof(g_out_buf));
		pro7_sb_puts(&sb, "{\"test\":\"sensors\",\"dry_run\":");
		pro7_sb_puts(&sb, dry_run ? "true" : "false");
		pro7_sb_puts(&sb, ",\"verdict\":");
		pro7_sb_put_json_str(&sb, status);
		pro7_sb_puts(&sb, ",\"caps_mask\":");
		pro7_sb_put_u64(&sb, caps.caps_mask);
		pro7_sb_puts(&sb, ",\"sample_count\":");
		pro7_sb_put_u64(&sb, count);
		pro7_sb_puts(&sb, ",\"detail\":");
		pro7_sb_put_json_str(&sb, detail);
		pro7_sb_puts(&sb, ",\"samples\":[");
		for (i = 0u; i < count; i++) {
			pro7_sb_puts(&sb, "{\"seq\":");
			pro7_sb_put_u64(&sb, samples[i].seq);
			pro7_sb_puts(&sb, ",\"ax\":");
			pro7_sb_put_i64(&sb, samples[i].accel_mm_s2[0]);
			pro7_sb_puts(&sb, ",\"ay\":");
			pro7_sb_put_i64(&sb, samples[i].accel_mm_s2[1]);
			pro7_sb_puts(&sb, ",\"az\":");
			pro7_sb_put_i64(&sb, samples[i].accel_mm_s2[2]);
			pro7_sb_puts(&sb, ",\"lux_milli\":");
			pro7_sb_put_i64(&sb, samples[i].lux_milli);
			pro7_sb_puts(&sb, ",\"prox_near\":");
			pro7_sb_put_i64(&sb, samples[i].prox_near);
			pro7_sb_puts(&sb, ",\"hall\":");
			pro7_sb_put_u64(&sb, samples[i].hall_closed);
			pro7_sb_puts(&sb, (i + 1u < count) ? "}," : "}");
		}
		pro7_sb_puts(&sb, "]}\n");
		fputs(g_out_buf, stdout);
	} else {
		printf("[test-sensors] %s: %s\n", status, detail);
		for (i = 0u; i < count; i++) {
			printf("  sample[%u] seq=%u accel=(%d,%d,%d)mm/s2 gyro=(%d,%d,%d)mrad/s lux=%d prox=%d hall=%u\n",
			       i, samples[i].seq,
			       samples[i].accel_mm_s2[0], samples[i].accel_mm_s2[1], samples[i].accel_mm_s2[2],
			       samples[i].gyro_mrad_s[0], samples[i].gyro_mrad_s[1], samples[i].gyro_mrad_s[2],
			       samples[i].lux_milli, samples[i].prox_near, samples[i].hall_closed);
		}
	}
	return pro7_streq(status, "FAIL") ? 1 : 0;
}

static int
run_test_mali(bool dry_run, bool as_json)
{
	pro7_diag_raw_t raw;
	pro7_diag_report_t rep;

	if (dry_run) {
		pro7_fill_dryrun_snapshot(&raw);
	} else {
		collect_live_telemetry(&raw);
	}
	pro7_evaluate_all(&raw, &rep);

	{
		const pro7_subsys_result_t *gpu  = &rep.items[PRO7_SUB_MALI_GPU];
		const pro7_subsys_result_t *mesa = &rep.items[PRO7_SUB_MESA_OSMESA];
		pro7_verdict_t combined = (gpu->verdict > mesa->verdict) ? gpu->verdict : mesa->verdict;
		uint64_t gpu_id = raw.redwood_mali_get_param_ok ? raw.redwood_mali_gpu_id :
		                  (raw.has_mali_id ? (uint64_t)raw.mali_id : 0ULL);

		if (as_json) {
			pro7_strbuf_t sb;
			pro7_sb_init(&sb, g_out_buf, sizeof(g_out_buf));
			pro7_sb_puts(&sb, "{\"test\":\"mali_gpu\",\"dry_run\":");
			pro7_sb_puts(&sb, dry_run ? "true" : "false");
			pro7_sb_puts(&sb, ",\"verdict\":");
			pro7_sb_put_json_str(&sb, pro7_verdict_str(combined));
			pro7_sb_puts(&sb, ",\"gpu_id\":");
			pro7_sb_put_u64(&sb, gpu_id);
			pro7_sb_puts(&sb, ",\"is_t880_0880\":");
			pro7_sb_puts(&sb, pro7_mali_id_is_t880(gpu_id) ? "true" : "false");
			pro7_sb_puts(&sb, ",\"shader_mask\":");
			pro7_sb_put_u64(&sb, raw.redwood_mali_shader_mask);
			pro7_sb_puts(&sb, ",\"osmesa_rwa_finish\":");
			pro7_sb_puts(&sb, raw.osmesa_has_rwa_finish ? "true" : "false");
			pro7_sb_puts(&sb, ",\"osmesa_gl_get_string\":");
			pro7_sb_puts(&sb, raw.osmesa_has_gl_get_string ? "true" : "false");
			pro7_sb_puts(&sb, ",\"gpu_detail\":");
			pro7_sb_put_json_str(&sb, gpu->detail);
			pro7_sb_puts(&sb, ",\"osmesa_detail\":");
			pro7_sb_put_json_str(&sb, mesa->detail);
			pro7_sb_puts(&sb, "}\n");
			fputs(g_out_buf, stdout);
		} else {
			printf("[test-mali] %s\n", pro7_verdict_str(combined));
			printf("  Mali-T880 : %-8s %s\n", pro7_verdict_str(gpu->verdict), gpu->detail);
			printf("  OSMesa    : %-8s %s\n", pro7_verdict_str(mesa->verdict), mesa->detail);
		}
		return (combined == PRO7_VERDICT_FAIL) ? 1 : 0;
	}
}

static int
run_test_audio(bool dry_run, bool as_json)
{
	pro7_tone_stats_t st;
	uint32_t frames = pro7_generate_test_tone_s16le(g_audio_tone_pcm,
	                                                PRO7_TONE_MAX_FRAMES,
	                                                PRO7_TONE_DURATION_MS, &st);
	size_t total_bytes = (size_t)frames * PRO7_TONE_CHANNELS * sizeof(int16_t);
	const char *status = "PASS";
	char detail[192];

	if (dry_run) {
		snprintf(detail, sizeof(detail),
		         "dry-run: 440Hz -18dBFS tone generated (%u frames, %u ms, peak=%d/32767, zc=%u)",
		         frames, st.duration_ms, (int)st.peak_abs, st.zero_crossings);
	} else {
		int fd = open("/dev/hakios-audio", O_WRONLY);
		if (fd < 0) {
			status = "OPT-OFF";
			snprintf(detail, sizeof(detail),
			         "/dev/hakios-audio unavailable (%s); boot with meizu_audio=1",
			         strerror(errno));
		} else {
			const uint8_t *ptr = (const uint8_t *)g_audio_tone_pcm;
			size_t written = 0u;
			bool io_err = false;
			while (written < total_bytes) {
				size_t chunk = total_bytes - written;
				ssize_t n;
				if (chunk > 4096u) {
					chunk = 4096u;
				}
				n = write(fd, ptr + written, chunk);
				if (n < 0) {
					if (errno == EINTR) {
						continue;
					}
					io_err = true;
					break;
				}
				if (n == 0) {
					io_err = true;
					break;
				}
				written += (size_t)n;
			}
			(void)close(fd);
			if (io_err) {
				status = "FAIL";
				snprintf(detail, sizeof(detail),
				         "write to /dev/hakios-audio failed at %zu/%zu B: %s",
				         written, total_bytes, strerror(errno));
			} else {
				snprintf(detail, sizeof(detail),
				         "played 440Hz -18dBFS %u ms tone to /dev/hakios-audio (%zu B, peak=%d)",
				         st.duration_ms, written, (int)st.peak_abs);
			}
		}
	}

	if (as_json) {
		pro7_strbuf_t sb;
		pro7_sb_init(&sb, g_out_buf, sizeof(g_out_buf));
		pro7_sb_puts(&sb, "{\"test\":\"audio_tone\",\"dry_run\":");
		pro7_sb_puts(&sb, dry_run ? "true" : "false");
		pro7_sb_puts(&sb, ",\"verdict\":");
		pro7_sb_put_json_str(&sb, status);
		pro7_sb_puts(&sb, ",\"freq_hz\":440,\"sample_rate\":48000,\"duration_ms\":");
		pro7_sb_put_u64(&sb, st.duration_ms);
		pro7_sb_puts(&sb, ",\"peak_abs\":");
		pro7_sb_put_i64(&sb, st.peak_abs);
		pro7_sb_puts(&sb, ",\"frames\":");
		pro7_sb_put_u64(&sb, frames);
		pro7_sb_puts(&sb, ",\"detail\":");
		pro7_sb_put_json_str(&sb, detail);
		pro7_sb_puts(&sb, "}\n");
		fputs(g_out_buf, stdout);
	} else {
		printf("[test-audio] %s: %s\n", status, detail);
	}
	return pro7_streq(status, "FAIL") ? 1 : 0;
}

static int
run_test_torch(uint32_t req_ms, uint32_t req_level, bool dry_run, bool as_json)
{
	pro7_torch_pulse_plan_t plan;
	const char *status = "PASS";
	char detail[192];

	pro7_plan_torch_pulse(req_ms, req_level, &plan);
	if (!plan.active) {
		status = "OPT-OFF";
		snprintf(detail, sizeof(detail), "zero duration or zero level requested (no-op)");
	} else if (dry_run) {
		snprintf(detail, sizeof(detail),
		         "dry-run: torch pulse planned %u ms (req %u ms, cap %u ms) @ level %u/1000 (clamped=%s)",
		         plan.effective_ms, plan.requested_ms, PRO7_TORCH_PULSE_MAX_MS,
		         plan.effective_level, (plan.clamped_ms || plan.clamped_level) ? "yes" : "no");
	} else {
		int fd = open("/dev/hakios-torch", O_RDWR);
		if (fd < 0) {
			status = "OPT-OFF";
			snprintf(detail, sizeof(detail),
			         "/dev/hakios-torch unavailable (%s); boot with meizu_torch=1",
			         strerror(errno));
		} else {
			uint32_t on_lvl  = plan.effective_level;
			uint32_t off_lvl = 0u;
			ssize_t w1 = write(fd, &on_lvl, sizeof(on_lvl));
			ssize_t w2;
			if (w1 == (ssize_t)sizeof(on_lvl)) {
				sleep_ms(plan.effective_ms);
			}
			/* Always extinguish LED before closing regardless of write result */
			w2 = write(fd, &off_lvl, sizeof(off_lvl));
			(void)close(fd);
			if (w1 != (ssize_t)sizeof(on_lvl)) {
				status = "FAIL";
				snprintf(detail, sizeof(detail),
				         "write to /dev/hakios-torch failed: %s (forced OFF rc=%ld)",
				         strerror(errno), (long)w2);
			} else if (w2 != (ssize_t)sizeof(off_lvl)) {
				status = "FAIL";
				snprintf(detail, sizeof(detail),
				         "torch OFF write failed after %u ms pulse: %s",
				         plan.effective_ms, strerror(errno));
			} else {
				snprintf(detail, sizeof(detail),
				         "pulsed /dev/hakios-torch for %u ms @ %u/1000 then forced OFF",
				         plan.effective_ms, plan.effective_level);
			}
		}
	}

	if (as_json) {
		pro7_strbuf_t sb;
		pro7_sb_init(&sb, g_out_buf, sizeof(g_out_buf));
		pro7_sb_puts(&sb, "{\"test\":\"torch_pulse\",\"dry_run\":");
		pro7_sb_puts(&sb, dry_run ? "true" : "false");
		pro7_sb_puts(&sb, ",\"verdict\":");
		pro7_sb_put_json_str(&sb, status);
		pro7_sb_puts(&sb, ",\"effective_ms\":");
		pro7_sb_put_u64(&sb, plan.effective_ms);
		pro7_sb_puts(&sb, ",\"max_cap_ms\":");
		pro7_sb_put_u64(&sb, PRO7_TORCH_PULSE_MAX_MS);
		pro7_sb_puts(&sb, ",\"effective_level\":");
		pro7_sb_put_u64(&sb, plan.effective_level);
		pro7_sb_puts(&sb, ",\"clamped_ms\":");
		pro7_sb_puts(&sb, plan.clamped_ms ? "true" : "false");
		pro7_sb_puts(&sb, ",\"detail\":");
		pro7_sb_put_json_str(&sb, detail);
		pro7_sb_puts(&sb, "}\n");
		fputs(g_out_buf, stdout);
	} else {
		printf("[test-torch] %s: %s\n", status, detail);
	}
	return pro7_streq(status, "FAIL") ? 1 : 0;
}

static int
run_test_ruca(bool dry_run, bool as_json)
{
	pro7_diag_raw_t raw;
	pro7_diag_report_t rep;

	if (dry_run) {
		pro7_fill_dryrun_snapshot(&raw);
	} else {
		collect_live_telemetry(&raw);
	}
	pro7_evaluate_all(&raw, &rep);

	{
		const pro7_subsys_result_t *r = &rep.items[PRO7_SUB_RUCA_POLICY];
		if (as_json) {
			pro7_strbuf_t sb;
			pro7_sb_init(&sb, g_out_buf, sizeof(g_out_buf));
			pro7_sb_puts(&sb, "{\"test\":\"ruca_policy\",\"dry_run\":");
			pro7_sb_puts(&sb, dry_run ? "true" : "false");
			pro7_sb_puts(&sb, ",\"verdict\":");
			pro7_sb_put_json_str(&sb, pro7_verdict_str(r->verdict));
			pro7_sb_puts(&sb, ",\"vayu_ruca_scoped\":");
			pro7_sb_put_i64(&sb, rep.bootargs.has_vayu_ruca_scoped ? rep.bootargs.vayu_ruca_scoped : -1);
			pro7_sb_puts(&sb, ",\"expected_pin\":\"" PRO7_RUCA_ROOT_SHA256_PIN "\"");
			pro7_sb_puts(&sb, ",\"dylib_exists\":");
			pro7_sb_puts(&sb, raw.ruca_dylib_exists ? "true" : "false");
			pro7_sb_puts(&sb, ",\"inject_conf_scoped\":");
			pro7_sb_puts(&sb, raw.ruca_inject_conf_scoped ? "true" : "false");
			pro7_sb_puts(&sb, ",\"detail\":");
			pro7_sb_put_json_str(&sb, r->detail);
			pro7_sb_puts(&sb, "}\n");
			fputs(g_out_buf, stdout);
		} else {
			printf("[test-ruca] %s: %s\n", pro7_verdict_str(r->verdict), r->detail);
			printf("  Expected pin: %s\n", PRO7_RUCA_ROOT_SHA256_PIN);
		}
		return (r->verdict == PRO7_VERDICT_FAIL) ? 1 : 0;
	}
}

static int
run_audit_launchd(bool dry_run, bool as_json)
{
	pro7_diag_raw_t raw;
	pro7_diag_report_t rep;

	if (dry_run) {
		pro7_fill_dryrun_snapshot(&raw);
	} else {
		collect_live_telemetry(&raw);
	}
	pro7_evaluate_all(&raw, &rep);

	{
		const pro7_subsys_result_t *d = &rep.items[PRO7_SUB_IOS_DAEMONS];
		if (as_json) {
			pro7_strbuf_t sb;
			pro7_sb_init(&sb, g_out_buf, sizeof(g_out_buf));
			pro7_sb_puts(&sb, "{\"test\":\"audit_launchd\",\"dry_run\":");
			pro7_sb_puts(&sb, dry_run ? "true" : "false");
			pro7_sb_puts(&sb, ",\"verdict\":");
			pro7_sb_put_json_str(&sb, pro7_verdict_str(d->verdict));
			pro7_sb_puts(&sb, ",\"disabled_hog_catalog\":");
			pro7_sb_put_u64(&sb, PRO7_LAUNCHD_DISABLED_HOG_COUNT);
			pro7_sb_puts(&sb, ",\"protected_daemon_catalog\":");
			pro7_sb_put_u64(&sb, PRO7_LAUNCHD_PROTECTED_COUNT);
			pro7_sb_puts(&sb, ",\"running_hogs\":");
			pro7_sb_put_u64(&sb, raw.launchd_running_hogs);
			pro7_sb_puts(&sb, ",\"SpringBoard\":");
			pro7_sb_puts(&sb, raw.proc_springboard ? "true" : "false");
			pro7_sb_puts(&sb, ",\"mediaremoted\":");
			pro7_sb_puts(&sb, raw.proc_mediaremoted ? "true" : "false");
			pro7_sb_puts(&sb, ",\"mediaserverd\":");
			pro7_sb_puts(&sb, raw.proc_mediaserverd ? "true" : "false");
			pro7_sb_puts(&sb, ",\"sweetd\":");
			pro7_sb_puts(&sb, raw.proc_sweetd ? "true" : "false");
			pro7_sb_puts(&sb, ",\"meizu_rear_iosd\":");
			pro7_sb_puts(&sb, raw.proc_meizu_rear_iosd ? "true" : "false");
			pro7_sb_puts(&sb, ",\"detail\":");
			pro7_sb_put_json_str(&sb, d->detail);
			pro7_sb_puts(&sb, "}\n");
			fputs(g_out_buf, stdout);
		} else {
			printf("[audit-launchd] %s: %s\n", pro7_verdict_str(d->verdict), d->detail);
			printf("  Calm profile catalog: %u disabled hogs, %u protected daemons\n",
			       (unsigned)PRO7_LAUNCHD_DISABLED_HOG_COUNT,
			       (unsigned)PRO7_LAUNCHD_PROTECTED_COUNT);
		}
		return (d->verdict == PRO7_VERDICT_FAIL) ? 1 : 0;
	}
}

static void
print_usage(FILE *fp)
{
	fprintf(fp,
	    "Usage: pro7_diag_ctl [status] [options]\n"
	    "Meizu PRO 7 (M1792L / MT6757CD) 25-Subsystem Diagnostics & Hardware Test CLI v" PRO7_DIAG_VERSION "\n\n"
	    "Modes:\n"
	    "  status                Probe all 25 PRO 7 subsystems & print dashboard (default)\n"
	    "  --test-rear           Draw 8-bar 240x536 RGB565 card on /dev/meizu-rear-fb\n"
	    "  --test-sensors        Read 5 samples from /dev/meizu-sensors\n"
	    "  --test-mali           Check RedwoodMali IOKit GET_PARAM (0x0880) + libOSMesa.8.dylib\n"
	    "  --test-audio          Play bounded 250ms 440Hz -18dBFS tone to /dev/hakios-audio\n"
	    "  --test-torch          Pulse /dev/hakios-torch (hard-capped <= 300ms)\n"
	    "  --test-ruca           Audit vayu_ruca_scoped=2 + libhakios.ruca.dylib\n"
	    "  --audit-launchd       Audit 49 disabled A53 hogs & 67 protected daemons\n\n"
	    "Options:\n"
	    "  --json                Emit strict RFC 8259 JSON output\n"
	    "  --no-color            Disable ANSI escape codes in table output\n"
	    "  --dry-run             Self-test with synthetic telemetry (zero hardware access)\n"
	    "  --ms N                Requested torch pulse duration in ms (clamped <= 300)\n"
	    "  --level N             Requested torch level 0..1000 (clamped <= 250)\n"
	    "  --version             Print version\n"
	    "  -h, --help            Print this help\n");
}

int
main(int argc, char **argv)
{
	cli_mode_t mode = MODE_STATUS;
	bool as_json = false;
	bool dry_run = false;
	bool no_color = false;
	uint32_t torch_ms = PRO7_TORCH_PULSE_DEFAULT_MS;
	uint32_t torch_level = PRO7_TORCH_LEVEL_DEFAULT;
	int i;

	for (i = 1; i < argc; i++) {
		const char *arg = argv[i];
		if (strcmp(arg, "status") == 0) {
			mode = MODE_STATUS;
		} else if (strcmp(arg, "--json") == 0) {
			as_json = true;
		} else if (strcmp(arg, "--dry-run") == 0) {
			dry_run = true;
		} else if (strcmp(arg, "--no-color") == 0) {
			no_color = true;
		} else if (strcmp(arg, "--test-rear") == 0) {
			mode = MODE_TEST_REAR;
		} else if (strcmp(arg, "--test-sensors") == 0) {
			mode = MODE_TEST_SENSORS;
		} else if (strcmp(arg, "--test-mali") == 0) {
			mode = MODE_TEST_MALI;
		} else if (strcmp(arg, "--test-audio") == 0) {
			mode = MODE_TEST_AUDIO;
		} else if (strcmp(arg, "--test-torch") == 0) {
			mode = MODE_TEST_TORCH;
		} else if (strcmp(arg, "--test-ruca") == 0) {
			mode = MODE_TEST_RUCA;
		} else if (strcmp(arg, "--audit-launchd") == 0) {
			mode = MODE_AUDIT_LAUNCHD;
		} else if (strcmp(arg, "--ms") == 0 && i + 1 < argc) {
			uint64_t v = 0u;
			const char *val = argv[++i];
			if (pro7_parse_u64(val, strlen(val), &v) && v <= 0xFFFFFFFFULL) {
				torch_ms = (uint32_t)v;
			}
		} else if (strcmp(arg, "--level") == 0 && i + 1 < argc) {
			uint64_t v = 0u;
			const char *val = argv[++i];
			if (pro7_parse_u64(val, strlen(val), &v) && v <= 0xFFFFFFFFULL) {
				torch_level = (uint32_t)v;
			}
		} else if (strcmp(arg, "--version") == 0) {
			printf("pro7_diag_ctl %s (%s)\n", PRO7_DIAG_VERSION, PRO7_DIAG_SCHEMA_VERSION);
			return 0;
		} else if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
			print_usage(stdout);
			return 0;
		} else {
			fprintf(stderr, "pro7_diag_ctl: unknown argument: %s\n", arg);
			print_usage(stderr);
			return 2;
		}
	}

	switch (mode) {
	case MODE_TEST_REAR:
		return run_test_rear(dry_run, as_json);
	case MODE_TEST_SENSORS:
		return run_test_sensors(dry_run, as_json);
	case MODE_TEST_MALI:
		return run_test_mali(dry_run, as_json);
	case MODE_TEST_AUDIO:
		return run_test_audio(dry_run, as_json);
	case MODE_TEST_TORCH:
		return run_test_torch(torch_ms, torch_level, dry_run, as_json);
	case MODE_TEST_RUCA:
		return run_test_ruca(dry_run, as_json);
	case MODE_AUDIT_LAUNCHD:
		return run_audit_launchd(dry_run, as_json);
	case MODE_STATUS:
	default:
		break;
	}

	/* Default / status mode (and full --dry-run self-test) */
	{
		pro7_diag_raw_t raw;
		pro7_diag_report_t rep;

		if (dry_run) {
			pro7_tone_stats_t tone_st;
			pro7_torch_pulse_plan_t torch_plan;
			uint32_t luma;
			uint32_t tone_frames;

			pro7_fill_dryrun_snapshot(&raw);

			/* Exercise all bounded test generators in --dry-run self-test */
			luma = pro7_generate_rear_test_card_rgb565(g_rear_test_fb, MEIZU_REAR_PIXELS);
			tone_frames = pro7_generate_test_tone_s16le(g_audio_tone_pcm,
			                                            PRO7_TONE_MAX_FRAMES,
			                                            PRO7_TONE_DURATION_MS,
			                                            &tone_st);
			pro7_plan_torch_pulse(999u, 1000u, &torch_plan);
			if (luma == 0u || luma > 140u ||
			    tone_frames != PRO7_TONE_MAX_FRAMES ||
			    tone_st.peak_abs <= 0 || tone_st.peak_abs > PRO7_TONE_PEAK_HARD_CAP ||
			    torch_plan.effective_ms != PRO7_TORCH_PULSE_MAX_MS ||
			    !torch_plan.clamped_ms) {
				fprintf(stderr, "pro7_diag_ctl: dry-run internal generator self-check failed\n");
				return 1;
			}
		} else {
			collect_live_telemetry(&raw);
		}

		pro7_evaluate_all(&raw, &rep);

		if (as_json) {
			(void)pro7_format_json(&raw, &rep, dry_run, g_out_buf, sizeof(g_out_buf));
			fputs(g_out_buf, stdout);
		} else {
			bool use_ansi = (!no_color) && (isatty(STDOUT_FILENO) != 0);
			(void)pro7_format_table(&rep, use_ansi, g_out_buf, sizeof(g_out_buf));
			fputs(g_out_buf, stdout);
		}
		return (rep.overall == PRO7_VERDICT_FAIL) ? 1 : 0;
	}
}
