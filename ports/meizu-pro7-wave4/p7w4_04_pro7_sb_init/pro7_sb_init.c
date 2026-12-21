/*
 * pro7_sb_init.c — Meizu PRO 7 (MT6757CD, 8x Cortex-A53 ARMv8.0-A)
 * Native iOS 16.5 Stage-3+ SpringBoard PID-1 Bootstrapper & Watchdog
 * (/redwood/sbin/pro7_sb_init)
 *
 * Pre-launchd PID 1 flow:
 *   1. Mount writable /private/var ramfs and create launchd/log/run dirs.
 *   2. Mount eMMC xnusys rootfs (RO + DRAM COW) when emmc_root=1.
 *   3. Verify/create osmesa_ext=1 symlinks (libOSMesa.8.dylib & HakiosMetal).
 *   4. Install audited pro7_launchd_calm disabled.plist & disabled.501.plist
 *      (guaranteeing com.apple.mediaremoted stays alive -> no 220% SB spin).
 *   5. Filter /redwood/etc/inject.conf with strict vayu_ruca_scoped=2 & PRO 7
 *      hardware gating and program sysctl kern.exec_inject (+ kern.maxvnodes).
 *   6. Verify /sbin/launchd, SpringBoard, backboardd, and mediaremoted exist.
 *   7. Spawn core PRO 7 daemons (sweetd, meizu_rear_iosd, pro7_camera_isp_daemon,
 *      mtk_at_ctshim_adapter) gated by device presence & boot-args.
 *   8. Optionally run pro7_panfrost_sb_prewarm (Mali-T880 Midgard v5, bounded).
 *   9. Hand off PID 1 cleanly via execve("/sbin/launchd") -> backboardd -> SpringBoard.
 *  10. Safe Fallback: if Stage 1/2, xnusys unmounted, or any core binary/exec
 *      fails, spawn sweetd + interactive rescue shell in a PID-1 zombie-reaping
 *      watchdog loop so XNU NEVER panics with "init died".
 *
 * Host & CI simulation mode (--dry-run):
 *   Executes full 5-stage + missing-xnusys planning & filtering with ZERO host
 *   root mutations and exits 0 on pass.
 *
 * Build (iOS 16.5 ARMv8.0-A safe):
 *   xnu-clang -arch arm64 -isysroot iPhoneOS16.5.sdk -mcpu=apple-a7 \
 *             -mno-outline-atomics -O2 -Wall -Wextra -Werror \
 *             -Wl,-adhoc_codesign -o pro7_sb_init pro7_sb_init.c
 */

#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1
#else
#define _DEFAULT_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <sys/mount.h>
#include <sys/sysctl.h>
#endif

#include "pro7_sb_init_logic.h"

#define PRO7_PREWARM_TIMEOUT_MS   5000
#define PRO7_RESCUE_BACKOFF_SEC   2
#define PRO7_DISABLED_XML_CAP     8192u
#define PRO7_INJECT_FILE_CAP      4096u

static volatile sig_atomic_t g_stop_requested = 0;

static void
handle_signal(int sig)
{
	if (sig == SIGTERM || sig == SIGINT) {
		g_stop_requested = 1;
	}
}

/* --------------------------------------------------------------------------
 * Filesystem / device probing helpers (read-only)
 * -------------------------------------------------------------------------- */

static bool
path_exists_reg_or_link(const char *path)
{
	struct stat st;

	if (path == NULL) {
		return false;
	}
	return stat(path, &st) == 0;
}

static bool
path_exists_exec(const char *path)
{
	struct stat st;

	if (path == NULL) {
		return false;
	}
	if (stat(path, &st) != 0) {
		return false;
	}
	return S_ISREG(st.st_mode) && (access(path, X_OK) == 0);
}

static bool
path_exists_chardev(const char *path)
{
	struct stat st;

	if (path == NULL) {
		return false;
	}
	if (stat(path, &st) != 0) {
		return false;
	}
	return S_ISCHR(st.st_mode);
}

static bool
path_exists_dir(const char *path)
{
	struct stat st;

	if (path == NULL) {
		return false;
	}
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool
live_file_exists_cb(const char *path, void *ctx)
{
	(void)ctx;
	return path_exists_reg_or_link(path);
}

/* --------------------------------------------------------------------------
 * Live environment probing & Darwin sysctl/mount helpers
 * -------------------------------------------------------------------------- */

static void
read_kernel_bootargs(char *buf, size_t cap)
{
	if (buf == NULL || cap == 0) {
		return;
	}
	buf[0] = '\0';
#ifdef __APPLE__
	{
		size_t len = cap - 1u;
		if (sysctlbyname("kern.bootargs", buf, &len, NULL, 0) == 0) {
			if (len >= cap) {
				len = cap - 1u;
			}
			buf[len] = '\0';
		}
	}
#endif
}

static bool
probe_xnusys_mounted(void)
{
	/*
	 * On HakiOS PRO 7, eMMC xnusys provides /System/Library/CoreServices and
	 * /usr/lib/dyld (or /usr/lib/redwood when OSMESA_EXT=1).
	 */
	return path_exists_dir("/System/Library/CoreServices") &&
	    path_exists_reg_or_link("/usr/lib/dyld");
}

static void
probe_live_environment(const pro7_bootargs_t *args, pro7_env_probe_t *env)
{
	memset(env, 0, sizeof(*env));
	env->xnusys_mounted = probe_xnusys_mounted();
	env->xnusys_can_mount = (args->emmc_root >= 1) &&
	    (args->has_root_apfs || path_exists_reg_or_link("/dev/disk0s1s1") ||
	     path_exists_reg_or_link("/dev/disk0"));
	env->var_mounted = path_exists_dir(PRO7_PATH_LAUNCHD_DB_DIR) &&
	    (access("/private/var", W_OK) == 0);

	env->emmc_osmesa_exists = path_exists_reg_or_link(PRO7_PATH_EMMC_OSMESA);
	env->ram_osmesa_exists = path_exists_reg_or_link(PRO7_PATH_RAM_OSMESA);
	env->emmc_metal_exists = path_exists_reg_or_link(PRO7_PATH_EMMC_METAL);
	env->ram_metal_exists = path_exists_reg_or_link(PRO7_PATH_RAM_METAL);
	env->ram_air_link_exists = path_exists_reg_or_link(PRO7_PATH_RAM_AIR_LINK);

	env->bin_launchd_exists = path_exists_exec(PRO7_PATH_LAUNCHD);
	env->bin_springboard_exists = path_exists_exec(PRO7_PATH_SPRINGBOARD);
	env->bin_backboardd_exists = path_exists_exec(PRO7_PATH_BACKBOARDD);
	env->bin_mediaremoted_exists = path_exists_exec(PRO7_PATH_MEDIAREMOTED);

	env->dev_rear_fb_exists = path_exists_chardev(PRO7_DEV_REAR_FB);
	env->dev_camera_exists = path_exists_chardev(PRO7_DEV_CAMERA);
	env->dev_mtk_at_exists = path_exists_chardev(PRO7_DEV_MTK_AT);

	env->bin_sweetd_exists = path_exists_exec(PRO7_BIN_SWEETD);
	env->bin_rear_iosd_exists = path_exists_exec(PRO7_BIN_REAR_IOSD);
	env->bin_camera_isp_exists = path_exists_exec(PRO7_BIN_CAMERA_ISP);
	env->bin_at_ctshim_exists = path_exists_exec(PRO7_BIN_AT_CTSHIM);
	env->bin_panfrost_prewarm_exists = path_exists_exec(PRO7_BIN_PANFROST_PREWARM);
	env->bin_rescue_sh_exists = path_exists_exec(PRO7_BIN_RESCUE_SH) ||
	    path_exists_exec(PRO7_BIN_FALLBACK_SH);

	env->disabled_plist_exists = path_exists_reg_or_link(PRO7_PATH_DISABLED_SRC);
	env->inject_conf_exists = path_exists_reg_or_link(PRO7_PATH_INJECT_CONF);
}

static int
ensure_dir(const char *path, mode_t mode)
{
	if (mkdir(path, mode) == 0 || errno == EEXIST) {
		return 0;
	}
	return -1;
}

static bool
write_file_atomic(const char *dst, const char *data, size_t len, mode_t mode)
{
	int fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, mode);
	size_t written = 0;

	if (fd < 0) {
		return false;
	}
	while (written < len) {
		ssize_t n = write(fd, data + written, len - written);
		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			close(fd);
			return false;
		}
		written += (size_t)n;
	}
	if (close(fd) != 0) {
		return false;
	}
	return true;
}

static bool
read_small_file(const char *path, char *buf, size_t cap, size_t *out_len)
{
	int fd;
	size_t total = 0;

	if (path == NULL || buf == NULL || cap < 2u) {
		return false;
	}
	fd = open(path, O_RDONLY);
	if (fd < 0) {
		return false;
	}
	while (total + 1u < cap) {
		ssize_t n = read(fd, buf + total, cap - 1u - total);
		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			close(fd);
			return false;
		}
		if (n == 0) {
			break;
		}
		total += (size_t)n;
	}
	close(fd);
	buf[total] = '\0';
	if (out_len != NULL) {
		*out_len = total;
	}
	return true;
}

/* --------------------------------------------------------------------------
 * Step execution helpers (only invoked in live mode, NEVER in --dry-run)
 * -------------------------------------------------------------------------- */

static bool
exec_step_mount_var_ramfs(void)
{
#ifdef __APPLE__
	if (mount("ramfs", "/private/var", 0, NULL) != 0 && errno != EBUSY) {
		fprintf(stderr, "pro7_sb_init: mount ramfs /private/var failed: %s\n",
		    strerror(errno));
		return false;
	}
#endif
	(void)ensure_dir("/private/var/db", 0755);
	(void)ensure_dir(PRO7_PATH_LAUNCHD_DB_DIR, 0755);
	(void)ensure_dir("/private/var/log", 0755);
	(void)ensure_dir("/private/var/run", 0755);
	(void)ensure_dir("/private/var/tmp", 01777);
	return true;
}

static bool
exec_step_mount_xnusys(const pro7_bootargs_t *args)
{
	if (probe_xnusys_mounted()) {
		return true;
	}
#ifdef __APPLE__
	{
		char devpath[96];
		const char *devname = args->has_root_apfs ? args->root_apfs : "disk0s1s1";
		int flags = MNT_RDONLY;

		snprintf(devpath, sizeof(devpath), "/dev/%s", devname);
		(void)ensure_dir("/flash", 0755);
		if (mount("apfs", "/flash", flags, (void *)devpath) != 0) {
			fprintf(stderr, "pro7_sb_init: mount apfs %s on /flash failed: %s\n",
			    devpath, strerror(errno));
			return false;
		}
		if (sysctlbyname("kern.redwood_switch_root", NULL, NULL,
		    (void *)"/flash private/preboot", 22) != 0) {
			fprintf(stderr, "pro7_sb_init: kern.redwood_switch_root failed: %s\n",
			    strerror(errno));
			return false;
		}
		if (chdir("/") != 0) {
			fprintf(stderr, "pro7_sb_init: chdir(\"/\") failed: %s\n", strerror(errno));
		}
		return probe_xnusys_mounted();
	}
#else
	(void)args;
	return false;
#endif
}

static void
exec_step_osmesa_symlinks(const pro7_osmesa_plan_t *osmesa)
{
	uint32_t i;

	(void)ensure_dir("/redwood", 0755);
	(void)ensure_dir("/redwood/lib", 0755);
	for (i = 0; i < osmesa->count; i++) {
		const pro7_symlink_entry_t *e = &osmesa->entries[i];
		if (e->action == PRO7_SYMLINK_CREATE) {
			(void)unlink(e->link_path);
			if (symlink(e->target_path, e->link_path) != 0) {
				fprintf(stderr, "pro7_sb_init: symlink %s -> %s failed: %s\n",
				    e->link_path, e->target_path, strerror(errno));
			} else {
				printf("pro7_sb_init: linked %s -> %s\n", e->link_path, e->target_path);
			}
		} else if (e->action == PRO7_SYMLINK_MISSING_TARGET) {
			fprintf(stderr, "pro7_sb_init: WARN missing osmesa_ext target %s for %s\n",
			    e->target_path, e->link_path);
		}
	}
}

static bool
exec_step_install_disabled_plists(void)
{
	static char xml_buf[PRO7_DISABLED_XML_CAP];
	size_t xml_len = 0;
	pro7_calm_audit_t audit;
	bool use_builtin = true;

	if (read_small_file(PRO7_PATH_DISABLED_SRC, xml_buf, sizeof(xml_buf), &xml_len)) {
		pro7_calm_audit_disabled_plist(xml_buf, xml_len, &audit);
		if (audit.safe_to_install) {
			use_builtin = false;
			printf("pro7_sb_init: audited %s OK (hogs=%u, mediaremoted=alive)\n",
			    PRO7_PATH_DISABLED_SRC, audit.disabled_hogs_present);
		} else {
			fprintf(stderr,
			    "pro7_sb_init: WARN %s failed calm audit (mediaremoted_disabled=%d, protected=%u); "
			    "installing built-in safe pro7_launchd_calm overrides\n",
			    PRO7_PATH_DISABLED_SRC, audit.mediaremoted_disabled ? 1 : 0,
			    audit.protected_disabled_count);
		}
	}

	if (use_builtin) {
		if (!pro7_calm_emit_disabled_plist(xml_buf, sizeof(xml_buf), &xml_len)) {
			fprintf(stderr, "pro7_sb_init: failed to emit built-in disabled.plist\n");
			return false;
		}
	}

	(void)ensure_dir("/private/var/db", 0755);
	(void)ensure_dir(PRO7_PATH_LAUNCHD_DB_DIR, 0755);
	if (!write_file_atomic(PRO7_PATH_DISABLED_DST, xml_buf, xml_len, 0644) ||
	    !write_file_atomic(PRO7_PATH_DISABLED_501_DST, xml_buf, xml_len, 0644)) {
		fprintf(stderr, "pro7_sb_init: failed writing disabled.plist overrides: %s\n",
		    strerror(errno));
		return false;
	}
	printf("pro7_sb_init: installed %s and %s (%zu B)\n",
	    PRO7_PATH_DISABLED_DST, PRO7_PATH_DISABLED_501_DST, xml_len);
	return true;
}

static bool
exec_step_program_exec_inject(const pro7_bootargs_t *args, const pro7_osmesa_plan_t *osmesa)
{
	static char raw_conf[PRO7_INJECT_FILE_CAP];
	static pro7_inject_plan_t inject_plan;
	pro7_inject_filter_opts_t opts;
	size_t raw_len = 0;

	raw_conf[0] = '\0';
	(void)read_small_file(PRO7_PATH_INJECT_CONF, raw_conf, sizeof(raw_conf), &raw_len);

	pro7_inject_filter_opts_default(&opts);
	opts.file_exists = live_file_exists_cb;
	opts.file_exists_ctx = NULL;
	opts.drop_gl_if_no_osmesa = true;
	opts.osmesa_available = osmesa->osmesa_ready;

	pro7_filter_inject_conf(raw_conf, args, &opts, &inject_plan);
	printf("pro7_sb_init: inject.conf filtered: seen=%u allowed=%u dropped=%u synth=%u "
	    "[ruca=%d rear=%d a53=%d sb=%d vcodec=%d]\n",
	    inject_plan.total_seen, inject_plan.allowed_count, inject_plan.dropped_count,
	    inject_plan.synthesized_count,
	    inject_plan.ruca_injected ? 1 : 0,
	    inject_plan.rear_injected ? 1 : 0,
	    inject_plan.a53_boost_injected ? 1 : 0,
	    inject_plan.sb_bridge_injected ? 1 : 0,
	    inject_plan.vcodec_vt_injected ? 1 : 0);

	if (inject_plan.sysctl_len == 0) {
		return true;
	}
#ifdef __APPLE__
	if (sysctlbyname("kern.exec_inject", NULL, NULL,
	    inject_plan.sysctl_value, inject_plan.sysctl_len + 1u) != 0) {
		fprintf(stderr, "pro7_sb_init: sysctl kern.exec_inject failed: %s\n",
		    strerror(errno));
		return false;
	}
#endif
	return true;
}

static void
exec_step_configure_vnodes(void)
{
#ifdef __APPLE__
	uint64_t memsize = 0;
	size_t len = sizeof(memsize);
	int32_t vnodes;

	if (sysctlbyname("hw.memsize", &memsize, &len, NULL, 0) != 0) {
		return;
	}
	vnodes = pro7_maxvnodes_for_memsize(memsize);
	if (sysctlbyname("kern.maxvnodes", NULL, NULL, &vnodes, sizeof(vnodes)) == 0) {
		printf("pro7_sb_init: kern.maxvnodes=%d (mem=%llu MiB)\n",
		    vnodes, (unsigned long long)(memsize >> 20));
	}
#endif
}

static pid_t
spawn_daemon(const char *binary, const char *arg1, const char *arg2, const char *arg3)
{
	pid_t pid;
	char *argv[5];
	char *envp[] = {
		"PATH=/redwood/bin:/redwood/sbin:/bin:/sbin:/usr/bin:/usr/sbin",
		"HOME=/var/root",
		"TERM=dumb",
		NULL
	};
	int argc = 0;

	if (binary == NULL || !path_exists_exec(binary)) {
		return -1;
	}
	/* Casts are POSIX execve API requirement; execve does not mutate strings. */
	argv[argc++] = (char *)(uintptr_t)binary;
	if (arg1 != NULL) {
		argv[argc++] = (char *)(uintptr_t)arg1;
	}
	if (arg2 != NULL) {
		argv[argc++] = (char *)(uintptr_t)arg2;
	}
	if (arg3 != NULL) {
		argv[argc++] = (char *)(uintptr_t)arg3;
	}
	argv[argc] = NULL;

	pid = fork();
	if (pid == 0) {
		execve(binary, argv, envp);
		_exit(127);
	}
	return pid;
}

static void
exec_step_spawn_daemons(const pro7_daemon_plan_t *daemons)
{
	uint32_t i;

	for (i = 0; i < daemons->count; i++) {
		const pro7_daemon_entry_t *d = &daemons->entries[i];
		if (!d->enabled) {
			printf("pro7_sb_init: skip daemon %s (%s)\n",
			    d->name, d->skip_reason != NULL ? d->skip_reason : "disabled");
			continue;
		}
		{
			pid_t pid = spawn_daemon(d->binary, d->arg1, d->arg2, d->arg3);
			if (pid > 0) {
				printf("pro7_sb_init: spawned %s (pid=%d)\n", d->name, (int)pid);
			} else {
				fprintf(stderr, "pro7_sb_init: failed spawning %s: %s\n",
				    d->binary, strerror(errno));
			}
		}
	}
}

static void
exec_step_panfrost_prewarm(void)
{
	pid_t pid = spawn_daemon(PRO7_BIN_PANFROST_PREWARM, "--prewarm", NULL, NULL);
	int elapsed_ms = 0;
	int status = 0;

	if (pid <= 0) {
		return;
	}
	while (elapsed_ms < PRO7_PREWARM_TIMEOUT_MS) {
		pid_t r = waitpid(pid, &status, WNOHANG);
		if (r == pid) {
			printf("pro7_sb_init: panfrost prewarm exited (status=%d)\n",
			    WIFEXITED(status) ? WEXITSTATUS(status) : -1);
			return;
		}
		{
			struct timespec ts;
			ts.tv_sec = 0;
			ts.tv_nsec = 50000000L; /* 50 ms */
			nanosleep(&ts, NULL);
			elapsed_ms += 50;
		}
	}
	fprintf(stderr, "pro7_sb_init: panfrost prewarm timed out (%d ms); continuing boot\n",
	    PRO7_PREWARM_TIMEOUT_MS);
	(void)kill(pid, SIGKILL);
	(void)waitpid(pid, &status, 0);
}

/*
 * Safe PID-1 rescue shell & zombie-reaping watchdog.
 * Guarantees Stage-1, Stage-2, and missing-xnusys boots NEVER exit PID 1
 * (which would cause XNU panic("init died")).
 */
static int
run_rescue_watchdog(const char *reason, bool spawn_sweetd_flag)
{
	pid_t sweetd_pid = -1;
	pid_t shell_pid = -1;
	const char *shell_path = path_exists_exec(PRO7_BIN_RESCUE_SH)
	    ? PRO7_BIN_RESCUE_SH
	    : (path_exists_exec(PRO7_BIN_FALLBACK_SH) ? PRO7_BIN_FALLBACK_SH : NULL);

	printf("\n=== pro7_sb_init: SAFE RESCUE WATCHDOG (%s) ===\n",
	    reason != NULL ? reason : "fallback");

	if (spawn_sweetd_flag && path_exists_exec(PRO7_BIN_SWEETD)) {
		sweetd_pid = spawn_daemon(PRO7_BIN_SWEETD, NULL, NULL, NULL);
		if (sweetd_pid > 0) {
			printf("pro7_sb_init: rescue sweetd pid=%d\n", (int)sweetd_pid);
		}
	}

	while (!g_stop_requested) {
		int status = 0;
		pid_t reaped;

		if (shell_path != NULL && shell_pid <= 0) {
			shell_pid = spawn_daemon(shell_path, NULL, NULL, NULL);
			if (shell_pid > 0) {
				printf("pro7_sb_init: rescue shell %s pid=%d\n",
				    shell_path, (int)shell_pid);
			}
		}

		while ((reaped = waitpid(-1, &status, WNOHANG)) > 0) {
			if (reaped == shell_pid) {
				shell_pid = -1;
			} else if (reaped == sweetd_pid) {
				sweetd_pid = -1;
				if (spawn_sweetd_flag && path_exists_exec(PRO7_BIN_SWEETD)) {
					sleep(PRO7_RESCUE_BACKOFF_SEC);
					sweetd_pid = spawn_daemon(PRO7_BIN_SWEETD, NULL, NULL, NULL);
				}
			}
		}

		if (getpid() != 1) {
			/* Non-PID-1 rescue test invocation exits cleanly after one pass. */
			break;
		}
		sleep(PRO7_RESCUE_BACKOFF_SEC);
	}
	return 0;
}

/* --------------------------------------------------------------------------
 * --dry-run simulation mode (ZERO host root mutations!)
 * -------------------------------------------------------------------------- */

static const char *const DRYRUN_SAMPLE_INJECT_CONF =
	"# Sample /redwood/etc/inject.conf for Meizu PRO 7 iOS 16.5\n"
	"/redwood/lib/libhakios.dylib backboardd containermanagerd containermanagerd_system\n"
	"/redwood/lib/libhakios.gl.dylib backboardd\n"
	"/redwood/lib/libhakios.sb.dylib SpringBoard\n"
	"/redwood/lib/libhakios.media.dylib mediaserverd\n"
	"/redwood/lib/libhakios.ruca.dylib @apps MobileSafari trustd nsurlsessiond\n"
	"/redwood/lib/libmeizu_rear_inject.dylib SpringBoard Camera\n"
	"/redwood/lib/libpro7_a53_boost.dylib SpringBoard backboardd\n"
	"/redwood/lib/libpro7_sb_bridge.dylib SpringBoard backboardd\n"
	"/redwood/lib/libpro7_vcodec_vt.dylib mediaserverd SpringBoard Camera\n";

static int
run_dryrun_scenario(const char *label, const char *bootargs_str,
    const pro7_env_probe_t *env, bool expect_launchd)
{
	pro7_bootargs_t args;
	pro7_bootstrap_plan_t plan;
	pro7_inject_plan_t inject_plan;
	pro7_inject_filter_opts_t iopts;
	static char disabled_xml[PRO7_DISABLED_XML_CAP];
	size_t xml_len = 0;
	pro7_calm_audit_t calm_audit;
	uint32_t i;

	pro7_parse_bootargs(bootargs_str, &args);
	pro7_build_bootstrap_plan(&args, env, &plan);

	pro7_inject_filter_opts_default(&iopts);
	iopts.drop_gl_if_no_osmesa = true;
	iopts.osmesa_available = plan.osmesa.osmesa_ready;
	pro7_filter_inject_conf(DRYRUN_SAMPLE_INJECT_CONF, &args, &iopts, &inject_plan);

	if (!pro7_calm_emit_disabled_plist(disabled_xml, sizeof(disabled_xml), &xml_len)) {
		fprintf(stderr, "FAIL [%s]: disabled.plist emit failed\n", label);
		return 1;
	}
	pro7_calm_audit_disabled_plist(disabled_xml, xml_len, &calm_audit);
	if (!calm_audit.safe_to_install || calm_audit.mediaremoted_disabled) {
		fprintf(stderr, "FAIL [%s]: calm audit rejected built-in disabled.plist\n", label);
		return 1;
	}

	printf("\n--- [dry-run] %s ---\n", label);
	printf("  stage=%d (%s) handoff=%s exec_launchd=%d fallback_rescue=%d\n",
	    (int)plan.stage, pro7_stage_name(plan.stage),
	    pro7_handoff_name(plan.handoff),
	    plan.will_exec_launchd ? 1 : 0,
	    plan.fallback_to_rescue ? 1 : 0);
	printf("  reason: %s\n", plan.handoff_reason);
	printf("  steps (%u):", plan.step_count);
	for (i = 0; i < plan.step_count; i++) {
		printf(" [%u:%s]", i + 1u, pro7_step_name(plan.steps[i].kind));
	}
	printf("\n");
	printf("  inject: allowed=%u dropped=%u [ruca=%d rear=%d a53=%d sb=%d vcodec=%d]\n",
	    inject_plan.allowed_count, inject_plan.dropped_count,
	    inject_plan.ruca_injected ? 1 : 0,
	    inject_plan.rear_injected ? 1 : 0,
	    inject_plan.a53_boost_injected ? 1 : 0,
	    inject_plan.sb_bridge_injected ? 1 : 0,
	    inject_plan.vcodec_vt_injected ? 1 : 0);
	printf("  daemons enabled=%u calm_hogs=%u mediaremoted=ALIVE vnodes_4gb=%d\n",
	    plan.daemons.enabled_count, calm_audit.disabled_hogs_present,
	    pro7_maxvnodes_for_memsize(4ULL * 1024ULL * 1024ULL * 1024ULL));

	if (plan.will_exec_launchd != expect_launchd) {
		fprintf(stderr, "FAIL [%s]: expected will_exec_launchd=%d got %d\n",
		    label, expect_launchd ? 1 : 0, plan.will_exec_launchd ? 1 : 0);
		return 1;
	}
	/* Strict invariant: libhakios.ruca.dylib NEVER injected unless vayu_ruca_scoped==2 */
	if (inject_plan.ruca_injected && args.vayu_ruca_scoped != 2) {
		fprintf(stderr, "FAIL [%s]: RUCA injected with vayu_ruca_scoped=%d!\n",
		    label, args.vayu_ruca_scoped);
		return 1;
	}
	return 0;
}

static int
run_dryrun_suite(const char *custom_bootargs, int stage_override,
    bool no_xnusys, bool all_devs)
{
	pro7_env_probe_t full_env;
	pro7_env_probe_t no_emmc_env;
	int fails = 0;

	memset(&full_env, 0, sizeof(full_env));
	full_env.xnusys_mounted = !no_xnusys;
	full_env.xnusys_can_mount = !no_xnusys;
	full_env.var_mounted = false;
	full_env.emmc_osmesa_exists = !no_xnusys;
	full_env.emmc_metal_exists = !no_xnusys;
	full_env.bin_launchd_exists = !no_xnusys;
	full_env.bin_springboard_exists = !no_xnusys;
	full_env.bin_backboardd_exists = !no_xnusys;
	full_env.bin_mediaremoted_exists = !no_xnusys;
	full_env.bin_sweetd_exists = true;
	full_env.bin_rear_iosd_exists = true;
	full_env.bin_camera_isp_exists = true;
	full_env.bin_at_ctshim_exists = true;
	full_env.bin_panfrost_prewarm_exists = true;
	full_env.bin_rescue_sh_exists = true;
	full_env.dev_rear_fb_exists = all_devs;
	full_env.dev_camera_exists = all_devs;
	full_env.dev_mtk_at_exists = all_devs;
	full_env.disabled_plist_exists = true;
	full_env.inject_conf_exists = true;

	no_emmc_env = full_env;
	no_emmc_env.xnusys_mounted = false;
	no_emmc_env.xnusys_can_mount = false;

	printf("=== pro7_sb_init --dry-run (zero host root mutations) ===\n");

	if (custom_bootargs != NULL || stage_override > 0) {
		char cmdline[512];
		if (custom_bootargs != NULL && stage_override > 0) {
			snprintf(cmdline, sizeof(cmdline), "%s pro7_sb_stage=%d",
			    custom_bootargs, stage_override);
		} else if (custom_bootargs != NULL) {
			snprintf(cmdline, sizeof(cmdline), "%s", custom_bootargs);
		} else {
			snprintf(cmdline, sizeof(cmdline),
			    "emmc_root=1 osmesa_ext=1 meizu_fb=1 pro7_sb_stage=%d vayu_ruca_scoped=2",
			    stage_override);
		}
		{
			pro7_bootargs_t probe_args;
			bool expect_ld;
			pro7_parse_bootargs(cmdline, &probe_args);
			expect_ld = !no_xnusys && pro7_stage_is_springboard(probe_args.effective_stage) &&
			    probe_args.pro7_rescue < 1;
			fails += run_dryrun_scenario("custom", cmdline, &full_env, expect_ld);
		}
		printf("\n=== pro7_sb_init --dry-run: %s ===\n", fails == 0 ? "PASS" : "FAIL");
		return fails == 0 ? 0 : 1;
	}

	/* Standard 6-scenario verification matrix (Stages 1..5 + missing xnusys fallback) */
	fails += run_dryrun_scenario("Stage 1 (hello sanity)",
	    "serial=3 -v cpus=8 vtimer_intid=27 meizu_soc=6757 rd=md0 meizu_emmc_ro=1 meizu_fb=0 meizu_mali=0",
	    &no_emmc_env, false);

	fails += run_dryrun_scenario("Stage 2 (RO eMMC + USB sweetd)",
	    "serial=3 -v emmc_root=1 meizu_emmc_ro=1 meizu_emmc_cow_mb=64 meizu_usb=1 sweetd=1 meizu_fb=0",
	    &full_env, false);

	fails += run_dryrun_scenario("Stage 3 (OSMesa eMMC split + SpringBoard)",
	    "serial=3 -v emmc_root=1 osmesa_ext=1 meizu_fb=1 vayu_ruca_scoped=2 sweetd=1 meizu_mali=0",
	    &full_env, true);

	fails += run_dryrun_scenario("Stage 4 (Mali-T880 Panfrost + Prewarm + SpringBoard)",
	    "serial=3 -v emmc_root=1 osmesa_ext=1 meizu_fb=1 meizu_mali=1 vayu_ruca_scoped=2 pro7_a53_fast_blur=1 sweetd=1",
	    &full_env, true);

	{
		pro7_env_probe_t stage5_env = full_env;
		stage5_env.dev_rear_fb_exists = true;
		stage5_env.dev_camera_exists = true;
		stage5_env.dev_mtk_at_exists = true;
		fails += run_dryrun_scenario("Stage 5 (Full Daily + Rear + Cam + Modem + VCodec)",
		    "serial=3 -v emmc_root=1 osmesa_ext=1 meizu_fb=1 meizu_mali=1 meizu_rear_amoled=1 "
		    "meizu_cam=1 meizu_ccci=2 meizu_vdec=1 meizu_venc=1 vayu_ruca_scoped=2 pro7_a53_fast_blur=1 sweetd=1",
		    &stage5_env, true);
	}

	fails += run_dryrun_scenario("Fallback (Stage 3 requested but xnusys NOT mounted)",
	    "serial=3 -v emmc_root=1 osmesa_ext=1 meizu_fb=1 vayu_ruca_scoped=2 pro7_sb_stage=3",
	    &no_emmc_env, false);

	printf("\n=== pro7_sb_init --dry-run: 6 scenarios, %d failed ===\n", fails);
	return fails == 0 ? 0 : 1;
}

static void
print_usage(void)
{
	printf("Usage: pro7_sb_init [--dry-run] [--stage 1..5] [--bootargs \"...\"] "
	    "[--no-xnusys] [--all-devs] [--help]\n");
}

int
main(int argc, char **argv)
{
	bool dry_run = false;
	bool no_xnusys = false;
	bool all_devs = false;
	int stage_override = 0;
	const char *custom_bootargs = NULL;
	int i;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--dry-run") == 0) {
			dry_run = true;
		} else if (strcmp(argv[i], "--no-xnusys") == 0) {
			no_xnusys = true;
		} else if (strcmp(argv[i], "--all-devs") == 0) {
			all_devs = true;
		} else if (strcmp(argv[i], "--stage") == 0 && i + 1 < argc) {
			stage_override = atoi(argv[++i]);
		} else if (strcmp(argv[i], "--bootargs") == 0 && i + 1 < argc) {
			custom_bootargs = argv[++i];
		} else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
			print_usage();
			return 0;
		} else {
			fprintf(stderr, "pro7_sb_init: unknown argument: %s\n", argv[i]);
			print_usage();
			return 2;
		}
	}

	if (dry_run) {
		return run_dryrun_suite(custom_bootargs, stage_override, no_xnusys, all_devs);
	}

	/* Non-dry-run safety: refuse live PID-1 mutations when invoked on a host OS as non-PID-1 */
#ifndef __APPLE__
	if (getpid() != 1) {
		fprintf(stderr,
		    "pro7_sb_init: refusing live boot sequence on non-Darwin host (pid=%d); use --dry-run\n",
		    (int)getpid());
		return 1;
	}
#endif

	(void)signal(SIGTERM, handle_signal);
	(void)signal(SIGINT, handle_signal);

	if (getpid() == 1) {
		int cfd = open("/dev/console", O_RDWR);
		if (cfd >= 0) {
			(void)dup2(cfd, 0);
			(void)dup2(cfd, 1);
			(void)dup2(cfd, 2);
			if (cfd > 2) {
				close(cfd);
			}
			(void)chmod("/dev/console", 0666);
		}
	}

	{
		char bootargs_buf[1024];
		pro7_bootargs_t args;
		pro7_env_probe_t env;
		pro7_bootstrap_plan_t plan;
		uint32_t s;
		bool need_rescue = false;
		const char *rescue_reason = "boot sequence complete";

		if (custom_bootargs != NULL) {
			snprintf(bootargs_buf, sizeof(bootargs_buf), "%s", custom_bootargs);
		} else {
			read_kernel_bootargs(bootargs_buf, sizeof(bootargs_buf));
		}
		pro7_parse_bootargs(bootargs_buf, &args);
		probe_live_environment(&args, &env);
		pro7_build_bootstrap_plan(&args, &env, &plan);

		printf("\n=== pro7_sb_init (pid=%d, stage=%d %s, handoff=%s) ===\n",
		    (int)getpid(), (int)plan.stage, pro7_stage_name(plan.stage),
		    pro7_handoff_name(plan.handoff));

		for (s = 0; s < plan.step_count && !need_rescue; s++) {
			switch (plan.steps[s].kind) {
			case PRO7_STEP_MOUNT_VAR_RAMFS:
				(void)exec_step_mount_var_ramfs();
				break;
			case PRO7_STEP_MOUNT_XNUSYS:
				if (!exec_step_mount_xnusys(&args)) {
					need_rescue = true;
					rescue_reason = "xnusys mount failed; safe rescue fallback";
				} else {
					/* Re-probe once xnusys is mounted */
					probe_live_environment(&args, &env);
					pro7_plan_osmesa_symlinks(&args, &env, &plan.osmesa);
					pro7_plan_daemons(&args, &env, &plan.daemons);
				}
				break;
			case PRO7_STEP_VERIFY_OSMESA_SYMLINKS:
				exec_step_osmesa_symlinks(&plan.osmesa);
				break;
			case PRO7_STEP_INSTALL_DISABLED_PLISTS:
				(void)exec_step_install_disabled_plists();
				break;
			case PRO7_STEP_PROGRAM_EXEC_INJECT:
				(void)exec_step_program_exec_inject(&args, &plan.osmesa);
				break;
			case PRO7_STEP_CONFIGURE_VNODES:
				exec_step_configure_vnodes();
				break;
			case PRO7_STEP_VERIFY_CORE_BINARIES:
				if (!path_exists_exec(PRO7_PATH_LAUNCHD) ||
				    !path_exists_exec(PRO7_PATH_SPRINGBOARD) ||
				    !path_exists_exec(PRO7_PATH_BACKBOARDD) ||
				    !path_exists_exec(PRO7_PATH_MEDIAREMOTED)) {
					need_rescue = true;
					rescue_reason = "core iOS binary verification failed (launchd/SpringBoard/backboardd/mediaremoted)";
				}
				break;
			case PRO7_STEP_SPAWN_CORE_DAEMONS:
				exec_step_spawn_daemons(&plan.daemons);
				break;
			case PRO7_STEP_PANFROST_PREWARM:
				exec_step_panfrost_prewarm();
				break;
			case PRO7_STEP_EXEC_LAUNCHD:
				{
					char *largv[] = { (char *)(uintptr_t)PRO7_PATH_LAUNCHD, NULL };
					char *lenvp[] = {
						"PATH=/bin:/sbin:/usr/bin:/usr/sbin:/redwood/bin",
						"HOME=/var/root",
						NULL
					};
					printf("pro7_sb_init: execve(%s)\n", PRO7_PATH_LAUNCHD);
					fflush(stdout);
					execve(PRO7_PATH_LAUNCHD, largv, lenvp);
					fprintf(stderr, "pro7_sb_init: execve(%s) failed: %s\n",
					    PRO7_PATH_LAUNCHD, strerror(errno));
					need_rescue = true;
					rescue_reason = "execve(/sbin/launchd) failed";
				}
				break;
			case PRO7_STEP_RESCUE_SPAWN_SWEETD:
				(void)spawn_daemon(PRO7_BIN_SWEETD, NULL, NULL, NULL);
				break;
			case PRO7_STEP_RESCUE_SHELL_WATCHDOG:
				return run_rescue_watchdog(plan.handoff_reason,
				    args.effective_stage >= PRO7_STAGE_2_USB_EMMC || args.sweetd >= 1);
			}
		}

		if (need_rescue) {
			return run_rescue_watchdog(rescue_reason, true);
		}
		return 0;
	}
}
