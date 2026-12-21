#!/usr/bin/env python3
"""
apply_f44_04_mac_core_kernel.py -- Brace-checked, 2-pass idempotent kernel patcher for
build:/mnt/rb3/hakios-spill/mac-f12/tree/ (Round F44-04: macOS 13.4 Core Kernel Fixes).

Targets 4 files (ALL behavior changes strictly opt-in behind boot-args, default 0 / legacy):
  1. bsd/dev/vayu_cpufreq.c
     - Keeps `vayu_sdp_below=N` (default 50, clamped 0..95) preserving legacy behavior.
     - Adds opt-in `vayu_sdp_icl_lift=1` (default 0): reads PM8150B USBIN_ICL_CFG (0x213, 0x70)
       and FG VBAT (0x241, 0xa0/a1 shadow 0xa6/a7) read-only via hakios_spmi_peek().
       When ICL >= 900 mA AND VBAT >= 3600 mV, lifts SDP hold (so effective_level() does NOT
       force level 2 and cpufreq_busy_floor=1500 runs Kryo 485 cores >= 1500 MHz), while
       STILL enforcing thermal protection (vayu_thermal_hot) and emergency low-battery guard
       (VBAT < 3500 mV forces SDP hold ON with 3600 mV release hysteresis).
  2. iokit/Kernel/vayu.bt.dt.cpp
     - Behind opt-in `vayu_bt_hb_fix=N` (default 0 = disabled; 1 = IODataQueue/msgh_id=0,
       2 = msgh_id='BluT', 3 = OSNotificationHeader64) and optional `vayu_bt_hb_ms=N`
       (default 30000 ms, clamped 1000..60000 ms):
       Runs a bounded IOTimerEventSource on a dedicated IOWorkLoop (lock-ordered: WL gate ->
       fNotifyLock, never inverted) sending non-blocking Mach heartbeat notifications
       (mach_msg_send_from_kernel_with_options with MACH_SEND_TIMEOUT / MACH_MSG_TIMEOUT_NONE)
       on the registered 'BluT' (0x426c7554) port so macOS bluetoothd's 120s HeartBeatTimer
       never triggers BT_RESTART(reason=3716). Cleanly torn down in stop()/clientClose()/free()
       with exact 1:1 notification port reference release.
  3. iokit/Kernel/hakios.battery.cpp
     - Behind existing opt-in `vayu_battery_health=1` (default 0):
       * Publishes `Temperature` in AppleSmartBattery deci-Kelvin `(centiC / 10) + 2731`
         (fallback 2981 on out-of-range sentinel) instead of raw centi-C `3300`.
       * Computes and publishes `setTimeRemaining()`, `AvgTimeToFull`, `AvgTimeToEmpty`,
         and `InstantTimeToEmpty` (with 64-bit overflow-free arithmetic & 10 mA deadband).
       * Populates `BatteryData` with `MaxCapacity`, `PermanentFailureStatus`, and
         `BatteryHealthCondition` (plus top-level `BatteryHealthCondition`) alongside existing
         `CycleCount` / `DesignCapacity` so `powerd [batteryhealth]` logs 0 errors.
  4. iokit/Kernel/hakios.thermal.cpp
     - Fixes duplicate qualifier typo `const const OSSymbol *key;` -> `const OSSymbol *key;` at L55.

Usage:
  python3 apply_f44_04_mac_core_kernel.py --tree /path/to/mac-f12/tree [--check]
"""

import argparse
import pathlib
import sys
from typing import List, Tuple


def strip_c_comments_and_strings(src: str) -> str:
    out: List[str] = []
    i = 0
    n = len(src)
    state = "code"
    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if state == "code":
            if c == "/" and nxt == "/":
                state = "line_comment"
                i += 2
                continue
            if c == "/" and nxt == "*":
                state = "block_comment"
                i += 2
                continue
            if c == '"':
                state = "string"
                i += 1
                continue
            if c == "'":
                state = "char"
                i += 1
                continue
            out.append(c)
            i += 1
        elif state == "line_comment":
            if c == "\n":
                state = "code"
                out.append("\n")
            i += 1
        elif state == "block_comment":
            if c == "*" and nxt == "/":
                state = "code"
                i += 2
            else:
                if c == "\n":
                    out.append("\n")
                i += 1
        elif state == "string":
            if c == "\\" and i + 1 < n:
                i += 2
            elif c == '"':
                state = "code"
                i += 1
            else:
                i += 1
        elif state == "char":
            if c == "\\" and i + 1 < n:
                i += 2
            elif c == "'":
                state = "code"
                i += 1
            else:
                i += 1
    return "".join(out)


def verify_brace_delta(before: str, after: str, label: str) -> None:
    b = strip_c_comments_and_strings(before)
    a = strip_c_comments_and_strings(after)
    for op, cl in [("{", "}"), ("(", ")")]:
        db = b.count(op) - b.count(cl)
        da = a.count(op) - a.count(cl)
        if db != da:
            raise RuntimeError(
                f"[BRACE CHECK FAILED] {label}: delta({op}/{cl}) changed from {db} to {da}"
            )


def assert_present(text: str, needle: str, label: str, path: pathlib.Path) -> None:
    if needle not in text:
        raise RuntimeError(f"[INVARIANT MISSING] {label}: expected {needle!r} in {path}")


def apply_hunks(
    path: pathlib.Path,
    hunks: List[Tuple[str, str, str, str]],
    dry_run: bool,
) -> int:
    if not path.exists():
        raise RuntimeError(f"missing target file: {path}")
    orig = path.read_text(encoding="utf-8")
    text = orig
    changed = 0
    for sentinel, old, new, label in hunks:
        if sentinel in text:
            continue
        count = text.count(old)
        if count != 1:
            raise RuntimeError(f"[{path.name}:{label}] expected 1 match, found {count}")
        updated = text.replace(old, new, 1)
        verify_brace_delta(text, updated, f"{path.name}:{label}")
        text = updated
        changed += 1
    verify_brace_delta(orig, text, f"{path.name}:total")
    if not dry_run and changed > 0:
        path.write_text(text, encoding="utf-8")
    return changed


# ---------------------------------------------------------------------------
# 1. bsd/dev/vayu_cpufreq.c
# ---------------------------------------------------------------------------

def patch_vayu_cpufreq(tree: pathlib.Path, dry_run: bool) -> int:
    path = tree / "bsd" / "dev" / "vayu_cpufreq.c"
    orig = path.read_text(encoding="utf-8")
    assert_present(orig, "if (thermal.sdp_hold || governor.screen_hold)",
                   "effective_level sdp_hold check", path)
    assert_present(orig, 'PE_parse_boot_argn("vayu_sdp_below", &thermal.sdp_below, sizeof(thermal.sdp_below));',
                   "vayu_sdp_below parse", path)

    hunks: List[Tuple[str, str, str, str]] = [
        (
            "F44_04_SDP_ICL_LIFT_FIELD",
            "\tbool sdp_hold;                          /* charging from a PC port (SDP, 500 mA) with the battery low: level 2 */\n"
            "\tuint32_t sdp_on, sdp_below;             /* vayu_sdp_slow (default 1), vayu_sdp_below (default 50 %) */\n",
            "\tbool sdp_hold;                          /* charging from a PC port (SDP, 500 mA) with the battery low: level 2 */\n"
            "\tuint32_t sdp_on, sdp_below;             /* vayu_sdp_slow (default 1), vayu_sdp_below (default 50 %) */\n"
            "\tuint32_t sdp_icl_lift;                  /* F44_04_SDP_ICL_LIFT_FIELD: vayu_sdp_icl_lift=1 (default 0) */\n",
            "thermal struct sdp_icl_lift field",
        ),
        (
            "F44_04_SDP_CHECK_ICL_VBAT",
            "static void\n"
            "sdp_check(void)\n"
            "{\n"
            "\tuint8_t usbin, apsd, soc[2];\n"
            "\tbool plugged, sdp, held = thermal.sdp_hold;\n"
            "\tuint32_t percent;\n"
            "\n"
            "\tif (!thermal.sdp_on || !hakios_spmi_peek(0x213, 0x10, &usbin) || !hakios_spmi_peek(0x213, 0x08, &apsd) ||\n"
            "\t    !hakios_spmi_peek(0x240, 0x09, &soc[0]) || !hakios_spmi_peek(0x240, 0x0a, &soc[1]) || soc[0] != soc[1]) {\n"
            "\t\treturn;                                 /* (not read this time: as it was) */\n"
            "\t}\n"
            "\tplugged = (usbin & 0x10) != 0;\n"
            "\tsdp = (apsd & 0x01) != 0;\n"
            "\tpercent = (soc[0] * 100u + 127) / 255;\n"
            "\tif (!held && plugged && sdp && percent < thermal.sdp_below) {\n"
            "\t\tthermal.sdp_hold = true;\n"
            "\t} else if (held && (!plugged || !sdp || percent >= thermal.sdp_below + 5)) {\n"
            "\t\tthermal.sdp_hold = false;\n"
            "\t}\n"
            "\tif (thermal.sdp_hold != held) {\n"
            "\t\ttell(\"thermal: vayu: SDP hold %s (cable %s, APSD %#x%s, battery %u %%; below %u %% holds)\\n\", thermal.sdp_hold ? \"ON: the \"\n"
            "\t\t    \"slowest rows while a 500 mA PC port charges\" : \"off\", plugged ? \"in\" : \"out\", apsd, sdp ? \" = SDP\" : \"\", percent,\n"
            "\t\t    thermal.sdp_below);\n"
            "\t}\n"
            "}",
            "/* F44_04_SDP_CHECK_ICL_VBAT: read-only PM8150B FG VBAT (0x241, 0xa0/a1 shadow 0xa6/a7) */\n"
            "static bool\n"
            "sdp_read_vbat_mv(uint32_t *out_mv)\n"
            "{\n"
            "\tuint8_t a[2], b[2];\n"
            "\n"
            "\tfor (int tries = 0; tries < 3; tries++) {\n"
            "\t\tif (!hakios_spmi_peek(0x241, 0xa0, &a[0]) || !hakios_spmi_peek(0x241, 0xa1, &a[1]) ||\n"
            "\t\t    !hakios_spmi_peek(0x241, 0xa6, &b[0]) || !hakios_spmi_peek(0x241, 0xa7, &b[1])) {\n"
            "\t\t\treturn false;\n"
            "\t\t}\n"
            "\t\tif (a[0] == b[0] && a[1] == b[1]) {\n"
            "\t\t\tuint16_t raw = (uint16_t)((uint16_t)a[1] << 8 | a[0]);\n"
            "\t\t\tuint32_t mv = (uint32_t)(((uint64_t)raw * 122070ULL) / 1000000ULL);\n"
            "\t\t\tif (mv > 2500u && mv < 5000u) {\n"
            "\t\t\t\t*out_mv = mv;\n"
            "\t\t\t\treturn true;\n"
            "\t\t\t}\n"
            "\t\t\treturn false;\n"
            "\t\t}\n"
            "\t}\n"
            "\treturn false;\n"
            "}\n"
            "\n"
            "static void\n"
            "sdp_check(void)\n"
            "{\n"
            "\tuint8_t usbin, apsd, soc[2], icl_raw = 0;\n"
            "\tbool plugged, sdp, held = thermal.sdp_hold;\n"
            "\tbool icl_ok = false, vbat_ok = false;\n"
            "\tuint32_t percent, icl_ma = 0, vbat_mv = 0;\n"
            "\tconst char *why = NULL;\n"
            "\n"
            "\tif (!thermal.sdp_on || !hakios_spmi_peek(0x213, 0x10, &usbin) || !hakios_spmi_peek(0x213, 0x08, &apsd) ||\n"
            "\t    !hakios_spmi_peek(0x240, 0x09, &soc[0]) || !hakios_spmi_peek(0x240, 0x0a, &soc[1]) || soc[0] != soc[1]) {\n"
            "\t\treturn;                                 /* (not read this time: as it was) */\n"
            "\t}\n"
            "\tplugged = (usbin & 0x10) != 0;\n"
            "\tsdp = (apsd & 0x01) != 0;\n"
            "\tpercent = (soc[0] * 100u + 127) / 255;\n"
            "\tif (thermal.sdp_icl_lift != 0 && plugged && sdp) {\n"
            "\t\ticl_ok = hakios_spmi_peek(0x213, 0x70, &icl_raw);\n"
            "\t\tif (icl_ok) {\n"
            "\t\t\ticl_ma = (uint32_t)icl_raw * 50u;\n"
            "\t\t}\n"
            "\t\tvbat_ok = sdp_read_vbat_mv(&vbat_mv);\n"
            "\t\tif (vbat_ok && vbat_mv < 3500u) {\n"
            "\t\t\t/* Emergency low-battery guard: never brown out < 3500 mV */\n"
            "\t\t\tthermal.sdp_hold = true;\n"
            "\t\t\twhy = \"emerg vbat < 3500 mV\";\n"
            "\t\t} else if (icl_ok && icl_ma >= 900u && vbat_ok && vbat_mv >= 3600u) {\n"
            "\t\t\t/* Raised ICL (>= 900 mA) with healthy VBAT (>= 3600 mV): lift SDP hold */\n"
            "\t\t\tthermal.sdp_hold = false;\n"
            "\t\t\twhy = \"icl >= 900 mA & vbat >= 3600 mV\";\n"
            "\t\t} else if (icl_ok && icl_ma >= 900u && vbat_ok && !held) {\n"
            "\t\t\t/* Hysteresis band 3500..3599 mV while already lifted: stay lifted */\n"
            "\t\t\tthermal.sdp_hold = false;\n"
            "\t\t} else if (!held && percent < thermal.sdp_below) {\n"
            "\t\t\tthermal.sdp_hold = true;\n"
            "\t\t} else if (held && percent >= thermal.sdp_below + 5) {\n"
            "\t\t\tthermal.sdp_hold = false;\n"
            "\t\t}\n"
            "\t} else {\n"
            "\t\tif (!held && plugged && sdp && percent < thermal.sdp_below) {\n"
            "\t\t\tthermal.sdp_hold = true;\n"
            "\t\t} else if (held && (!plugged || !sdp || percent >= thermal.sdp_below + 5)) {\n"
            "\t\t\tthermal.sdp_hold = false;\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (thermal.sdp_hold != held) {\n"
            "\t\tif (thermal.sdp_icl_lift != 0) {\n"
            "\t\t\ttell(\"thermal: vayu: SDP hold %s (cable %s, APSD %#x%s, battery %u %%; below %u %% holds; \"\n"
            "\t\t\t    \"icl %u mA, vbat %u mV%s%s)\\n\",\n"
            "\t\t\t    thermal.sdp_hold ? \"ON: the slowest rows while a 500 mA PC port charges\" : \"off\",\n"
            "\t\t\t    plugged ? \"in\" : \"out\", apsd, sdp ? \" = SDP\" : \"\", percent, thermal.sdp_below,\n"
            "\t\t\t    icl_ma, vbat_mv, why != NULL ? \", \" : \"\", why != NULL ? why : \"\");\n"
            "\t\t} else {\n"
            "\t\t\ttell(\"thermal: vayu: SDP hold %s (cable %s, APSD %#x%s, battery %u %%; below %u %% holds)\\n\", thermal.sdp_hold ? \"ON: the \"\n"
            "\t\t\t    \"slowest rows while a 500 mA PC port charges\" : \"off\", plugged ? \"in\" : \"out\", apsd, sdp ? \" = SDP\" : \"\", percent,\n"
            "\t\t\t    thermal.sdp_below);\n"
            "\t\t}\n"
            "\t}\n"
            "}",
            "sdp_check ICL lift and emergency VBAT guard",
        ),
        (
            "F44_04_SDP_ICL_LIFT_BOOTARG",
            "\tthermal.sdp_on = 1;\n"
            "\tthermal.sdp_below = 50;\n"
            "\tPE_parse_boot_argn(\"vayu_sdp_slow\", &thermal.sdp_on, sizeof(thermal.sdp_on));\n"
            "\tPE_parse_boot_argn(\"vayu_sdp_below\", &thermal.sdp_below, sizeof(thermal.sdp_below));\n"
            "\tthermal.sdp_below = thermal.sdp_below > 95 ? 95 : thermal.sdp_below;",
            "\tthermal.sdp_on = 1;\n"
            "\tthermal.sdp_below = 50;\n"
            "\tthermal.sdp_icl_lift = 0;\n"
            "\tPE_parse_boot_argn(\"vayu_sdp_slow\", &thermal.sdp_on, sizeof(thermal.sdp_on));\n"
            "\tPE_parse_boot_argn(\"vayu_sdp_below\", &thermal.sdp_below, sizeof(thermal.sdp_below));\n"
            "\tPE_parse_boot_argn(\"vayu_sdp_icl_lift\", &thermal.sdp_icl_lift, sizeof(thermal.sdp_icl_lift)); /* F44_04_SDP_ICL_LIFT_BOOTARG */\n"
            "\tthermal.sdp_below = thermal.sdp_below > 95 ? 95 : thermal.sdp_below;\n"
            "\tif (thermal.sdp_icl_lift != 0) {\n"
            "\t\ttell(\"thermal: vayu: vayu_sdp_icl_lift=1: lift SDP hold when ICL >= 900 mA & VBAT >= 3600 mV \"\n"
            "\t\t    \"(emergency guard < 3500 mV, sdp_below=%u %%)\\n\", thermal.sdp_below);\n"
            "\t}",
            "vayu_thermal_init parse vayu_sdp_icl_lift",
        ),
    ]
    return apply_hunks(path, hunks, dry_run)


# ---------------------------------------------------------------------------
# 2. iokit/Kernel/vayu.bt.dt.cpp
# ---------------------------------------------------------------------------

def patch_vayu_bt_dt(tree: pathlib.Path, dry_run: bool) -> int:
    path = tree / "iokit" / "Kernel" / "vayu.bt.dt.cpp"
    orig = path.read_text(encoding="utf-8")
    assert_present(orig, "class IOBluetoothHCIUserClient : public IOUserClient",
                   "IOBluetoothHCIUserClient class", path)
    assert_present(orig, "IOBluetoothHCIUserClient::registerNotificationPort(mach_port_t port, UInt32 type,",
                   "registerNotificationPort definition", path)

    hunks: List[Tuple[str, str, str, str]] = [
        (
            "F44_04_BT_HB_INCLUDES",
            "#include <IOKit/IOUserClient.h>\n"
            "#include <IOKit/IOBufferMemoryDescriptor.h>\n",
            "#include <IOKit/IOUserClient.h>\n"
            "#include <IOKit/IOBufferMemoryDescriptor.h>\n"
            "/* F44_04_BT_HB_INCLUDES: opt-in vayu_bt_hb_fix=1 timer & Mach notify headers */\n"
            "#include <IOKit/IOLocks.h>\n"
            "#include <IOKit/IOTimerEventSource.h>\n"
            "#include <IOKit/IOWorkLoop.h>\n"
            "#include <IOKit/OSMessageNotification.h>\n"
            "#include <kern/ipc_mig.h>\n"
            "#include <mach/message.h>\n"
            "#include <pexpert/pexpert.h>\n",
            "add IOLocks/IOTimerEventSource/IOWorkLoop/ipc_mig/pexpert includes",
        ),
        (
            "F44_04_BT_HB_CONFIG",
            "#define VAYU_BT_UC_NAME_MAX     248             /* Read_Local_Name's field: 248 bytes, NUL padded */\n",
            "#define VAYU_BT_UC_NAME_MAX     248             /* Read_Local_Name's field: 248 bytes, NUL padded */\n"
            "/* F44_04_BT_HB_CONFIG: opt-in 'BluT' heartbeat notification behind vayu_bt_hb_fix=1 (default 0) */\n"
            "#define VAYU_BT_NOTIFY_TYPE_BLUT        0x426c7554u\n"
            "#define VAYU_BT_HB_PERIOD_DEFAULT_MS    30000u\n"
            "#define VAYU_BT_HB_PERIOD_MIN_MS        1000u\n"
            "#define VAYU_BT_HB_PERIOD_MAX_MS        60000u\n"
            "#define VAYU_BT_HB_MAX_CONSEC_ERRS      8u\n"
            "\n"
            "static uint32_t\n"
            "vayu_bt_hb_fix_mode(void)\n"
            "{\n"
            "\tstatic bool checked = false;\n"
            "\tstatic uint32_t mode = 0u;\n"
            "\n"
            "\tif (!checked) {\n"
            "\t\tuint32_t v = 0u;\n"
            "\t\tif (PE_parse_boot_argn(\"vayu_bt_hb_fix\", &v, sizeof(v))) {\n"
            "\t\t\tmode = v;\n"
            "\t\t}\n"
            "\t\tchecked = true;\n"
            "\t}\n"
            "\treturn mode;\n"
            "}\n"
            "\n"
            "static uint32_t\n"
            "vayu_bt_hb_period_ms(void)\n"
            "{\n"
            "\tstatic bool checked = false;\n"
            "\tstatic uint32_t ms = VAYU_BT_HB_PERIOD_DEFAULT_MS;\n"
            "\n"
            "\tif (!checked) {\n"
            "\t\tuint32_t v = 0u;\n"
            "\t\tif (PE_parse_boot_argn(\"vayu_bt_hb_ms\", &v, sizeof(v)) && v != 0u) {\n"
            "\t\t\tms = v < VAYU_BT_HB_PERIOD_MIN_MS ? VAYU_BT_HB_PERIOD_MIN_MS :\n"
            "\t\t\t     v > VAYU_BT_HB_PERIOD_MAX_MS ? VAYU_BT_HB_PERIOD_MAX_MS : v;\n"
            "\t\t}\n"
            "\t\tchecked = true;\n"
            "\t}\n"
            "\treturn ms;\n"
            "}\n",
            "add vayu_bt_hb_fix boot-arg helpers",
        ),
        (
            "F44_04_BT_HB_MEMBERS",
            "\tuint32_t                   fType;\n"
            "\tchar                       fName[32];\n"
            "\n"
            "\tIOReturn method(uint32_t selector, IOExternalMethodArguments * args);\n"
            "\tIOReturn unknown(uint32_t selector, IOExternalMethodArguments * args);\n"
            "\tIOReturn answer(IOExternalMethodArguments * args, const uint8_t * bytes, uint32_t length,\n"
            "\t    uint64_t * out);\n"
            "\n"
            "public:\n"
            "\tvirtual bool initWithTask(task_t owningTask, void * securityID, UInt32 type,\n"
            "\t    OSDictionary * properties) APPLE_KEXT_OVERRIDE;\n"
            "\tvirtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;\n"
            "\tvirtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;\n"
            "\tvirtual void free(void) APPLE_KEXT_OVERRIDE;",
            "\tuint32_t                   fType;\n"
            "\tchar                       fName[32];\n"
            "\t/* F44_04_BT_HB_MEMBERS: lock order is ALWAYS fHeartbeatWL gate -> fNotifyLock */\n"
            "\tIOLock *                   fNotifyLock;\n"
            "\tIOWorkLoop *               fHeartbeatWL;\n"
            "\tIOTimerEventSource *       fHeartbeatTimer;\n"
            "\tbool                       fHeartbeatClosing;\n"
            "\tuint32_t                   fHeartbeatSent;\n"
            "\tuint32_t                   fHeartbeatConsecErrs;\n"
            "\n"
            "\tIOReturn method(uint32_t selector, IOExternalMethodArguments * args);\n"
            "\tIOReturn unknown(uint32_t selector, IOExternalMethodArguments * args);\n"
            "\tIOReturn answer(IOExternalMethodArguments * args, const uint8_t * bytes, uint32_t length,\n"
            "\t    uint64_t * out);\n"
            "\tvoid teardownHeartbeat(void);\n"
            "\tvoid sendHeartbeatTick(IOTimerEventSource * sender);\n"
            "\tstatic void heartbeatTimerAction(OSObject * owner, IOTimerEventSource * sender);\n"
            "\n"
            "public:\n"
            "\tvirtual bool initWithTask(task_t owningTask, void * securityID, UInt32 type,\n"
            "\t    OSDictionary * properties) APPLE_KEXT_OVERRIDE;\n"
            "\tvirtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;\n"
            "\tvirtual void stop(IOService * provider) APPLE_KEXT_OVERRIDE;\n"
            "\tvirtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;\n"
            "\tvirtual void free(void) APPLE_KEXT_OVERRIDE;",
            "add heartbeat members and methods to IOBluetoothHCIUserClient",
        ),
        (
            "F44_04_BT_HB_INIT",
            "\tfType = type;\n"
            "\tfName[0] = 0;\n"
            "\tproc_selfname(fName, sizeof(fName));\n"
            "\treturn true;\n"
            "}",
            "\tfType = type;\n"
            "\tfName[0] = 0;\n"
            "\tproc_selfname(fName, sizeof(fName));\n"
            "\t/* F44_04_BT_HB_INIT */\n"
            "\tfNotifyLock = IOLockAlloc();\n"
            "\tfHeartbeatWL = NULL;\n"
            "\tfHeartbeatTimer = NULL;\n"
            "\tfHeartbeatClosing = false;\n"
            "\tfHeartbeatSent = 0;\n"
            "\tfHeartbeatConsecErrs = 0;\n"
            "\treturn true;\n"
            "}",
            "initialize heartbeat fields in initWithTask",
        ),
        (
            "F44_04_BT_HB_START",
            "\tbtucLog(\"IOBluetoothHCIController: %s[%d] opened type %u: IOBluetoothHCIUserClient is up \"\n"
            "\t    \"(controller power %u, transport %s)\\n\", fName, proc_selfpid(), (unsigned)fType,\n"
            "\t    (unsigned)fOwner->controllerPowerState(),\n"
            "\t    vayu_bt_bridge_transport_up() ? \"up\" : \"not up\");\n"
            "\treturn true;\n"
            "}",
            "\t/* F44_04_BT_HB_START: create bounded 30s heartbeat timer only when vayu_bt_hb_fix != 0 */\n"
            "\tif (vayu_bt_hb_fix_mode() != 0u && fNotifyLock != NULL) {\n"
            "\t\tIOWorkLoop * wl = IOWorkLoop::workLoop();\n"
            "\t\tIOTimerEventSource * timer = NULL;\n"
            "\t\tif (wl != NULL) {\n"
            "\t\t\ttimer = IOTimerEventSource::timerEventSource(this,\n"
            "\t\t\t    &IOBluetoothHCIUserClient::heartbeatTimerAction);\n"
            "\t\t\tif (timer != NULL && wl->addEventSource(timer) == kIOReturnSuccess) {\n"
            "\t\t\t\tIOLockLock(fNotifyLock);\n"
            "\t\t\t\tfHeartbeatWL = wl;\n"
            "\t\t\t\tfHeartbeatTimer = timer;\n"
            "\t\t\t\tIOLockUnlock(fNotifyLock);\n"
            "\t\t\t\twl = NULL;\n"
            "\t\t\t\ttimer = NULL;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tOSSafeReleaseNULL(timer);\n"
            "\t\tOSSafeReleaseNULL(wl);\n"
            "\t}\n"
            "\tbtucLog(\"IOBluetoothHCIController: %s[%d] opened type %u: IOBluetoothHCIUserClient is up \"\n"
            "\t    \"(controller power %u, transport %s, hb_fix %u)\\n\", fName, proc_selfpid(), (unsigned)fType,\n"
            "\t    (unsigned)fOwner->controllerPowerState(),\n"
            "\t    vayu_bt_bridge_transport_up() ? \"up\" : \"not up\", (unsigned)vayu_bt_hb_fix_mode());\n"
            "\treturn true;\n"
            "}",
            "set up opt-in heartbeat workloop and timer in start()",
        ),
        (
            "F44_04_BT_HB_LIFECYCLE",
            "IOReturn\n"
            "IOBluetoothHCIUserClient::clientClose(void)\n"
            "{\n"
            "\tfor (unsigned i = 0; i < 4; i++) {\n"
            "\t\tif (fNotifyPorts[i] != NULL) {\n"
            "\t\t\treleaseNotificationPort(fNotifyPorts[i]);\n"
            "\t\t\tfNotifyPorts[i] = NULL;\n"
            "\t\t}\n"
            "\t\tfNotifyUsed[i] = false;\n"
            "\t\tfNotifyTypes[i] = 0;\n"
            "\t\tfNotifyRefCon[i] = 0;\n"
            "\t}\n"
            "\tif (!isInactive()) {\n"
            "\t\tterminate();\n"
            "\t}\n"
            "\treturn kIOReturnSuccess;\n"
            "}\n"
            "\n"
            "void\n"
            "IOBluetoothHCIUserClient::free(void)\n"
            "{\n"
            "\tfor (unsigned i = 0; i < 4; i++) {\n"
            "\t\tif (fNotifyPorts[i] != NULL) {\n"
            "\t\t\treleaseNotificationPort(fNotifyPorts[i]);\n"
            "\t\t\tfNotifyPorts[i] = NULL;\n"
            "\t\t}\n"
            "\t\tif (fShmem[i] != NULL) {\n"
            "\t\t\tfShmem[i]->release();\n"
            "\t\t\tfShmem[i] = NULL;\n"
            "\t\t}\n"
            "\t\tfShmemUsed[i] = false;\n"
            "\t}\n"
            "\tIOUserClient::free();\n"
            "}",
            "/* F44_04_BT_HB_LIFECYCLE: idempotent teardown + bounded non-blocking Mach heartbeat */\n"
            "void\n"
            "IOBluetoothHCIUserClient::teardownHeartbeat(void)\n"
            "{\n"
            "\tIOTimerEventSource * timer = NULL;\n"
            "\tIOWorkLoop * wl = NULL;\n"
            "\n"
            "\tif (fNotifyLock != NULL) {\n"
            "\t\tIOLockLock(fNotifyLock);\n"
            "\t\tfHeartbeatClosing = true;\n"
            "\t\ttimer = fHeartbeatTimer;\n"
            "\t\tfHeartbeatTimer = NULL;\n"
            "\t\twl = fHeartbeatWL;\n"
            "\t\tfHeartbeatWL = NULL;\n"
            "\t\tIOLockUnlock(fNotifyLock);\n"
            "\t} else {\n"
            "\t\tfHeartbeatClosing = true;\n"
            "\t\ttimer = fHeartbeatTimer;\n"
            "\t\tfHeartbeatTimer = NULL;\n"
            "\t\twl = fHeartbeatWL;\n"
            "\t\tfHeartbeatWL = NULL;\n"
            "\t}\n"
            "\tif (timer != NULL) {\n"
            "\t\ttimer->cancelTimeout();\n"
            "\t\tif (wl != NULL) {\n"
            "\t\t\twl->removeEventSource(timer);\n"
            "\t\t}\n"
            "\t\ttimer->release();\n"
            "\t}\n"
            "\tif (wl != NULL) {\n"
            "\t\twl->release();\n"
            "\t}\n"
            "}\n"
            "\n"
            "void\n"
            "IOBluetoothHCIUserClient::heartbeatTimerAction(OSObject * owner, IOTimerEventSource * sender)\n"
            "{\n"
            "\tIOBluetoothHCIUserClient * self = OSDynamicCast(IOBluetoothHCIUserClient, owner);\n"
            "\n"
            "\tif (self != NULL) {\n"
            "\t\tself->sendHeartbeatTick(sender);\n"
            "\t}\n"
            "}\n"
            "\n"
            "void\n"
            "IOBluetoothHCIUserClient::sendHeartbeatTick(IOTimerEventSource * sender)\n"
            "{\n"
            "\tuint32_t mode = vayu_bt_hb_fix_mode();\n"
            "\tbool rearm = false;\n"
            "\tmach_msg_return_t kr = MACH_MSG_SUCCESS;\n"
            "\tbool log_first = false;\n"
            "\tbool log_err = false;\n"
            "\tuint32_t sent_snap = 0;\n"
            "\n"
            "\tif (mode == 0u || fNotifyLock == NULL) {\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tIOLockLock(fNotifyLock);\n"
            "\tif (!fHeartbeatClosing && !isInactive()) {\n"
            "\t\tmach_port_t port = NULL;\n"
            "\t\tio_user_reference_t refCon = 0;\n"
            "\t\tfor (unsigned i = 0; i < 4; i++) {\n"
            "\t\t\tif (fNotifyUsed[i] && fNotifyTypes[i] == VAYU_BT_NOTIFY_TYPE_BLUT &&\n"
            "\t\t\t    fNotifyPorts[i] != NULL) {\n"
            "\t\t\t\tport = fNotifyPorts[i];\n"
            "\t\t\t\trefCon = fNotifyRefCon[i];\n"
            "\t\t\t\tbreak;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tif (port != NULL) {\n"
            "\t\t\tif (mode == 3u) {\n"
            "\t\t\t\tstruct {\n"
            "\t\t\t\t\tmach_msg_header_t      hdr;\n"
            "\t\t\t\t\tOSNotificationHeader64 notify;\n"
            "\t\t\t\t} msg;\n"
            "\t\t\t\tbzero(&msg, sizeof(msg));\n"
            "\t\t\t\tmsg.hdr.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);\n"
            "\t\t\t\tmsg.hdr.msgh_size = sizeof(msg);\n"
            "\t\t\t\tmsg.hdr.msgh_remote_port = port;\n"
            "\t\t\t\tmsg.hdr.msgh_local_port = MACH_PORT_NULL;\n"
            "\t\t\t\tmsg.hdr.msgh_id = kOSNotificationMessageID;\n"
            "\t\t\t\tmsg.notify.size = 0;\n"
            "\t\t\t\tmsg.notify.type = VAYU_BT_NOTIFY_TYPE_BLUT;\n"
            "\t\t\t\tmsg.notify.reference[1] = refCon;\n"
            "\t\t\t\tkr = mach_msg_send_from_kernel_with_options(&msg.hdr, msg.hdr.msgh_size,\n"
            "\t\t\t\t    MACH_SEND_TIMEOUT, MACH_MSG_TIMEOUT_NONE);\n"
            "\t\t\t} else {\n"
            "\t\t\t\tmach_msg_header_t msg;\n"
            "\t\t\t\tbzero(&msg, sizeof(msg));\n"
            "\t\t\t\tmsg.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);\n"
            "\t\t\t\tmsg.msgh_size = sizeof(msg);\n"
            "\t\t\t\tmsg.msgh_remote_port = port;\n"
            "\t\t\t\tmsg.msgh_local_port = MACH_PORT_NULL;\n"
            "\t\t\t\tmsg.msgh_id = (mode == 2u) ? (mach_msg_id_t)VAYU_BT_NOTIFY_TYPE_BLUT : 0;\n"
            "\t\t\t\tkr = mach_msg_send_from_kernel_with_options(&msg, msg.msgh_size,\n"
            "\t\t\t\t    MACH_SEND_TIMEOUT, MACH_MSG_TIMEOUT_NONE);\n"
            "\t\t\t}\n"
            "\t\t\tif (kr == MACH_MSG_SUCCESS || kr == MACH_SEND_TIMED_OUT) {\n"
            "\t\t\t\tfHeartbeatSent++;\n"
            "\t\t\t\tfHeartbeatConsecErrs = 0;\n"
            "\t\t\t\tsent_snap = fHeartbeatSent;\n"
            "\t\t\t\tlog_first = (fHeartbeatSent == 1);\n"
            "\t\t\t\trearm = !fHeartbeatClosing;\n"
            "\t\t\t} else if (kr == MACH_SEND_INVALID_DEST) {\n"
            "\t\t\t\tfHeartbeatConsecErrs++;\n"
            "\t\t\t\tsent_snap = fHeartbeatSent;\n"
            "\t\t\t\tlog_err = true;\n"
            "\t\t\t\trearm = false;\n"
            "\t\t\t} else {\n"
            "\t\t\t\tfHeartbeatConsecErrs++;\n"
            "\t\t\t\tsent_snap = fHeartbeatSent;\n"
            "\t\t\t\tlog_err = (fHeartbeatConsecErrs == 1 || fHeartbeatConsecErrs >= VAYU_BT_HB_MAX_CONSEC_ERRS);\n"
            "\t\t\t\trearm = !fHeartbeatClosing && (fHeartbeatConsecErrs < VAYU_BT_HB_MAX_CONSEC_ERRS);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "\tIOLockUnlock(fNotifyLock);\n"
            "\tif (log_first) {\n"
            "\t\tbtucLog(\"IOBluetoothHCIController: %s 'BluT' heartbeat #1 sent (mode %u, period %u ms, kr %#x)\\n\",\n"
            "\t\t    fName, (unsigned)mode, (unsigned)vayu_bt_hb_period_ms(), (unsigned)kr);\n"
            "\t} else if (log_err) {\n"
            "\t\tbtucLog(\"IOBluetoothHCIController: %s 'BluT' heartbeat send kr=%#x (sent %u, rearm %u)\\n\",\n"
            "\t\t    fName, (unsigned)kr, (unsigned)sent_snap, rearm ? 1u : 0u);\n"
            "\t}\n"
            "\tif (rearm && sender != NULL) {\n"
            "\t\tsender->setTimeoutMS(vayu_bt_hb_period_ms());\n"
            "\t}\n"
            "}\n"
            "\n"
            "void\n"
            "IOBluetoothHCIUserClient::stop(IOService * provider)\n"
            "{\n"
            "\tteardownHeartbeat();\n"
            "\tIOUserClient::stop(provider);\n"
            "}\n"
            "\n"
            "IOReturn\n"
            "IOBluetoothHCIUserClient::clientClose(void)\n"
            "{\n"
            "\tmach_port_t to_release[4] = { NULL, NULL, NULL, NULL };\n"
            "\n"
            "\tteardownHeartbeat();\n"
            "\tif (fNotifyLock != NULL) {\n"
            "\t\tIOLockLock(fNotifyLock);\n"
            "\t}\n"
            "\tfor (unsigned i = 0; i < 4; i++) {\n"
            "\t\tto_release[i] = fNotifyPorts[i];\n"
            "\t\tfNotifyPorts[i] = NULL;\n"
            "\t\tfNotifyUsed[i] = false;\n"
            "\t\tfNotifyTypes[i] = 0;\n"
            "\t\tfNotifyRefCon[i] = 0;\n"
            "\t}\n"
            "\tif (fNotifyLock != NULL) {\n"
            "\t\tIOLockUnlock(fNotifyLock);\n"
            "\t}\n"
            "\tfor (unsigned i = 0; i < 4; i++) {\n"
            "\t\tif (to_release[i] != NULL) {\n"
            "\t\t\treleaseNotificationPort(to_release[i]);\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (!isInactive()) {\n"
            "\t\tterminate();\n"
            "\t}\n"
            "\treturn kIOReturnSuccess;\n"
            "}\n"
            "\n"
            "void\n"
            "IOBluetoothHCIUserClient::free(void)\n"
            "{\n"
            "\tmach_port_t to_release[4] = { NULL, NULL, NULL, NULL };\n"
            "\n"
            "\tteardownHeartbeat();\n"
            "\tif (fNotifyLock != NULL) {\n"
            "\t\tIOLockLock(fNotifyLock);\n"
            "\t}\n"
            "\tfor (unsigned i = 0; i < 4; i++) {\n"
            "\t\tto_release[i] = fNotifyPorts[i];\n"
            "\t\tfNotifyPorts[i] = NULL;\n"
            "\t\tfNotifyUsed[i] = false;\n"
            "\t\tfNotifyTypes[i] = 0;\n"
            "\t\tfNotifyRefCon[i] = 0;\n"
            "\t}\n"
            "\tif (fNotifyLock != NULL) {\n"
            "\t\tIOLockUnlock(fNotifyLock);\n"
            "\t}\n"
            "\tfor (unsigned i = 0; i < 4; i++) {\n"
            "\t\tif (to_release[i] != NULL) {\n"
            "\t\t\treleaseNotificationPort(to_release[i]);\n"
            "\t\t}\n"
            "\t\tif (fShmem[i] != NULL) {\n"
            "\t\t\tfShmem[i]->release();\n"
            "\t\t\tfShmem[i] = NULL;\n"
            "\t\t}\n"
            "\t\tfShmemUsed[i] = false;\n"
            "\t}\n"
            "\tif (fNotifyLock != NULL) {\n"
            "\t\tIOLockFree(fNotifyLock);\n"
            "\t\tfNotifyLock = NULL;\n"
            "\t}\n"
            "\tIOUserClient::free();\n"
            "}",
            "add teardownHeartbeat/sendHeartbeatTick/stop and lock-safe clientClose/free",
        ),
        (
            "F44_04_BT_HB_REGPORT",
            "IOReturn\n"
            "IOBluetoothHCIUserClient::registerNotificationPort(mach_port_t port, UInt32 type,\n"
            "    io_user_reference_t refCon)\n"
            "{\n"
            "\tmach_port_t old;\n"
            "\n"
            "\t/*\n"
            "\t * Type 0 is the one port this client keeps: the HCI event notifications IOBluetooth's\n"
            "\t * host-controller side asks for. The port is a right the kernel owns once the call is in, so\n"
            "\t * exactly one release follows it: the next port of the same type, clientClose() or free().\n"
            "\t * Nothing is sent to it yet -- the notification's own layout is not in any header this tree\n"
            "\t * has, and a message of the wrong shape is worse than none; the client says so in the log.\n"
            "\t */\n"
            "\tunsigned slot = 4;\n"
            "\tfor (unsigned i = 0; i < 4; i++) {\n"
            "\t\tif (fNotifyUsed[i] && fNotifyTypes[i] == type) {\n"
            "\t\t\tslot = i;\n"
            "\t\t\tbreak;\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (slot == 4) {\n"
            "\t\tfor (unsigned i = 0; i < 4; i++) {\n"
            "\t\t\tif (!fNotifyUsed[i]) {\n"
            "\t\t\t\tslot = i;\n"
            "\t\t\t\tbreak;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (slot == 4) {\n"
            "\t\tslot = 3;\n"
            "\t}\n"
            "\told = fNotifyPorts[slot];\n"
            "\tfNotifyUsed[slot] = (port != NULL);\n"
            "\tfNotifyTypes[slot] = type;\n"
            "\tfNotifyPorts[slot] = port;\n"
            "\tfNotifyRefCon[slot] = refCon;\n"
            "\tif (old != NULL) {\n"
            "\t\treleaseNotificationPort(old);\n"
            "\t}\n"
            "\tbtucLog(\"IOBluetoothHCIController: %s[%d] notification port for type %#x slot %u (reference %#llx)\\n\",\n"
            "\t    fName, proc_selfpid(), (unsigned)type, slot, (unsigned long long)refCon);\n"
            "\treturn kIOReturnSuccess;\n"
            "}",
            "IOReturn\n"
            "IOBluetoothHCIUserClient::registerNotificationPort(mach_port_t port, UInt32 type,\n"
            "    io_user_reference_t refCon)\n"
            "{\n"
            "\tmach_port_t old = NULL;\n"
            "\tIOTimerEventSource * timer = NULL;\n"
            "\tbool arm_hb = false, cancel_hb = false;\n"
            "\tunsigned slot = 4;\n"
            "\n"
            "\t/* F44_04_BT_HB_REGPORT: lock-protected slot update; retain timer before unlock to keep WL->lock order */\n"
            "\tif (fNotifyLock != NULL) {\n"
            "\t\tIOLockLock(fNotifyLock);\n"
            "\t}\n"
            "\tfor (unsigned i = 0; i < 4; i++) {\n"
            "\t\tif (fNotifyUsed[i] && fNotifyTypes[i] == type) {\n"
            "\t\t\tslot = i;\n"
            "\t\t\tbreak;\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (slot == 4) {\n"
            "\t\tfor (unsigned i = 0; i < 4; i++) {\n"
            "\t\t\tif (!fNotifyUsed[i]) {\n"
            "\t\t\t\tslot = i;\n"
            "\t\t\t\tbreak;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (slot == 4) {\n"
            "\t\tslot = 3;\n"
            "\t}\n"
            "\told = fNotifyPorts[slot];\n"
            "\tfNotifyUsed[slot] = (port != NULL);\n"
            "\tfNotifyTypes[slot] = type;\n"
            "\tfNotifyPorts[slot] = port;\n"
            "\tfNotifyRefCon[slot] = refCon;\n"
            "\tif (vayu_bt_hb_fix_mode() != 0u && type == VAYU_BT_NOTIFY_TYPE_BLUT &&\n"
            "\t    !fHeartbeatClosing && fHeartbeatTimer != NULL) {\n"
            "\t\tfHeartbeatConsecErrs = 0;\n"
            "\t\ttimer = fHeartbeatTimer;\n"
            "\t\ttimer->retain();\n"
            "\t\tarm_hb = (port != NULL);\n"
            "\t\tcancel_hb = (port == NULL);\n"
            "\t}\n"
            "\tif (fNotifyLock != NULL) {\n"
            "\t\tIOLockUnlock(fNotifyLock);\n"
            "\t}\n"
            "\tif (old != NULL) {\n"
            "\t\treleaseNotificationPort(old);\n"
            "\t}\n"
            "\tif (timer != NULL) {\n"
            "\t\tif (arm_hb) {\n"
            "\t\t\ttimer->setTimeoutMS(vayu_bt_hb_period_ms());\n"
            "\t\t} else if (cancel_hb) {\n"
            "\t\t\ttimer->cancelTimeout();\n"
            "\t\t}\n"
            "\t\ttimer->release();\n"
            "\t}\n"
            "\tbtucLog(\"IOBluetoothHCIController: %s[%d] notification port for type %#x slot %u (reference %#llx%s)\\n\",\n"
            "\t    fName, proc_selfpid(), (unsigned)type, slot, (unsigned long long)refCon,\n"
            "\t    arm_hb ? \", hb armed\" : \"\");\n"
            "\treturn kIOReturnSuccess;\n"
            "}",
            "arm/cancel opt-in 'BluT' heartbeat timer in registerNotificationPort",
        ),
    ]
    return apply_hunks(path, hunks, dry_run)


# ---------------------------------------------------------------------------
# 3. iokit/Kernel/hakios.battery.cpp
# ---------------------------------------------------------------------------

def patch_hakios_battery(tree: pathlib.Path, dry_run: bool) -> int:
    path = tree / "iokit" / "Kernel" / "hakios.battery.cpp"
    orig = path.read_text(encoding="utf-8")
    assert_present(orig, 'number("Temperature", b->temperature_hundredths);',
                   "Temperature property line", path)
    assert_present(orig, "HakiosBattery::publishHealth(const struct hakios_battery_state * b, int percent)",
                   "publishHealth definition", path)

    hunks: List[Tuple[str, str, str, str]] = [
        (
            "F44_04_BATT_HEALTH_DATA_AND_TIME",
            "\tnumber(\"DesignCycleCount9C\", 1000);\n"
            "\tnumber(\"PermanentFailureStatus\", 0);\n"
            "\tnumber(\"MaxErr\", 1);\n"
            "\tnumber(\"BatteryInvalidWakeSeconds\", 30);\n"
            "\tstring(kIOPMPSBatteryHealthKey, \"Good\");\n"
            "\tstring(kIOPMPSHealthConfidenceKey, \"Good\");\n"
            "\tstring(\"DeviceName\", \"BM53\");",
            "\t/* F44_04_BATT_HEALTH_DATA_AND_TIME: time remaining, AvgTimeToFull/Empty, health condition */\n"
            "\tconst char * health_cond = ((unsigned long long)full_mah * 100ULL < (unsigned long long)design_mah * 80ULL)\n"
            "\t    ? \"Check Battery\" : \"Normal\";\n"
            "\t{\n"
            "\t\tbool fully_charged = b->external && (b->status == 4 || percent >= 100);\n"
            "\t\tbool charging = b->external && (b->status == 1);\n"
            "\t\tlong long full_u = b->full_uah > 0 ? (long long)b->full_uah : (long long)full_mah * 1000LL;\n"
            "\t\tlong long cur_u = b->charge_uah > 0 ? (long long)b->charge_uah : (full_u * (long long)percent) / 100LL;\n"
            "\t\tint time_rem = -1;\n"
            "\t\tunsigned avg_full = 65535u, avg_empty = 65535u;\n"
            "\n"
            "\t\tif (cur_u < 0) {\n"
            "\t\t\tcur_u = 0;\n"
            "\t\t} else if (cur_u > full_u) {\n"
            "\t\t\tcur_u = full_u;\n"
            "\t\t}\n"
            "\t\tif (fully_charged) {\n"
            "\t\t\ttime_rem = 0;\n"
            "\t\t\tavg_full = 0u;\n"
            "\t\t} else if (charging && b->current_ua >= 10000) {\n"
            "\t\t\tlong long rem_u = full_u - cur_u;\n"
            "\t\t\tlong long cur64 = (long long)b->current_ua;\n"
            "\t\t\tlong long mins = (rem_u > 0) ? ((rem_u * 60LL + cur64 / 2LL) / cur64) : 0LL;\n"
            "\t\t\tif (rem_u > 0 && mins < 1LL) {\n"
            "\t\t\t\tmins = 1LL;\n"
            "\t\t\t}\n"
            "\t\t\tif (mins > 14400LL) {\n"
            "\t\t\t\tmins = 14400LL;\n"
            "\t\t\t}\n"
            "\t\t\ttime_rem = (int)mins;\n"
            "\t\t\tavg_full = (unsigned)mins;\n"
            "\t\t} else if (!b->external && b->current_ua <= -10000) {\n"
            "\t\t\tlong long drain_u = -(long long)b->current_ua;\n"
            "\t\t\tlong long mins = (cur_u > 0) ? ((cur_u * 60LL + drain_u / 2LL) / drain_u) : 0LL;\n"
            "\t\t\tif (cur_u > 0 && mins < 1LL) {\n"
            "\t\t\t\tmins = 1LL;\n"
            "\t\t\t}\n"
            "\t\t\tif (mins > 14400LL) {\n"
            "\t\t\t\tmins = 14400LL;\n"
            "\t\t\t}\n"
            "\t\t\ttime_rem = (int)mins;\n"
            "\t\t\tavg_empty = (unsigned)mins;\n"
            "\t\t}\n"
            "\t\tsetTimeRemaining(time_rem);\n"
            "\t\tnumber(\"AvgTimeToFull\", avg_full);\n"
            "\t\tnumber(\"AvgTimeToEmpty\", avg_empty);\n"
            "\t\tnumber(\"InstantTimeToEmpty\", avg_empty);\n"
            "\t}\n"
            "\tnumber(\"DesignCycleCount9C\", 1000);\n"
            "\tnumber(\"PermanentFailureStatus\", 0);\n"
            "\tnumber(\"MaxErr\", 1);\n"
            "\tnumber(\"BatteryInvalidWakeSeconds\", 30);\n"
            "\tstring(kIOPMPSBatteryHealthKey, \"Good\");\n"
            "\tstring(kIOPMPSHealthConfidenceKey, \"Good\");\n"
            "\tstring(\"BatteryHealthCondition\", health_cond);\n"
            "\tstring(\"DeviceName\", \"BM53\");",
            "publish setTimeRemaining/AvgTimeToFull/AvgTimeToEmpty and BatteryHealthCondition",
        ),
        (
            "F44_04_BATT_DATA_DICT_EXTRA",
            "\tdata = OSDictionary::withCapacity(12);\n"
            "\tif (data != NULL) {\n"
            "\t\tOSString * serial = OSString::withCString(\"VAYU-BM53-0001\");\n"
            "\t\tOSDictionary * lifetime = OSDictionary::withCapacity(5);\n"
            "\t\tOSArray * qmax = OSArray::withCapacity(1);\n"
            "\t\tOSArray * wra = OSArray::withCapacity(1);\n"
            "\t\tOSNumber * qn = OSNumber::withNumber((unsigned long long)full_mah, 32);\n"
            "\t\tOSNumber * rn = OSNumber::withNumber(50ULL, 32);\n"
            "\n"
            "\t\tdict_set_u32(data, \"DesignCapacity\", design_mah);\n"
            "\t\tdict_set_u32(data, \"CycleCount\", cycles);",
            "\tdata = OSDictionary::withCapacity(16);\n"
            "\tif (data != NULL) {\n"
            "\t\tOSString * serial = OSString::withCString(\"VAYU-BM53-0001\");\n"
            "\t\tOSString * bh_cond = OSString::withCString(health_cond);\n"
            "\t\tOSDictionary * lifetime = OSDictionary::withCapacity(5);\n"
            "\t\tOSArray * qmax = OSArray::withCapacity(1);\n"
            "\t\tOSArray * wra = OSArray::withCapacity(1);\n"
            "\t\tOSNumber * qn = OSNumber::withNumber((unsigned long long)full_mah, 32);\n"
            "\t\tOSNumber * rn = OSNumber::withNumber(50ULL, 32);\n"
            "\n"
            "\t\t/* F44_04_BATT_DATA_DICT_EXTRA */\n"
            "\t\tdict_set_u32(data, \"DesignCapacity\", design_mah);\n"
            "\t\tdict_set_u32(data, \"MaxCapacity\", full_mah);\n"
            "\t\tdict_set_u32(data, \"CycleCount\", cycles);\n"
            "\t\tdict_set_u32(data, \"PermanentFailureStatus\", 0);\n"
            "\t\tif (bh_cond != NULL) {\n"
            "\t\t\tdata->setObject(\"BatteryHealthCondition\", bh_cond);\n"
            "\t\t\tbh_cond->release();\n"
            "\t\t}",
            "populate MaxCapacity, PermanentFailureStatus, BatteryHealthCondition in BatteryData",
        ),
        (
            "F44_04_BATT_TEMP_DK",
            "\tnumber(\"Temperature\", b->temperature_hundredths);\n"
            "\tif (battery_health_enabled()) {\n"
            "\t\tpublishHealth(b, percent);\n"
            "\t} else {",
            "\tif (battery_health_enabled()) {\n"
            "\t\t/* F44_04_BATT_TEMP_DK: deci-Kelvin (centiC / 10) + 2731; fallback 2981 (25.0 C) */\n"
            "\t\tlong long temp_dk = (b->temperature_hundredths >= -4000 && b->temperature_hundredths <= 10000)\n"
            "\t\t    ? ((long long)(b->temperature_hundredths / 10) + 2731LL)\n"
            "\t\t    : 2981LL;\n"
            "\t\tnumber(\"Temperature\", temp_dk);\n"
            "\t\tpublishHealth(b, percent);\n"
            "\t} else {\n"
            "\t\tnumber(\"Temperature\", b->temperature_hundredths);",
            "convert Temperature to deci-Kelvin behind vayu_battery_health=1",
        ),
    ]
    return apply_hunks(path, hunks, dry_run)


# ---------------------------------------------------------------------------
# 4. iokit/Kernel/hakios.thermal.cpp
# ---------------------------------------------------------------------------

def patch_hakios_thermal(tree: pathlib.Path, dry_run: bool) -> int:
    path = tree / "iokit" / "Kernel" / "hakios.thermal.cpp"
    orig = path.read_text(encoding="utf-8")
    assert_present(orig, "HakiosThermalReport(int hottest_tenths, unsigned level, bool valid)",
                   "HakiosThermalReport definition", path)

    hunks: List[Tuple[str, str, str, str]] = [
        (
            "F44_04_THERMAL_CONST_TYPO",
            "\tconst const OSSymbol *key;\n",
            "\tconst OSSymbol *key; /* F44_04_THERMAL_CONST_TYPO */\n",
            "fix duplicate const qualifier at hakios.thermal.cpp:55",
        ),
    ]
    return apply_hunks(path, hunks, dry_run)


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Idempotent, brace-checked F44-04 macOS 13.4 Core Kernel patcher"
    )
    ap.add_argument(
        "--tree",
        type=pathlib.Path,
        required=True,
        help="Path to mac-f12 XNU kernel tree",
    )
    ap.add_argument(
        "--check",
        action="store_true",
        help="Dry-run verification without writing",
    )
    args = ap.parse_args()

    mode = "CHECK" if args.check else "APPLY"
    c1 = patch_vayu_cpufreq(args.tree, args.check)
    c2 = patch_vayu_bt_dt(args.tree, args.check)
    c3 = patch_hakios_battery(args.tree, args.check)
    c4 = patch_hakios_thermal(args.tree, args.check)
    total = c1 + c2 + c3 + c4
    print(
        f"[F44-04 CORE KERNEL {mode}] tree={args.tree}: "
        f"vayu_cpufreq={c1}, vayu.bt.dt={c2}, hakios.battery={c3}, hakios.thermal={c4} "
        f"(total={total} hunks; brace & paren deltas verified)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
