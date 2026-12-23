#!/usr/bin/env python3
"""
apply_f46_14_mac13_fixes.py -- 2-pass idempotent, brace-checked patcher for Task F46-14
POCO X3 Pro (vayu, SM8150, mac-f12 / macOS 13.4).

Patches (all runtime behavioral changes strictly opt-in, default 0):
  1. mac-f12/tree/config/Makefile  [R46-03 P0-5]
     Fixes Libkern/IOKit/Private.symbolset and check_all_exports Error 1 on BCM2837
     (passes kextsymboltool -sect and writes check_all_exports output to
     $(TARGET)/check_all_exports.tmp instead of /dev/null where Linux lseek() returns 0).
     Non-BCM2837 machine configs retain original strict export checks unchanged.
  2. mac-f12/tree/bsd/dev/vayu_usbnet_ecm.c  [R46-05 P0-2]
     Adds opt-in vayu_en2_isolate=1 (default 0): skips installing the 0.0.0.0/0 default
     route via 10.11.0.1 while keeping 10.11.0.0/24 local for debug ports 5140/5141/5143/5144.
  3. mac-f12/tree/bsd/dev/hakios.battery.c  [R46-05 P0-4]
     Ports opt-in vayu_chg_sdp_cap=1 (default 0) from i16-f12: read-gated APSD check that
     skips raising USBIN 0x21370 on PC USB 2.0 SDP (APSD 0x1/0x0 without CDP/DCP/QC2/QC3),
     leaving UEFI's safe 500 mA intact with zero new PMIC writes.
  4. mac-f12/tree/bsd/dev/vayu_cpufreq.c  [R46-05 P1-1]
     Fixes parse order in vayu_thermal_init(): parses cpufreq_touch_boost* and assigns
     governor.touch_boost_ms BEFORE calling governor_power_init(), so
     cpufreq_touch_boost_fix=1 logs the real hold duration instead of misleading 0 ms.
     (Also verifies existing opt-in cpufreq_screen_off=1 wiring is intact.)
  5. vayu_wifi_up_mac13.c / vayu_wifi_up_mac13.f45.c  [R46-03 P1-5]
     Fixes ensure_dir_one() so pre-existing user directories owned by root:wheel are
     repaired to st.st_uid:st.st_gid, and repairs ownership of
     /Users/<u >/Library/Application Support/Dock/desktoppicture.db{,-wal,-shm,-journal}
     and /private/var/folders/<x>/<y>/0/com.apple.dock.launchpad/db{,/db*} for desktop
     users (uid >= 500).

Modes:
  --check      Strictly read-only anchor & status check (zero writes).
  --dry-run    In-memory Pass 1 + Pass 2 idempotency + C brace balance verification.
  --apply      Applies patches atomically after Pass 1 + Pass 2 + brace validation.
  --self-test  Copies target files into a temp dir, runs Pass 1 + Pass 2 + brace check.
"""
from __future__ import annotations

import argparse
import os
import shutil
import sys
import tempfile
from pathlib import Path
from typing import Callable, List, Tuple


FORBIDDEN_TOKENS = ("dualsense", "dualshock", "ds5_", "gamepad")


class PatchError(RuntimeError):
    pass


def check_c_braces(src: str, label: str) -> None:
    """Lexical C brace/paren/bracket balance check ignoring comments and literals."""
    stack: List[Tuple[str, int]] = []
    pairs = {"{": "}", "(": ")", "[": "]"}
    closing = set(pairs.values())
    i = 0
    n = len(src)
    line = 1
    while i < n:
        ch = src[i]
        if ch == "\n":
            line += 1
            i += 1
            continue
        if ch == "/" and i + 1 < n and src[i + 1] == "/":
            i += 2
            while i < n and src[i] != "\n":
                i += 1
            continue
        if ch == "/" and i + 1 < n and src[i + 1] == "*":
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                if src[i] == "\n":
                    line += 1
                i += 1
            i += 2
            continue
        if ch in ('"', "'"):
            q = ch
            i += 1
            while i < n and src[i] != q:
                if src[i] == "\\":
                    i += 2
                    continue
                if src[i] == "\n":
                    line += 1
                i += 1
            i += 1
            continue
        if ch in pairs:
            stack.append((ch, line))
        elif ch in closing:
            if not stack:
                raise PatchError(f"{label}:{line}: unmatched closing '{ch}'")
            open_ch, open_line = stack.pop()
            if pairs[open_ch] != ch:
                raise PatchError(
                    f"{label}:{line}: mismatched '{ch}' for '{open_ch}' opened at line {open_line}"
                )
        i += 1
    if stack:
        open_ch, open_line = stack[-1]
        raise PatchError(f"{label}:{open_line}: unclosed '{open_ch}'")


def check_forbidden(src: str, label: str) -> None:
    low = src.lower()
    for tok in FORBIDDEN_TOKENS:
        if tok in low:
            raise PatchError(f"{label}: forbidden token '{tok}' detected")


def apply_hunk(
    src: str,
    marker: str,
    old: str,
    new: str,
    label: str,
) -> Tuple[str, str]:
    """2-pass idempotent single-hunk replacement."""
    if marker in src:
        return src, "already-applied"
    cnt = src.count(old)
    if cnt != 1:
        raise PatchError(f"{label}: anchor count={cnt} (expected 1) for marker {marker}")
    return src.replace(old, new, 1), "applied"


# ---------------------------------------------------------------------------
# Target 1: mac-f12/tree/config/Makefile  [R46-03 P0-5]
# ---------------------------------------------------------------------------

def patch_config_makefile(src: str) -> Tuple[str, List[str]]:
    statuses: List[str] = []

    src, st1 = apply_hunk(
        src,
        "F46_14_BCM2837_SYMBOLSET_FIX",
        """define symbol_set_template
$(1)_EXPORTS := $$(addprefix $$(SOURCE)/,$$(filter $(1)%,$$(EXPORTS_FILES)))
$$(TARGET)/$(1).symbolset: MY_EXPORTS_ARGS := $$(foreach file,$$($(1)_EXPORTS),-export $$(file))
$$(TARGET)/$(1).symbolset: $$($(1)_EXPORTS) $$(TARGET)/allsymbols $$(KEXT_CREATE_SYMBOL_SET)
\t@$$(LOG_SYMBOLSET) "$(1)$$(Color0) ($$(ColorLF)$$(CURRENT_ARCH_CONFIG_LC)$$(Color0))"
\t$$(_v)$$(KEXT_CREATE_SYMBOL_SET)\t\t\t\\
\t\t$$(ARCH_FLAGS_$$(CURRENT_ARCH_CONFIG))\t\\
\t\t-import $$(TARGET)/allsymbols\t\t\\
\t\t$$(MY_EXPORTS_ARGS)\t\t\t\\
\t\t-output $$@ $$(_vstdout)

SYMBOL_SET_BUILD += $$(TARGET)/$(1).symbolset
endef""",
        """# F46_14_BCM2837_SYMBOLSET_FIX: BCM2837 (HakiOS/vayu) omits Apple Silicon DART/SART/UAT/PPL/PMAP_IOMMU
# and DriverKit IORPC symbols. Pass -sect so kextsymboltool emits every symbol present in allsymbols
# without failing on uncompiled board/DriverKit exports (duplicate checks remain enforced), and write
# check_all_exports output to a temp file instead of /dev/null (Linux lseek(/dev/null) returns 0).
ifeq ($(CURRENT_MACHINE_CONFIG),BCM2837)
KEXT_SYMBOLSET_BOARD_FLAGS := -sect
KEXT_CHECK_EXPORTS_OUT := $(TARGET)/check_all_exports.tmp
else
KEXT_SYMBOLSET_BOARD_FLAGS :=
KEXT_CHECK_EXPORTS_OUT := /dev/null
endif

define symbol_set_template
$(1)_EXPORTS := $$(addprefix $$(SOURCE)/,$$(filter $(1)%,$$(EXPORTS_FILES)))
$$(TARGET)/$(1).symbolset: MY_EXPORTS_ARGS := $$(foreach file,$$($(1)_EXPORTS),-export $$(file))
$$(TARGET)/$(1).symbolset: $$($(1)_EXPORTS) $$(TARGET)/allsymbols $$(KEXT_CREATE_SYMBOL_SET)
\t@$$(LOG_SYMBOLSET) "$(1)$$(Color0) ($$(ColorLF)$$(CURRENT_ARCH_CONFIG_LC)$$(Color0))"
\t$$(_v)$$(KEXT_CREATE_SYMBOL_SET)\t\t\t\\
\t\t$$(ARCH_FLAGS_$$(CURRENT_ARCH_CONFIG))\t\\
\t\t$$(KEXT_SYMBOLSET_BOARD_FLAGS)\t\t\\
\t\t-import $$(TARGET)/allsymbols\t\t\\
\t\t$$(MY_EXPORTS_ARGS)\t\t\t\\
\t\t-output $$@ $$(_vstdout)

SYMBOL_SET_BUILD += $$(TARGET)/$(1).symbolset
endef""",
        "config/Makefile[symbol_set_template]",
    )
    statuses.append(f"symbol_set_template:{st1}")

    src, st2 = apply_hunk(
        src,
        "F46_14_CHECK_ALL_EXPORTS_FIX",
        """check_all_exports: $(TARGET)/allsymbols $(KEXT_CREATE_SYMBOL_SET)
\t$(_v)$(KEXT_CREATE_SYMBOL_SET)\t\t\t\t\t\\
\t\t$(ARCH_FLAGS_$(CURRENT_ARCH_CONFIG))\t\t\t\\
\t\t-import $(TARGET)/allsymbols\t\t\t\t\\
\t\t$(foreach symbolset,$(filter-out Private,$(SYMBOL_COMPONENT_LIST)),\t\\
\t\t\t-export $(SOURCE)/$(symbolset).exports\t\t\\
\t\t\t-export $(SOURCE)/$(symbolset).$(EXPORT_SOURCE_ARCH_CONFIG_LC).exports)\t\\
\t\t-output /dev/null $(_vstdout)
\t$(_v)$(KEXT_CREATE_SYMBOL_SET)\t\t\t\t\t\\
\t\t$(ARCH_FLAGS_$(CURRENT_ARCH_CONFIG))\t\t\t\\
\t\t-import $(TARGET)/allsymbols\t\t\t\t\\
\t\t$(foreach symbolset,$(filter-out Unsupported,$(SYMBOL_COMPONENT_LIST)),\t\\
\t\t\t-export $(SOURCE)/$(symbolset).exports\t\t\\
\t\t\t-export $(SOURCE)/$(symbolset).$(EXPORT_SOURCE_ARCH_CONFIG_LC).exports)\t\\
\t\t-output /dev/null $(_vstdout)""",
        """# F46_14_CHECK_ALL_EXPORTS_FIX: use KEXT_SYMBOLSET_BOARD_FLAGS & KEXT_CHECK_EXPORTS_OUT
check_all_exports: $(TARGET)/allsymbols $(KEXT_CREATE_SYMBOL_SET)
\t$(_v)$(KEXT_CREATE_SYMBOL_SET)\t\t\t\t\t\\
\t\t$(ARCH_FLAGS_$(CURRENT_ARCH_CONFIG))\t\t\t\\
\t\t$(KEXT_SYMBOLSET_BOARD_FLAGS)\t\t\t\t\\
\t\t-import $(TARGET)/allsymbols\t\t\t\t\\
\t\t$(foreach symbolset,$(filter-out Private,$(SYMBOL_COMPONENT_LIST)),\t\\
\t\t\t-export $(SOURCE)/$(symbolset).exports\t\t\\
\t\t\t-export $(SOURCE)/$(symbolset).$(EXPORT_SOURCE_ARCH_CONFIG_LC).exports)\t\\
\t\t-output $(KEXT_CHECK_EXPORTS_OUT) $(_vstdout)
\t$(_v)$(KEXT_CREATE_SYMBOL_SET)\t\t\t\t\t\\
\t\t$(ARCH_FLAGS_$(CURRENT_ARCH_CONFIG))\t\t\t\\
\t\t$(KEXT_SYMBOLSET_BOARD_FLAGS)\t\t\t\t\\
\t\t-import $(TARGET)/allsymbols\t\t\t\t\\
\t\t$(foreach symbolset,$(filter-out Unsupported,$(SYMBOL_COMPONENT_LIST)),\t\\
\t\t\t-export $(SOURCE)/$(symbolset).exports\t\t\\
\t\t\t-export $(SOURCE)/$(symbolset).$(EXPORT_SOURCE_ARCH_CONFIG_LC).exports)\t\\
\t\t-output $(KEXT_CHECK_EXPORTS_OUT) $(_vstdout)
\t$(_v)rm -f $(TARGET)/check_all_exports.tmp""",
        "config/Makefile[check_all_exports]",
    )
    statuses.append(f"check_all_exports:{st2}")
    return src, statuses


# ---------------------------------------------------------------------------
# Target 2: mac-f12/tree/bsd/dev/vayu_usbnet_ecm.c  [R46-05 P0-2]
# ---------------------------------------------------------------------------

def patch_usbnet_ecm(src: str) -> Tuple[str, List[str]]:
    statuses: List[str] = []

    src, st1 = apply_hunk(
        src,
        "F46_14_EN2_ISOLATE",
        """\t/* the default route through the host (10.11.0.1: the same /24, host part 1) */
\t{
\t\tstruct sockaddr_in dst = { .sin_len = sizeof(dst), .sin_family = AF_INET };
\t\tstruct sockaddr_in mask = { .sin_len = sizeof(mask), .sin_family = AF_INET };
\t\tstruct sockaddr_in gateway = { .sin_len = sizeof(gateway), .sin_family = AF_INET };

\t\tgateway.sin_addr.s_addr = htonl((ip & 0xffffff00) | 1);
\t\terror = rtrequest(RTM_ADD, (struct sockaddr *)&dst, (struct sockaddr *)&gateway, (struct sockaddr *)&mask,
\t\t    RTF_UP | RTF_GATEWAY | RTF_STATIC, NULL);
\t\tprintf("vayu-usbnet: default route via %u.%u.%u.1: %d\\n", (ip >> 24) & 0xff, (ip >> 16) & 0xff,
\t\t    (ip >> 8) & 0xff, error);
\t}""",
        """\t/* F46_14_EN2_ISOLATE: opt-in vayu_en2_isolate=1 (default 0) skips default route via 10.11.0.1 */
\t{
\t\tuint32_t en2_isolate = 0;

\t\t(void)PE_parse_boot_argn("vayu_en2_isolate", &en2_isolate, sizeof(en2_isolate));
\t\tif (en2_isolate == 0) {
\t\t\tstruct sockaddr_in dst = { .sin_len = sizeof(dst), .sin_family = AF_INET };
\t\t\tstruct sockaddr_in mask = { .sin_len = sizeof(mask), .sin_family = AF_INET };
\t\t\tstruct sockaddr_in gateway = { .sin_len = sizeof(gateway), .sin_family = AF_INET };

\t\t\tgateway.sin_addr.s_addr = htonl((ip & 0xffffff00) | 1);
\t\t\terror = rtrequest(RTM_ADD, (struct sockaddr *)&dst, (struct sockaddr *)&gateway, (struct sockaddr *)&mask,
\t\t\t    RTF_UP | RTF_GATEWAY | RTF_STATIC, NULL);
\t\t\tprintf("vayu-usbnet: default route via %u.%u.%u.1: %d\\n", (ip >> 24) & 0xff, (ip >> 16) & 0xff,
\t\t\t    (ip >> 8) & 0xff, error);
\t\t} else {
\t\t\tprintf("vayu-usbnet: vayu_en2_isolate=1: no default route via en2 (10.11.0.0/24 stays local)\\n");
\t\t}
\t}""",
        "vayu_usbnet_ecm.c[en2_isolate]",
    )
    statuses.append(f"en2_isolate:{st1}")
    return src, statuses


# ---------------------------------------------------------------------------
# Target 3: mac-f12/tree/bsd/dev/hakios.battery.c  [R46-05 P0-4]
# ---------------------------------------------------------------------------

def patch_hakios_battery(src: str) -> Tuple[str, List[str]]:
    statuses: List[str] = []

    src, st1 = apply_hunk(
        src,
        "F46_14_CHG_SDP_CAP_DEFS",
        """#define CHG_PLUGIN              (1u << 4)       /* USBIN_INT_RT_STS bit 4 */
#define CHG_MODE_HC             (1u << 0)       /* USBIN_ICL_OPTIONS bit 0 */""",
        """#define CHG_PLUGIN              (1u << 4)       /* USBIN_INT_RT_STS bit 4 */
/* F46_14_CHG_SDP_CAP_DEFS: read-only APSD classification (ported from i16-f12) */
#define CHG_APSD_SDP            (1u << 0)       /* APSD bit 0: PC USB 2.0 SDP (500 mA max) */
#define CHG_APSD_HIGH_POWER     ((1u << 2) | (1u << 3) | (1u << 5) | (1u << 6)) /* CDP/DCP/QC2/QC3 */
#define CHG_MODE_HC             (1u << 0)       /* USBIN_ICL_OPTIONS bit 0 */""",
        "hakios.battery.c[sdp_cap_defs]",
    )
    statuses.append(f"sdp_cap_defs:{st1}")

    src, st2 = apply_hunk(
        src,
        "F46_14_CHG_SDP_CAP_FIELDS",
        """\tbool owner_said;                        /* the "not ours" line said */
\tint cool_polls;                         /* polls that allowed a raise since the last restore */
\tint smb_temp, conn_temp;                /* the last raw 0x160a / 0x1609 (-1: not read) */
} chg;""",
        """\tbool owner_said;                        /* the "not ours" line said */
\tbool sdp_cap;                           /* F46_14_CHG_SDP_CAP_FIELDS: vayu_chg_sdp_cap=1 (default 0) */
\tconst char *last_why;                   /* rate-limited hold log reason */
\tint cool_polls;                         /* polls that allowed a raise since the last restore */
\tint smb_temp, conn_temp;                /* the last raw 0x160a / 0x1609 (-1: not read) */
} chg;""",
        "hakios.battery.c[sdp_cap_fields]",
    )
    statuses.append(f"sdp_cap_fields:{st2}")

    src, st3 = apply_hunk(
        src,
        "F46_14_CHG_SDP_CAP_POLL",
        """\tif (!plugged) {
\t\twhy = "no cable";
\t} else if (!charging) {
\t\twhy = "the charger is not in a charge phase";
\t} else {
\t\twhy = chg_blocked();
\t}
\tif (why != NULL) {
\t\tchg.cool_polls = 0;
\t\tif (chg.raised) {
\t\t\tchg_restore(why);
\t\t}
\t\treturn;
\t}""",
        """\tif (!plugged) {
\t\twhy = "no cable";
\t} else if (!charging) {
\t\twhy = "the charger is not in a charge phase";
\t} else if (chg.sdp_cap && ((apsd & CHG_APSD_SDP) != 0 || apsd == 0) &&
\t    (apsd & CHG_APSD_HIGH_POWER) == 0) {
\t\t/* F46_14_CHG_SDP_CAP_POLL: opt-in vayu_chg_sdp_cap=1 leaves PC USB 2.0 SDP at UEFI 500 mA */
\t\twhy = "USB SDP port (APSD 0x1/0x0): capped at UEFI 500 mA (vayu_chg_sdp_cap=1)";
\t} else {
\t\twhy = chg_blocked();
\t}
\tif (why != NULL) {
\t\tchg.cool_polls = 0;
\t\tif (chg.raised) {
\t\t\tchg_restore(why);
\t\t}
\t\tif (chg.last_why != why) {
\t\t\tchg.last_why = why;
\t\t\tprintf("vayu-chg: holding at UEFI's limit (%s; %d mV, %d C, APSD %#x, status %d)\\n",
\t\t\t    why, battery_voltage_mv, hakios_battery_temperature(), apsd, status);
\t\t}
\t\treturn;
\t}
\tchg.last_why = NULL;""",
        "hakios.battery.c[sdp_cap_poll]",
    )
    statuses.append(f"sdp_cap_poll:{st3}")

    src, st4 = apply_hunk(
        src,
        "F46_14_CHG_SDP_CAP_INIT",
        """\tuint32_t enabled = 0, max_ma = 0, temp_max = 0, vbat_max = 0;
\tthread_t thread;

\tif (!PE_parse_boot_argn("vayu_chg_enable", &enabled, sizeof(enabled)) || enabled != 1) {
\t\treturn;                                 /* (0 or anything else: the base kernel, 1-in-1) */
\t}""",
        """\tuint32_t enabled = 0, max_ma = 0, temp_max = 0, vbat_max = 0, sdp_cap = 0;
\tthread_t thread;

\tif (!PE_parse_boot_argn("vayu_chg_enable", &enabled, sizeof(enabled)) || enabled != 1) {
\t\treturn;                                 /* (0 or anything else: the base kernel, 1-in-1) */
\t}
\t/* F46_14_CHG_SDP_CAP_INIT: opt-in vayu_chg_sdp_cap=1 (default 0) */
\tPE_parse_boot_argn("vayu_chg_sdp_cap", &sdp_cap, sizeof(sdp_cap));
\tchg.sdp_cap = (sdp_cap != 0);""",
        "hakios.battery.c[sdp_cap_init]",
    )
    statuses.append(f"sdp_cap_init:{st4}")

    src, st5 = apply_hunk(
        src,
        "F46_14_CHG_SDP_CAP_LOG",
        """\tprintf("vayu-chg: vayu_chg_enable=1: the input limit raised to %u mA when the cable, the battery and the PM8150B's "
\t    "die allow it (UEFI left %u mA), the watchdog petted every %u s, and back to UEFI's while the cell is at or "
\t    "above %d mV or %u.%u C, the die is at its alarm, or the charger is out of a charge phase; no FCC, no float "
\t    "voltage, no JEITA, no safety timer, no GPIO, no flash\\n", (uint32_t)chg.max_ma, chg.icl_uefi * CHG_STEP_MA,
\t    (uint32_t)(CHG_POLL_MS / 1000), chg.vbat_max_mv, (uint32_t)(chg.temp_max_c10 / 10),
\t    (uint32_t)(chg.temp_max_c10 % 10));""",
        """\t/* F46_14_CHG_SDP_CAP_LOG */
\tprintf("vayu-chg: vayu_chg_enable=1%s: the input limit raised to %u mA when the cable, the battery and the PM8150B's "
\t    "die allow it (UEFI left %u mA), the watchdog petted every %u s, and back to UEFI's while the cell is at or "
\t    "above %d mV or %u.%u C, the die is at its alarm, or the charger is out of a charge phase; no FCC, no float "
\t    "voltage, no JEITA, no safety timer, no GPIO, no flash\\n", chg.sdp_cap ? " vayu_chg_sdp_cap=1" : "",
\t    (uint32_t)chg.max_ma, chg.icl_uefi * CHG_STEP_MA, (uint32_t)(CHG_POLL_MS / 1000), chg.vbat_max_mv,
\t    (uint32_t)(chg.temp_max_c10 / 10), (uint32_t)(chg.temp_max_c10 % 10));""",
        "hakios.battery.c[sdp_cap_log]",
    )
    statuses.append(f"sdp_cap_log:{st5}")
    return src, statuses


# ---------------------------------------------------------------------------
# Target 4: mac-f12/tree/bsd/dev/vayu_cpufreq.c  [R46-05 P1-1]
# ---------------------------------------------------------------------------

def patch_vayu_cpufreq(src: str) -> Tuple[str, List[str]]:
    statuses: List[str] = []

    # Verify opt-in cpufreq_screen_off=1 is already present & wired cleanly
    if 'PE_parse_boot_argn("cpufreq_screen_off"' not in src or "governor.screen_hold" not in src:
        raise PatchError("vayu_cpufreq.c: expected existing opt-in cpufreq_screen_off=1 support missing")

    src, st1 = apply_hunk(
        src,
        "F46_14_CPUFREQ_PARSE_ORDER",
        """\tPE_parse_boot_argn("vayu_thermal", &on, sizeof(on));
\tPE_parse_boot_argn("vayu_thermal_hot", &hot, sizeof(hot));
\tgovernor_power_init();          /* (the o6 switches: cpufreq_gov_prop, cpufreq_screen_off, ...) */
\tPE_parse_boot_argn("cpufreq_gov", &gov, sizeof(gov));
\tPE_parse_boot_argn("cpufreq_gov_ms", &every, sizeof(every));
\tPE_parse_boot_argn("cpufreq_gov_log", &log, sizeof(log));
\tPE_parse_boot_argn("cpufreq_gov_log_ms", &log_ms, sizeof(log_ms));
\tPE_parse_boot_argn("cpufreq_gov_sum_ms", &sum_ms, sizeof(sum_ms));
\tPE_parse_boot_argn("cpufreq_touch_boost", &boost, sizeof(boost));
\tPE_parse_boot_argn("cpufreq_touch_boost_ms", &boost_ms, sizeof(boost_ms));
\tgovernor.on = gov != 0 && thermal.rows;     /* (macos_thermal alone: no row of ours to move) */
\tgovernor.touch_boost = boost != 0;
\tgovernor.touch_boost_ms = boost_ms > 5000 ? 5000 : boost_ms;""",
        """\tPE_parse_boot_argn("vayu_thermal", &on, sizeof(on));
\tPE_parse_boot_argn("vayu_thermal_hot", &hot, sizeof(hot));
\t/* F46_14_CPUFREQ_PARSE_ORDER: parse cpufreq_touch_boost_ms BEFORE governor_power_init() so
\t * cpufreq_touch_boost_fix=1 logs the real hold duration instead of misleading 0 ms. */
\tPE_parse_boot_argn("cpufreq_gov", &gov, sizeof(gov));
\tPE_parse_boot_argn("cpufreq_gov_ms", &every, sizeof(every));
\tPE_parse_boot_argn("cpufreq_gov_log", &log, sizeof(log));
\tPE_parse_boot_argn("cpufreq_gov_log_ms", &log_ms, sizeof(log_ms));
\tPE_parse_boot_argn("cpufreq_gov_sum_ms", &sum_ms, sizeof(sum_ms));
\tPE_parse_boot_argn("cpufreq_touch_boost", &boost, sizeof(boost));
\tPE_parse_boot_argn("cpufreq_touch_boost_ms", &boost_ms, sizeof(boost_ms));
\tgovernor.on = gov != 0 && thermal.rows;     /* (macos_thermal alone: no row of ours to move) */
\tgovernor.touch_boost = boost != 0;
\tgovernor.touch_boost_ms = boost_ms > 5000 ? 5000 : boost_ms;
\tgovernor_power_init();          /* (the o6 switches: cpufreq_gov_prop, cpufreq_screen_off, ...) */""",
        "vayu_cpufreq.c[parse_order]",
    )
    statuses.append(f"parse_order:{st1}")
    statuses.append("screen_off_opt_in:verified-present")
    return src, statuses


# ---------------------------------------------------------------------------
# Target 5: vayu_wifi_up_mac13.c / vayu_wifi_up_mac13.f45.c  [R46-03 P1-5]
# ---------------------------------------------------------------------------

def patch_wifi_up(src: str) -> Tuple[str, List[str]]:
    statuses: List[str] = []

    # Hunk 1: Fix ensure_dir_one() so pre-existing dirs with wrong owner (e.g. root:wheel) get chowned!
    src, st1 = apply_hunk(
        src,
        "F46_14_ENSURE_DIR_REPAIR_OWNER",
        """\tif (stat(path, &st) == 0) {
\t\tif (!S_ISDIR(st.st_mode)) {
\t\t\tfprintf(stderr, "vayu-wifi-up: %s exists and is not a directory\\n", path);
\t\t\treturn false;
\t\t}
\t\tif (force_chmod && !g_dry_run) {
\t\t\t(void)chmod(path, mode);
\t\t}
\t\treturn true;
\t}""",
        """\tif (stat(path, &st) == 0) {
\t\tif (!S_ISDIR(st.st_mode)) {
\t\t\tfprintf(stderr, "vayu-wifi-up: %s exists and is not a directory\\n", path);
\t\t\treturn false;
\t\t}
\t\tif (force_chmod && !g_dry_run) {
\t\t\t(void)chmod(path, mode);
\t\t}
\t\t/* F46_14_ENSURE_DIR_REPAIR_OWNER: repair pre-existing root:wheel user dirs */
\t\tif (set_owner && !g_dry_run && (st.st_uid != uid || st.st_gid != gid)) {
\t\t\t(void)chown(path, uid, gid);
\t\t}
\t\treturn true;
\t}""",
        "vayu_wifi_up_mac13.c[ensure_dir_one_owner]",
    )
    statuses.append(f"ensure_dir_one_owner:{st1}")

    # Hunk 2: Add desktoppicture.db + SQLite sidecars & /private/var/folders/.../com.apple.dock.launchpad/db
    # ownership repair helpers right before ensure_user_pref_dirs().
    src, st2 = apply_hunk(
        src,
        "F46_14_DOCK_LAUNCHPAD_OWNER_FIX",
        """static void
ensure_user_pref_dirs(const char *users_root)""",
        """/* F46_14_DOCK_LAUNCHPAD_OWNER_FIX: repair ownership of desktoppicture.db and launchpad/db
 * (plus SQLite -wal/-shm/-journal sidecars) so UserAccountUpdater/Dock running as desktop uid
 * never fails open() on root:wheel-owned files or directories. */
static void
repair_file_owner_if_exists(const char *path, uid_t uid, gid_t gid)
{
\tstruct stat st;

\tif (lstat(path, &st) != 0) {
\t\treturn;
\t}
\tif (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)) {
\t\treturn;
\t}
\tif (!g_dry_run && (st.st_uid != uid || st.st_gid != gid)) {
\t\t(void)chown(path, uid, gid);
\t}
}

static void
repair_dock_db_ownership(const char *home, uid_t uid, gid_t gid)
{
\tstatic const char *const files[] = {
\t\t"Library/Application Support/Dock/desktoppicture.db",
\t\t"Library/Application Support/Dock/desktoppicture.db-wal",
\t\t"Library/Application Support/Dock/desktoppicture.db-shm",
\t\t"Library/Application Support/Dock/desktoppicture.db-journal",
\t};
\tchar p[512];

\tfor (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
\t\tif (snprintf(p, sizeof(p), "%s/%s", home, files[i]) < (int)sizeof(p)) {
\t\t\trepair_file_owner_if_exists(p, uid, gid);
\t\t}
\t}
}

static bool
valid_var_folder_bucket(const char *name)
{
\tif (name == NULL || name[0] == '\\0' || strcmp(name, "zz") == 0 ||
\t    strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
\t\treturn false;
\t}
\tsize_t n = 0;
\tfor (const char *p = name; *p != '\\0'; p++, n++) {
\t\tbool ok = (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9');
\t\tif (!ok || n >= 2U) {
\t\t\treturn false;
\t\t}
\t}
\treturn n >= 1U && n <= 2U;
}

static void
repair_launchpad_db_ownership(const char *pfx)
{
\tchar vf[512];
\tDIR *d1;
\tstruct dirent *e1;

\tif (snprintf(vf, sizeof(vf), "%s/private/var/folders", pfx) >= (int)sizeof(vf)) {
\t\treturn;
\t}
\td1 = opendir(vf);
\tif (d1 == NULL) {
\t\treturn;
\t}
\twhile ((e1 = readdir(d1)) != NULL) {
\t\tchar bpath[512];
\t\tDIR *d2;
\t\tstruct dirent *e2;

\t\tif (!valid_var_folder_bucket(e1->d_name)) {
\t\t\tcontinue;
\t\t}
\t\tif (snprintf(bpath, sizeof(bpath), "%s/%s", vf, e1->d_name) >= (int)sizeof(bpath)) {
\t\t\tcontinue;
\t\t}
\t\td2 = opendir(bpath);
\t\tif (d2 == NULL) {
\t\t\tcontinue;
\t\t}
\t\twhile ((e2 = readdir(d2)) != NULL) {
\t\t\tchar u0[512], lp[512], lpdb[512], fpath[512];
\t\t\tstruct stat st0;

\t\t\tif (e2->d_name[0] == '.') {
\t\t\t\tcontinue;
\t\t\t}
\t\t\tif (snprintf(u0, sizeof(u0), "%s/%s/0", bpath, e2->d_name) >= (int)sizeof(u0)) {
\t\t\t\tcontinue;
\t\t\t}
\t\t\tif (lstat(u0, &st0) != 0 || !S_ISDIR(st0.st_mode)) {
\t\t\t\tcontinue;
\t\t\t}
\t\t\tif (st0.st_uid < 500U || st0.st_uid >= 65534U) {
\t\t\t\tcontinue;
\t\t\t}
\t\t\tif (snprintf(lp, sizeof(lp), "%s/com.apple.dock.launchpad", u0) < (int)sizeof(lp)) {
\t\t\t\t(void)ensure_dir_one(lp, 0700, false, st0.st_uid, st0.st_gid, true);
\t\t\t}
\t\t\tif (snprintf(lpdb, sizeof(lpdb), "%s/com.apple.dock.launchpad/db", u0) < (int)sizeof(lpdb)) {
\t\t\t\t(void)ensure_dir_one(lpdb, 0700, false, st0.st_uid, st0.st_gid, true);
\t\t\t\tstatic const char *const lpfiles[] = { "db", "db-wal", "db-shm", "db-journal" };
\t\t\t\tfor (size_t i = 0; i < sizeof(lpfiles) / sizeof(lpfiles[0]); i++) {
\t\t\t\t\tif (snprintf(fpath, sizeof(fpath), "%s/%s", lpdb, lpfiles[i]) < (int)sizeof(fpath)) {
\t\t\t\t\t\trepair_file_owner_if_exists(fpath, st0.st_uid, st0.st_gid);
\t\t\t\t\t}
\t\t\t\t}
\t\t\t}
\t\t}
\t\tclosedir(d2);
\t}
\tclosedir(d1);
}

static void
ensure_user_pref_dirs(const char *users_root)""",
        "vayu_wifi_up_mac13.c[dock_launchpad_helpers]",
    )
    statuses.append(f"dock_launchpad_helpers:{st2}")

    # Hunk 3: Call repair_dock_db_ownership() per user inside ensure_user_pref_dirs()
    src, st3 = apply_hunk(
        src,
        "F46_14_CALL_REPAIR_DOCK_DB",
        """\t\tfor (size_t i = 0; i < sizeof(rels) / sizeof(rels[0]); i++) {
\t\t\tif (snprintf(sub, sizeof(sub), "%s/%s", home, rels[i]) < (int)sizeof(sub)) {
\t\t\t\t(void)ensure_dir_one(sub, 0755, false, st.st_uid, st.st_gid, true);
\t\t\t}
\t\t}
\t\tusers_seen++;""",
        """\t\tfor (size_t i = 0; i < sizeof(rels) / sizeof(rels[0]); i++) {
\t\t\tif (snprintf(sub, sizeof(sub), "%s/%s", home, rels[i]) < (int)sizeof(sub)) {
\t\t\t\t(void)ensure_dir_one(sub, 0755, false, st.st_uid, st.st_gid, true);
\t\t\t}
\t\t}
\t\t/* F46_14_CALL_REPAIR_DOCK_DB */
\t\trepair_dock_db_ownership(home, st.st_uid, st.st_gid);
\t\tusers_seen++;""",
        "vayu_wifi_up_mac13.c[call_repair_dock_db]",
    )
    statuses.append(f"call_repair_dock_db:{st3}")

    # Hunk 4: Call repair_launchpad_db_ownership(pfx) from ensure_system_dirs()
    src, st4 = apply_hunk(
        src,
        "F46_14_CALL_REPAIR_LAUNCHPAD_DB",
        """\tif (users_override != NULL) {
\t\tensure_user_pref_dirs(users_override);
\t} else if (snprintf(p, sizeof(p), "%s/Users", pfx) < (int)sizeof(p)) {
\t\tensure_user_pref_dirs(p);
\t}
}""",
        """\tif (users_override != NULL) {
\t\tensure_user_pref_dirs(users_override);
\t} else if (snprintf(p, sizeof(p), "%s/Users", pfx) < (int)sizeof(p)) {
\t\tensure_user_pref_dirs(p);
\t}
\t/* F46_14_CALL_REPAIR_LAUNCHPAD_DB */
\trepair_launchpad_db_ownership(pfx);
}""",
        "vayu_wifi_up_mac13.c[call_repair_launchpad_db]",
    )
    statuses.append(f"call_repair_launchpad_db:{st4}")

    return src, statuses


def run_target(
    path: Path,
    patch_fn: Callable[[str], Tuple[str, List[str]]],
    is_c: bool,
    mode: str,
) -> Tuple[str, List[str]]:
    if not path.is_file():
        raise PatchError(f"missing target file: {path}")
    orig = path.read_text(encoding="utf-8")

    # Pass 1 (always in-memory first)
    p1, st1 = patch_fn(orig)
    check_forbidden(p1, str(path))
    if is_c:
        check_c_braces(p1, f"{path} [pass1]")

    # Pass 2 idempotency check (must be byte-identical no-op!)
    p2, st2 = patch_fn(p1)
    if p2 != p1:
        raise PatchError(f"{path}: NOT 2-pass idempotent (pass 2 modified output)!")
    for s in st2:
        if not (s.endswith(":already-applied") or s.endswith(":verified-present")):
            raise PatchError(f"{path}: unexpected pass-2 status '{s}'")

    if mode == "apply" and p1 != orig:
        tmp = path.with_suffix(path.suffix + ".f46_14.tmp")
        tmp.write_text(p1, encoding="utf-8")
        os.replace(tmp, path)
    return p1, st1


def main() -> int:
    ap = argparse.ArgumentParser(description="F46-14 mac-f12 & vayu-wifi-up 2-pass idempotent patcher")
    ap.add_argument("--kernel-tree", type=Path, help="Path to mac-f12/tree")
    ap.add_argument("--wifi-up", type=Path, help="Path to vayu_wifi_up_mac13(.f45).c")
    grp = ap.add_mutually_exclusive_group(required=True)
    grp.add_argument("--check", action="store_true", help="Read-only anchor & 2-pass check (zero writes)")
    grp.add_argument("--dry-run", action="store_true", help="In-memory Pass 1 + Pass 2 + brace check")
    grp.add_argument("--apply", action="store_true", help="Apply patches atomically")
    grp.add_argument("--self-test", action="store_true", help="Copy targets to temp dir and run Pass 1 + Pass 2")
    args = ap.parse_args()

    if not args.kernel_tree and not args.wifi_up:
        ap.error("provide at least one of --kernel-tree or --wifi-up")

    targets: List[Tuple[str, Path, Callable[[str], Tuple[str, List[str]]], bool]] = []
    if args.kernel_tree:
        kt = args.kernel_tree
        targets.extend([
            ("config/Makefile", kt / "config/Makefile", patch_config_makefile, False),
            ("bsd/dev/vayu_usbnet_ecm.c", kt / "bsd/dev/vayu_usbnet_ecm.c", patch_usbnet_ecm, True),
            ("bsd/dev/hakios.battery.c", kt / "bsd/dev/hakios.battery.c", patch_hakios_battery, True),
            ("bsd/dev/vayu_cpufreq.c", kt / "bsd/dev/vayu_cpufreq.c", patch_vayu_cpufreq, True),
        ])
    if args.wifi_up:
        targets.append(("vayu_wifi_up_mac13.c", args.wifi_up, patch_wifi_up, True))

    if args.self_test:
        with tempfile.TemporaryDirectory(prefix="f46_14_selftest_") as td:
            tdp = Path(td)
            for name, src_path, fn, is_c in targets:
                dst = tdp / name
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src_path, dst)
                # Pass 1 apply on temp copy
                _, st1 = run_target(dst, fn, is_c, "apply")
                # Pass 2 apply on temp copy (must report already-applied and keep hash identical)
                before = dst.read_bytes()
                _, st2 = run_target(dst, fn, is_c, "apply")
                after = dst.read_bytes()
                if before != after:
                    raise PatchError(f"self-test: {name} changed on pass 2!")
                print(f"[SELF-TEST PASS] {name}: pass1={st1} pass2={st2}")
        print("F46-14 SELF-TEST: ALL TARGETS 2-PASS IDEMPOTENT & BRACE-VALID")
        return 0

    mode = "apply" if args.apply else ("dry-run" if args.dry_run else "check")
    for name, path, fn, is_c in targets:
        _, st = run_target(path, fn, is_c, mode)
        print(f"[{mode.upper()} OK] {name} ({path}): {', '.join(st)}")
    print(f"F46-14 {mode.upper()}: ALL {len(targets)} TARGET(S) VERIFIED (2-pass idempotent, brace-checked)")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PatchError as exc:
        print(f"F46-14 PATCH ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
