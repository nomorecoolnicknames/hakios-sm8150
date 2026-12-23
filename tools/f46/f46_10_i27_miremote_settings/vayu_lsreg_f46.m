/*
 * vayu_lsreg_f46.m -- iOS 27 LaunchServices Registration Helper for MiRemote.app (Round f46, F46-10).
 *
 * Installed at: /private/bootstrap/bin/vayu_lsreg
 * Launched by:  com.hakios.lsreg27.plist (one-shot background LaunchDaemon, KeepAlive=false)
 *
 * Root causes solved over f36/f43:
 *   1. Compiled arm64e with -fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics
 *      (pac_ret=0, pac_call=0; compile-time guard enforced below!).
 *   2. Signed with full LaunchServices + MobileInstallation + InstallCoordination entitlements
 *      (unlike SpringBoard, which failed with regApp=0 rebuildSys=0 -> installed=0 in i27-f45!).
 *   3. Switches to uid=501 / gid=501 (mobile) before contacting LSApplicationWorkspace so
 *      SpringBoard's user-session lsd database receives com.hakios.miremote immediately.
 *   4. Uses the 4-tier native iOS 27 registration ladder driven by vmls_ls_fsm (bounded retries,
 *      hard 90s ceiling, ZERO boot stall, fast-path exit if already installed):
 *        Tier 1: -[LSApplicationWorkspace registerApplicationDictionary:] (System app dict)
 *        Tier 2: -[LSApplicationWorkspace registerApplication:(NSURL *)]
 *        Tier 3: MobileInstallationUpdateSystemAppState(bid, 1, &err)
 *        Tier 4: _LSPrivateRebuildApplicationDatabasesForSystemApps:YES internal:YES user:NO
 *                + _LSPrivateSyncWithMobileInstallation
 *
 * SPDX-License-Identifier: MIT
 */
#if defined(__has_feature)
#  if __has_feature(ptrauth_returns)
#    error "vayu_lsreg_f46.m MUST be compiled with -fno-ptrauth-returns (SM8150 has no PAC)"
#  endif
#  if __has_feature(ptrauth_calls)
#    error "vayu_lsreg_f46.m MUST be compiled with -fno-ptrauth-calls (SM8150 has no PAC)"
#  endif
#endif

#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "vayu_i27_miremote_ls_f46_logic.h"

static int g_console_fd = -1;

static void
lsreg_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void
lsreg_log(const char *fmt, ...)
{
    char msg[1024];
    char line[1152];
    va_list ap;
    int n, l;

    va_start(ap, fmt);
    n = vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof(msg)) n = (int)sizeof(msg) - 1;
    l = snprintf(line, sizeof(line), "vayu-lsreg27: %.*s\n", n, msg);
    if (l <= 0) return;
    if ((size_t)l > sizeof(line)) l = (int)sizeof(line);

    (void)!write(STDOUT_FILENO, line, (size_t)l);
    if (g_console_fd < 0) {
        g_console_fd = open("/dev/console", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    }
    if (g_console_fd >= 0) {
        (void)!write(g_console_fd, line, (size_t)l);
    }
}

static void
lsreg_read_bootargs(char *buf, size_t cap)
{
    size_t sz;
    if (buf == NULL || cap == 0u) return;
    buf[0] = '\0';
    sz = cap - 1u;
    if (sysctlbyname("kern.bootargs", buf, &sz, NULL, 0) != 0) {
        buf[0] = '\0';
        return;
    }
    buf[sz < cap ? sz : cap - 1u] = '\0';
}

static bool
lsreg_bundle_present_on_disk(const char *app_dir)
{
    char exec_path[512];
    char plist_path[512];
    struct stat st;

    if (app_dir == NULL || app_dir[0] == '\0') return false;
    if (snprintf(exec_path, sizeof(exec_path), "%s/%s", app_dir, VMLS_EXEC_NAME) >= (int)sizeof(exec_path)) {
        return false;
    }
    if (snprintf(plist_path, sizeof(plist_path), "%s/Info.plist", app_dir) >= (int)sizeof(plist_path)) {
        return false;
    }
    if (stat(exec_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < (off_t)VMLS_EXEC_MIN_BYTES) {
        return false;
    }
    if (access(exec_path, X_OK) != 0) return false;
    if (access(plist_path, R_OK) != 0) return false;
    return true;
}

static void
lsreg_ensure_bundle_perms_as_root(const char *app_dir)
{
    char exec_path[512];
    if (geteuid() != 0 || app_dir == NULL) return;
    (void)chmod(app_dir, 0755);
    (void)chown(app_dir, 0, 80);
    if (snprintf(exec_path, sizeof(exec_path), "%s/%s", app_dir, VMLS_EXEC_NAME) < (int)sizeof(exec_path)) {
        (void)chmod(exec_path, 0755);
        (void)chown(exec_path, 0, 80);
    }
}

static bool
lsreg_drop_to_mobile(void)
{
    if (geteuid() == (uid_t)VMLS_MOBILE_UID) {
        return true;
    }
    if (setgid((gid_t)VMLS_MOBILE_GID) != 0) {
        lsreg_log("setgid(%u) failed: %s", (unsigned)VMLS_MOBILE_GID, strerror(errno));
        return false;
    }
    if (setuid((uid_t)VMLS_MOBILE_UID) != 0) {
        lsreg_log("setuid(%u) failed: %s", (unsigned)VMLS_MOBILE_UID, strerror(errno));
        return false;
    }
    return geteuid() == (uid_t)VMLS_MOBILE_UID;
}

static id
lsreg_workspace(void)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        (void)dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_NOW);
        (void)dlopen("/System/Library/PrivateFrameworks/MobileInstallation.framework/MobileInstallation", RTLD_NOW);
    });
    Class wsCls = NSClassFromString(@"LSApplicationWorkspace");
    if (wsCls == Nil) return nil;
    return ((id (*)(id, SEL))objc_msgSend)(wsCls, sel_registerName("defaultWorkspace"));
}

static bool
lsreg_is_installed(id ws, NSString *bid, NSString **out_path)
{
    if (out_path != NULL) *out_path = nil;
    if (ws == nil || bid == nil) return false;

    BOOL inst = NO;
    SEL isSel = sel_registerName("applicationIsInstalled:");
    if ([ws respondsToSelector:isSel]) {
        inst = ((BOOL (*)(id, SEL, id))objc_msgSend)(ws, isSel, bid);
    }
    if (!inst) return false;

    Class proxyCls = NSClassFromString(@"LSApplicationProxy");
    if (proxyCls != Nil) {
        SEL forIdSel = sel_registerName("applicationProxyForIdentifier:");
        if ([proxyCls respondsToSelector:forIdSel]) {
            id proxy = ((id (*)(id, SEL, id))objc_msgSend)(proxyCls, forIdSel, bid);
            if (proxy != nil && [proxy respondsToSelector:sel_registerName("bundleURL")]) {
                NSURL *u = ((id (*)(id, SEL))objc_msgSend)(proxy, sel_registerName("bundleURL"));
                if (u != nil && out_path != NULL) *out_path = [u path];
            }
        }
    }
    return true;
}

static NSDictionary *
lsreg_build_system_app_dict(NSString *appPath, NSString *bid)
{
    NSDictionary *entDict = @{
        @"platform-application": @YES,
        @"com.apple.private.security.no-sandbox": @YES,
        @"com.apple.private.security.no-container": @YES,
        @"com.apple.private.security.storage.AppDataContainers": @YES,
    };
    return @{
        @"ApplicationType": @"System",
        @"CFBundleIdentifier": bid,
        @"CodeInfoIdentifier": bid,
        @"CompatibilityState": @0,
        @"Container": @"/private/var/mobile",
        @"Entitlements": entDict,
        @"IsDeletable": @NO,
        @"Path": appPath,
        @"SignerIdentity": @"Apple iPhone OS Application Signing",
    };
}

static bool
lsreg_call_reg_dict(id ws, NSString *appPath, NSString *bid)
{
    SEL sel = sel_registerName("registerApplicationDictionary:");
    if (ws == nil || ![ws respondsToSelector:sel]) return false;
    NSDictionary *dict = lsreg_build_system_app_dict(appPath, bid);
    return ((BOOL (*)(id, SEL, id))objc_msgSend)(ws, sel, dict) ? true : false;
}

static bool
lsreg_call_reg_url(id ws, NSString *appPath)
{
    SEL sel = sel_registerName("registerApplication:");
    if (ws == nil || ![ws respondsToSelector:sel]) return false;
    NSURL *url = [NSURL fileURLWithPath:appPath];
    if (url == nil) return false;
    return ((BOOL (*)(id, SEL, id))objc_msgSend)(ws, sel, url) ? true : false;
}

static bool
lsreg_call_mi_update(NSString *bid)
{
    void *h = dlopen("/System/Library/PrivateFrameworks/MobileInstallation.framework/MobileInstallation", RTLD_NOW);
    if (h == NULL) return false;
    typedef int (*upd_fn)(CFStringRef, int, CFErrorRef *);
    upd_fn fn = (upd_fn)dlsym(h, "MobileInstallationUpdateSystemAppState");
    if (fn == NULL) return false;
    CFErrorRef err = NULL;
    int ok = fn((__bridge CFStringRef)bid, 1, &err);
    if (err != NULL) CFRelease(err);
    return ok != 0;
}

static bool
lsreg_call_rebuild_sync(id ws)
{
    if (ws == nil) return false;
    BOOL r1 = NO, r2 = NO;
    SEL rebuildSel = sel_registerName("_LSPrivateRebuildApplicationDatabasesForSystemApps:internal:user:");
    SEL syncSel = sel_registerName("_LSPrivateSyncWithMobileInstallation");
    if ([ws respondsToSelector:rebuildSel]) {
        r1 = ((BOOL (*)(id, SEL, BOOL, BOOL, BOOL))objc_msgSend)(ws, rebuildSel, YES, YES, NO);
    }
    if ([ws respondsToSelector:syncSel]) {
        r2 = ((BOOL (*)(id, SEL))objc_msgSend)(ws, syncSel);
    }
    return (r1 || r2) ? true : false;
}

static int
lsreg_run_fsm(const char *app_dir, const char *bid_cstr, bool skip_settle)
{
    NSString *appPath = [NSString stringWithUTF8String:app_dir];
    NSString *bid = [NSString stringWithUTF8String:bid_cstr];
    struct vmls_ls_fsm fsm;
    struct vmls_ls_obs obs;

    vmls_ls_fsm_init(&fsm);
    memset(&obs, 0, sizeof(obs));

    while (!vmls_ls_fsm_is_terminal(&fsm)) {
        id ws = lsreg_workspace();
        NSString *regPath = nil;

        obs.effective_uid = (uint32_t)geteuid();
        obs.preboot_done = (access(VMLS_PREBOOT_DONE_PATH, F_OK) == 0);
        obs.bundle_present = lsreg_bundle_present_on_disk(app_dir);
        obs.lsd_workspace_ready = (ws != nil);
        obs.app_installed = (ws != nil) ? lsreg_is_installed(ws, bid, &regPath) : false;

        if (skip_settle && fsm.state == VMLS_ST_INIT && obs.bundle_present) {
            obs.lsd_workspace_ready = (ws != nil);
        }

        struct vmls_ls_decision dec = vmls_ls_fsm_step(&fsm, &obs);

        switch (dec.action) {
        case VMLS_ACT_SLEEP:
            if (dec.sleep_sec > 0u) {
                if (skip_settle && dec.next_state == VMLS_ST_SETTLE) {
                    /* One-shot CLI mode: skip boot settle delay */
                } else {
                    (void)sleep(dec.sleep_sec);
                }
            }
            break;

        case VMLS_ACT_CHECK_INSTALLED:
            /* Checked on next iteration via lsreg_is_installed */
            break;

        case VMLS_ACT_CALL_REG_DICT:
            obs.last_call_ok = lsreg_call_reg_dict(ws, appPath, bid);
            lsreg_log("attempt %u/%u tier1 registerApplicationDictionary(%s) -> %d",
                      fsm.attempt, (unsigned)VMLS_MAX_ATTEMPTS, bid_cstr, obs.last_call_ok ? 1 : 0);
            break;

        case VMLS_ACT_CALL_REG_URL:
            obs.last_call_ok = lsreg_call_reg_url(ws, appPath);
            lsreg_log("attempt %u/%u tier2 registerApplication(%s) -> %d",
                      fsm.attempt, (unsigned)VMLS_MAX_ATTEMPTS, app_dir, obs.last_call_ok ? 1 : 0);
            break;

        case VMLS_ACT_CALL_MI_UPDATE:
            obs.last_call_ok = lsreg_call_mi_update(bid);
            lsreg_log("attempt %u/%u tier3 MIUpdateSystemAppState(%s) -> %d",
                      fsm.attempt, (unsigned)VMLS_MAX_ATTEMPTS, bid_cstr, obs.last_call_ok ? 1 : 0);
            break;

        case VMLS_ACT_CALL_REBUILD_SYNC:
            obs.last_call_ok = lsreg_call_rebuild_sync(ws);
            lsreg_log("attempt %u/%u tier4 rebuild+sync -> %d",
                      fsm.attempt, (unsigned)VMLS_MAX_ATTEMPTS, obs.last_call_ok ? 1 : 0);
            break;

        case VMLS_ACT_FINISH_OK:
            lsreg_log("REGISTERED %s (%s) attempts=%u elapsed=%us fast_path=%d path=%s",
                      bid_cstr, app_dir, fsm.attempt, fsm.elapsed_sec,
                      fsm.used_fast_path ? 1 : 0,
                      regPath ? [regPath UTF8String] : app_dir);
            return 0;

        case VMLS_ACT_FINISH_FAIL:
        default:
            lsreg_log("FAILED %s (%s) reason=%d attempts=%u elapsed=%us tiers=0x%x",
                      bid_cstr, app_dir, (int)fsm.fail_reason, fsm.attempt,
                      fsm.elapsed_sec, fsm.tier_tried_mask);
            return 1;
        }
    }

    return fsm.registered_ok ? 0 : 1;
}

int
main(int argc, char **argv)
{
    @autoreleasepool {
        const char *mode = (argc > 1) ? argv[1] : "--daemon";
        const char *app_dir = VMLS_APP_DIR;
        const char *bid = VMLS_BUNDLE_ID;

        if (strcmp(mode, "--daemon") == 0) {
            char bootargs[8192];
            lsreg_read_bootargs(bootargs, sizeof(bootargs));
            if (!vmls_lsreg_enabled(bootargs)) {
                lsreg_log("disabled by boot-args (set vayu_lsreg27=1 or vayu_preboot=1 vayu_ir27=1); exiting 0");
                return 0;
            }
            lsreg_ensure_bundle_perms_as_root(app_dir);
            if (!lsreg_drop_to_mobile()) {
                return 1;
            }
            lsreg_log("daemon start uid=%u target=%s (%s)", (unsigned)geteuid(), bid, app_dir);
            return lsreg_run_fsm(app_dir, bid, false);
        }

        if (strcmp(mode, "--register") == 0) {
            if (argc > 2) app_dir = argv[2];
            if (argc > 3) bid = argv[3];
            lsreg_ensure_bundle_perms_as_root(app_dir);
            if (!lsreg_drop_to_mobile()) return 1;
            return lsreg_run_fsm(app_dir, bid, true);
        }

        if (strcmp(mode, "--status") == 0) {
            if (argc > 2) bid = argv[2];
            if (!lsreg_drop_to_mobile()) return 1;
            id ws = lsreg_workspace();
            NSString *nsBid = [NSString stringWithUTF8String:bid];
            NSString *regPath = nil;
            bool inst = lsreg_is_installed(ws, nsBid, &regPath);
            printf("uid=%u bid=%s installed=%d path=%s\n",
                   (unsigned)geteuid(), bid, inst ? 1 : 0,
                   regPath ? [regPath UTF8String] : "(none)");
            return inst ? 0 : 1;
        }

        if (strcmp(mode, "--rebuild") == 0) {
            if (!lsreg_drop_to_mobile()) return 1;
            id ws = lsreg_workspace();
            bool ok = lsreg_call_rebuild_sync(ws);
            printf("uid=%u rebuild_sync=%d\n", (unsigned)geteuid(), ok ? 1 : 0);
            return ok ? 0 : 1;
        }

        if (strcmp(mode, "--list") == 0) {
            if (!lsreg_drop_to_mobile()) return 1;
            id ws = lsreg_workspace();
            if (ws == nil) return 1;
            NSArray *apps = ((id (*)(id, SEL))objc_msgSend)(ws, sel_registerName("allInstalledApplications"));
            for (id p in apps) {
                NSString *aid = ((id (*)(id, SEL))objc_msgSend)(p, sel_registerName("applicationIdentifier"));
                NSString *atype = ((id (*)(id, SEL))objc_msgSend)(p, sel_registerName("applicationType"));
                NSURL *u = ((id (*)(id, SEL))objc_msgSend)(p, sel_registerName("bundleURL"));
                printf("%-42s %-8s %s\n",
                       aid ? [aid UTF8String] : "?",
                       atype ? [atype UTF8String] : "?",
                       u ? [[u path] UTF8String] : "?");
            }
            return 0;
        }

        fprintf(stderr, "usage: vayu_lsreg [--daemon | --register [APP_DIR] [BUNDLE_ID] | --status [BUNDLE_ID] | --rebuild | --list]\n");
        return 2;
    }
}
