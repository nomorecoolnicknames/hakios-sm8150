#!/usr/bin/env python3
"""
apply_f44_06_mac_audio.py — Idempotent, brace-checked F44-06 patcher for macOS 13.4 Audio.

Targets (pass via --kernel-tree and --userland-src):
  Kernel (<kernel-tree>):
    1. bsd/sys/vayu_mac13_audio_f44_logic.h  (copied from sibling logic header)
    2. bsd/sys/hakios.audio.h                (declare hakios_audio_user_write_ex)
    3. iokit/Kernel/HakiosAudio.cpp          (A2 refcounted mic gMicActiveClients/fMicWanted,
                                              A3 real taken frame return; strictly opt-in boot-args)
    4. bsd/dev/hakios.audio.c                (A3 accurate taken & stretch_lost accounting;
                                              strictly opt-in boot-args)
    5. bsd/dev/vayu_audio.c                  (A2 locked kernel mic refcount, A4 balanced L/R DVC +
                                              accurate ceiling log line, A5 opt-in amp+tlmm auto-enable)

  Userland (<userland-src>):
    6. vayu_mac13_audio_f44_logic.h          (copied from sibling logic header)
    7. HakiosAudioPlugin.c                   (A7 volume/mute elements 0, 1, 2 + stereo channel names;
                                              A8 clear stale jack_present & jack_routed on state <= 0)
    8. Optional maudio-test source if present / passed via --maudio-test (A1 speaker name match)

All kernel behavioral changes default to OFF (0) and require opt-in boot-args:
  - macos_audio_f44=1 (master switch; implies all 3 below unless individually set =0)
  - macos_audio_mic_refcount=1 (A2)
  - macos_audio_drop_acct=1 (A3)
  - macos_audio_amp_auto=1 (A4/A5, requires macos_audio_full=1; explicit vayu_audio_amp=0 /
    vayu_audio_xnu_tlmm=0 always win)
"""

from __future__ import annotations

import argparse
import os
import shutil
import sys
import tempfile
from pathlib import Path
from typing import List, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
LOGIC_HEADER_NAME = "vayu_mac13_audio_f44_logic.h"
LOGIC_HEADER_SRC = SCRIPT_DIR / LOGIC_HEADER_NAME


class PatchError(RuntimeError):
    pass


def check_c_braces(text: str, filename: str) -> None:
    """Verify balanced {}, (), [] ignoring C/C++ strings, char literals, and comments."""
    stack: List[Tuple[str, int]] = []
    pairs = {"}": "{", ")": "(", "]": "["}
    i = 0
    n = len(text)
    line = 1
    while i < n:
        ch = text[i]
        if ch == "\n":
            line += 1
            i += 1
            continue
        # Line comment
        if ch == "/" and i + 1 < n and text[i + 1] == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue
        # Block comment
        if ch == "/" and i + 1 < n and text[i + 1] == "*":
            start_line = line
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    line += 1
                i += 1
            if i + 1 >= n:
                raise PatchError(f"{filename}:{start_line}: unterminated block comment")
            i += 2
            continue
        # String or char literal
        if ch in ('"', "'"):
            quote = ch
            start_line = line
            i += 1
            while i < n and text[i] != quote:
                if text[i] == "\\":
                    i += 2
                    continue
                if text[i] == "\n":
                    line += 1
                i += 1
            if i >= n:
                raise PatchError(f"{filename}:{start_line}: unterminated {quote} literal")
            i += 1
            continue
        if ch in ("{", "(", "["):
            stack.append((ch, line))
        elif ch in pairs:
            if not stack or stack[-1][0] != pairs[ch]:
                top = stack[-1] if stack else ("<empty>", 0)
                raise PatchError(
                    f"{filename}:{line}: unmatched '{ch}' (stack top {top[0]} from line {top[1]})"
                )
            stack.pop()
        i += 1
    if stack:
        top = stack[-1]
        raise PatchError(f"{filename}:{top[1]}: unclosed '{top[0]}' at EOF")


def apply_hunk(text: str, anchor: str, replacement: str, marker: str, label: str) -> Tuple[str, bool]:
    """Idempotently replace anchor with replacement; returns (new_text, changed)."""
    if marker in text:
        return text, False
    count = text.count(anchor)
    if count != 1:
        raise PatchError(f"[{label}] expected anchor count == 1, got {count}")
    return text.replace(anchor, replacement, 1), True


def deploy_header(dest: Path, dry_run: bool) -> bool:
    if not LOGIC_HEADER_SRC.is_file():
        raise PatchError(f"Missing logic header: {LOGIC_HEADER_SRC}")
    src_bytes = LOGIC_HEADER_SRC.read_bytes()
    if dest.is_file() and dest.read_bytes() == src_bytes:
        return False
    if not dry_run:
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(src_bytes)
    return True


def patch_hakios_audio_h(path: Path, dry_run: bool) -> bool:
    text = path.read_text(encoding="utf-8")
    anchor = "int hakios_audio_user_write(const int16_t *frames, uint32_t count);"
    replacement = (
        "int hakios_audio_user_write(const int16_t *frames, uint32_t count);\n"
        "int hakios_audio_user_write_ex(const int16_t *frames, uint32_t count, uint32_t *taken_out);"
    )
    new_text, changed = apply_hunk(
        text, anchor, replacement, "hakios_audio_user_write_ex(", "bsd/sys/hakios.audio.h"
    )
    check_c_braces(new_text, str(path))
    if changed and not dry_run:
        path.write_text(new_text, encoding="utf-8")
    return changed


def patch_hakios_audio_cpp(path: Path, dry_run: bool) -> bool:
    text = path.read_text(encoding="utf-8")
    any_changed = False

    # Hunk 1: includes (<IOKit/IOLocks.h> + vayu_mac13_audio_f44_logic.h)
    anchor1 = (
        "#include <IOKit/IOLib.h>\n"
        "#include <IOKit/IOKitKeys.h>\n"
        "#include <IOKit/IOService.h>\n"
        "#include <IOKit/IOUserClient.h>\n"
        "#include <IOKit/IOMemoryDescriptor.h>\n"
        "#include <libkern/libkern.h>\n"
        "#include <pexpert/pexpert.h>\n"
        "\n"
        'extern "C" {\n'
        '#include "../../bsd/sys/hakios.audio.uc.h"\n'
        '#include "../../bsd/sys/hakios.audio.h"\n'
        '#include "../../bsd/sys/vayu_audio.h"\n'
        "}"
    )
    repl1 = (
        "#include <IOKit/IOLib.h>\n"
        "#include <IOKit/IOLocks.h>\n"
        "#include <IOKit/IOKitKeys.h>\n"
        "#include <IOKit/IOService.h>\n"
        "#include <IOKit/IOUserClient.h>\n"
        "#include <IOKit/IOMemoryDescriptor.h>\n"
        "#include <libkern/libkern.h>\n"
        "#include <pexpert/pexpert.h>\n"
        "\n"
        'extern "C" {\n'
        '#include "../../bsd/sys/hakios.audio.uc.h"\n'
        '#include "../../bsd/sys/hakios.audio.h"\n'
        '#include "../../bsd/sys/vayu_audio.h"\n'
        '#include "../../bsd/sys/vayu_mac13_audio_f44_logic.h"\n'
        "}\n"
        "\n"
        "/* F44-06: strictly opt-in behind macos_audio_f44=1 (or individual switches, default 0). */\n"
        "static bool gF44MicRefcount = false;\n"
        "static bool gF44DropAcct = false;\n"
        "static IOLock *gMicRefLock = NULL;\n"
        "static uint32_t gMicActiveClients = 0;\n"
        "static struct vayu_mac13_mic_refcount gMicRefState = { 0 };\n"
        "\n"
        "static void\n"
        "hakios_audio_f44_init_flags(void)\n"
        "{\n"
        "\tstruct vayu_mac13_f44_flags_in in;\n"
        "\tstruct vayu_mac13_f44_flags out;\n"
        "\n"
        "\tmemset(&in, 0, sizeof(in));\n"
        '\tin.f44_master_explicit = PE_parse_boot_argn("macos_audio_f44", &in.f44_master_arg, sizeof(in.f44_master_arg));\n'
        '\tin.mic_refcount_explicit = PE_parse_boot_argn("macos_audio_mic_refcount", &in.mic_refcount_arg, sizeof(in.mic_refcount_arg));\n'
        '\tin.drop_acct_explicit = PE_parse_boot_argn("macos_audio_drop_acct", &in.drop_acct_arg, sizeof(in.drop_acct_arg));\n'
        "\tout = vayu_mac13_resolve_f44_flags(&in);\n"
        "\tgF44MicRefcount = out.mic_refcount;\n"
        "\tgF44DropAcct = out.drop_acct;\n"
        "\tif (gMicRefLock == NULL) {\n"
        "\t\tgMicRefLock = IOLockAlloc();\n"
        "\t}\n"
        "}"
    )
    text, ch = apply_hunk(text, anchor1, repl1, "gMicActiveClients", "HakiosAudio.cpp:includes")
    any_changed |= ch

    # Hunk 2: HakiosAudioUserClient class declaration (fMicWanted + initWithTask)
    anchor2 = (
        "class HakiosAudioUserClient : public IOUserClient {\n"
        "\tOSDeclareDefaultStructors(HakiosAudioUserClient);\n"
        "public:\n"
        "\tvirtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;\n"
        "\tvirtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,\n"
        "\t    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) APPLE_KEXT_OVERRIDE;\n"
        "};"
    )
    repl2 = (
        "class HakiosAudioUserClient : public IOUserClient {\n"
        "\tOSDeclareDefaultStructors(HakiosAudioUserClient);\n"
        "private:\n"
        "\tbool fMicWanted;\n"
        "\tstruct vayu_mac13_mic_client fMicClient;\n"
        "public:\n"
        "\tvirtual bool initWithTask(task_t owningTask, void *securityID, UInt32 type,\n"
        "\t    OSDictionary *properties) APPLE_KEXT_OVERRIDE;\n"
        "\tvirtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;\n"
        "\tvirtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,\n"
        "\t    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) APPLE_KEXT_OVERRIDE;\n"
        "};"
    )
    text, ch = apply_hunk(text, anchor2, repl2, "bool fMicWanted;", "HakiosAudio.cpp:class")
    any_changed |= ch

    # Hunk 3: HakiosAudioDevice::start + initWithTask + refcounted clientClose
    anchor3 = (
        "bool\n"
        "HakiosAudioDevice::start(IOService *provider)\n"
        "{\n"
        "\tif (!IOService::start(provider)) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tsetProperty(kIOUserClientClassKey, HAKIOS_AUDIO_USERCLIENT);\n"
        "\tsetName(HAKIOS_AUDIO_SERVICE);\n"
        "\tregisterService();\n"
        '\tIOLog("hakios-audio: " HAKIOS_AUDIO_SERVICE " registered (macos_audio_full=1), ABI %u, %u Hz, %u channels\\n",\n'
        "\t    HAKIOS_AUDIO_ABI, HAKIOS_AUDIO_RATE, HAKIOS_AUDIO_CHANNELS);\n"
        "\treturn true;\n"
        "}\n"
        "\n"
        "IOReturn\n"
        "HakiosAudioUserClient::clientClose(void)\n"
        "{\n"
        "\t/* The capture's path goes down with the last reader, as /dev/hakios-mic's close takes it down. */\n"
        "\tvayu_audio_mic_want(false);\n"
        "\tif (!isInactive()) {\n"
        "\t\tterminate();\n"
        "\t}\n"
        "\treturn kIOReturnSuccess;\n"
        "}"
    )
    repl3 = (
        "bool\n"
        "HakiosAudioDevice::start(IOService *provider)\n"
        "{\n"
        "\tif (!IOService::start(provider)) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\thakios_audio_f44_init_flags();\n"
        "\tsetProperty(kIOUserClientClassKey, HAKIOS_AUDIO_USERCLIENT);\n"
        "\tsetName(HAKIOS_AUDIO_SERVICE);\n"
        "\tregisterService();\n"
        '\tIOLog("hakios-audio: " HAKIOS_AUDIO_SERVICE " registered (macos_audio_full=1, f44_mic_refcount=%u, f44_drop_acct=%u), ABI %u, %u Hz, %u channels\\n",\n'
        "\t    gF44MicRefcount ? 1u : 0u, gF44DropAcct ? 1u : 0u, HAKIOS_AUDIO_ABI, HAKIOS_AUDIO_RATE, HAKIOS_AUDIO_CHANNELS);\n"
        "\treturn true;\n"
        "}\n"
        "\n"
        "bool\n"
        "HakiosAudioUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type,\n"
        "    OSDictionary *properties)\n"
        "{\n"
        "\tif (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tfMicWanted = false;\n"
        "\tfMicClient.mic_wanted = false;\n"
        "\treturn true;\n"
        "}\n"
        "\n"
        "IOReturn\n"
        "HakiosAudioUserClient::clientClose(void)\n"
        "{\n"
        "\t/* F44-06 A2: only stop capture when this client actually held a mic request AND gMicActiveClients hits 0. */\n"
        "\tif (gF44MicRefcount) {\n"
        "\t\tenum vayu_mac13_mic_action action = VAYU_MAC13_MIC_NOOP;\n"
        "\t\tuint32_t remaining = 0;\n"
        "\n"
        "\t\tif (gMicRefLock != NULL) {\n"
        "\t\t\tIOLockLock(gMicRefLock);\n"
        "\t\t}\n"
        "\t\tif (fMicWanted) {\n"
        "\t\t\taction = vayu_mac13_mic_client_close(&gMicRefState, &fMicClient);\n"
        "\t\t\tgMicActiveClients = gMicRefState.active_clients;\n"
        "\t\t\tfMicWanted = fMicClient.mic_wanted;\n"
        "\t\t}\n"
        "\t\tremaining = gMicActiveClients;\n"
        "\t\tif (gMicRefLock != NULL) {\n"
        "\t\t\tIOLockUnlock(gMicRefLock);\n"
        "\t\t}\n"
        "\t\tif (action == VAYU_MAC13_MIC_STOP && remaining == 0) {\n"
        "\t\t\tvayu_audio_mic_want(false);\n"
        "\t\t}\n"
        "\t} else {\n"
        "\t\t/* Legacy default (macos_audio_f44=0). */\n"
        "\t\tvayu_audio_mic_want(false);\n"
        "\t}\n"
        "\tif (!isInactive()) {\n"
        "\t\tterminate();\n"
        "\t}\n"
        "\treturn kIOReturnSuccess;\n"
        "}"
    )
    text, ch = apply_hunk(text, anchor3, repl3, "vayu_mac13_mic_client_close(", "HakiosAudio.cpp:clientClose")
    any_changed |= ch

    # Hunk 4: hakios_audio_uc_write real taken accounting (A3)
    anchor4 = (
        "\tif (hakios_audio_user_write(frames, (uint32_t)(bytes / HAKIOS_AUDIO_FRAME)) != 0) {\n"
        "\t\treturn kIOReturnNotReady;\n"
        "\t}\n"
        "\targuments->scalarOutput[0] = bytes / HAKIOS_AUDIO_FRAME;\n"
        "\treturn kIOReturnSuccess;"
    )
    repl4 = (
        "\tuint32_t requested = (uint32_t)(bytes / HAKIOS_AUDIO_FRAME);\n"
        "\tuint32_t taken = requested;\n"
        "\n"
        "\tif (gF44DropAcct) {\n"
        "\t\tif (hakios_audio_user_write_ex(frames, requested, &taken) != 0) {\n"
        "\t\t\treturn kIOReturnNotReady;\n"
        "\t\t}\n"
        "\t\targuments->scalarOutput[0] = taken;\n"
        "\t\treturn kIOReturnSuccess;\n"
        "\t}\n"
        "\tif (hakios_audio_user_write(frames, requested) != 0) {\n"
        "\t\treturn kIOReturnNotReady;\n"
        "\t}\n"
        "\targuments->scalarOutput[0] = requested;\n"
        "\treturn kIOReturnSuccess;"
    )
    text, ch = apply_hunk(text, anchor4, repl4, "hakios_audio_user_write_ex(frames", "HakiosAudio.cpp:uc_write")
    any_changed |= ch

    # Hunk 5: HAKIOS_AUDIO_UC_MIC_OPEN refcounted ownership (A2)
    anchor5 = (
        "\tcase HAKIOS_AUDIO_UC_MIC_OPEN:\n"
        "\t\tif (arguments->scalarInputCount != 1 || arguments->scalarOutputCount != 0 ||\n"
        "\t\t    arguments->structureInputSize != 0 || arguments->structureInputDescriptor != NULL ||\n"
        "\t\t    arguments->structureOutputSize != 0 || arguments->structureOutputDescriptor != NULL ||\n"
        "\t\t    arguments->scalarInput[0] > 1) {\n"
        "\t\t\treturn kIOReturnBadArgument;\n"
        "\t\t}\n"
        "\t\tvayu_audio_mic_want(arguments->scalarInput[0] != 0);\n"
        "\t\treturn kIOReturnSuccess;"
    )
    repl5 = (
        "\tcase HAKIOS_AUDIO_UC_MIC_OPEN:\n"
        "\t\tif (arguments->scalarInputCount != 1 || arguments->scalarOutputCount != 0 ||\n"
        "\t\t    arguments->structureInputSize != 0 || arguments->structureInputDescriptor != NULL ||\n"
        "\t\t    arguments->structureOutputSize != 0 || arguments->structureOutputDescriptor != NULL ||\n"
        "\t\t    arguments->scalarInput[0] > 1) {\n"
        "\t\t\treturn kIOReturnBadArgument;\n"
        "\t\t}\n"
        "\t\tif (gF44MicRefcount) {\n"
        "\t\t\tbool want = arguments->scalarInput[0] != 0;\n"
        "\t\t\tenum vayu_mac13_mic_action action = VAYU_MAC13_MIC_NOOP;\n"
        "\t\t\tuint32_t remaining = 0;\n"
        "\n"
        "\t\t\tif (gMicRefLock != NULL) {\n"
        "\t\t\t\tIOLockLock(gMicRefLock);\n"
        "\t\t\t}\n"
        "\t\t\taction = vayu_mac13_mic_client_set(&gMicRefState, &fMicClient, want);\n"
        "\t\t\tgMicActiveClients = gMicRefState.active_clients;\n"
        "\t\t\tfMicWanted = fMicClient.mic_wanted;\n"
        "\t\t\tremaining = gMicActiveClients;\n"
        "\t\t\tif (gMicRefLock != NULL) {\n"
        "\t\t\t\tIOLockUnlock(gMicRefLock);\n"
        "\t\t\t}\n"
        "\t\t\tif (action == VAYU_MAC13_MIC_START) {\n"
        "\t\t\t\tvayu_audio_mic_want(true);\n"
        "\t\t\t} else if (action == VAYU_MAC13_MIC_STOP && remaining == 0) {\n"
        "\t\t\t\tvayu_audio_mic_want(false);\n"
        "\t\t\t}\n"
        "\t\t} else {\n"
        "\t\t\tvayu_audio_mic_want(arguments->scalarInput[0] != 0);\n"
        "\t\t}\n"
        "\t\treturn kIOReturnSuccess;"
    )
    text, ch = apply_hunk(text, anchor5, repl5, "vayu_mac13_mic_client_set(", "HakiosAudio.cpp:mic_open")
    any_changed |= ch

    check_c_braces(text, str(path))
    if any_changed and not dry_run:
        path.write_text(text, encoding="utf-8")
    return any_changed


def patch_hakios_audio_c(path: Path, dry_run: bool) -> bool:
    text = path.read_text(encoding="utf-8")
    any_changed = False

    # Hunk 1: include logic header
    anchor1 = "#include <sys/hakios.audio.h>\n"
    repl1 = (
        "#include <sys/hakios.audio.h>\n"
        "#include <sys/vayu_mac13_audio_f44_logic.h>\n"
    )
    text, ch = apply_hunk(
        text, anchor1, repl1, "vayu_mac13_audio_f44_logic.h", "hakios.audio.c:include"
    )
    any_changed |= ch

    # Hunk 2: static f44_drop_acct flag (default false)
    anchor2 = "static bool audio_initialized;\n"
    repl2 = (
        "static bool audio_initialized;\n"
        "static bool f44_drop_acct; /* opt-in: macos_audio_f44=1 or macos_audio_drop_acct=1 */\n"
    )
    text, ch = apply_hunk(text, anchor2, repl2, "f44_drop_acct", "hakios.audio.c:flag")
    any_changed |= ch

    # Hunk 3: audio_play returns real taken frames and accounts accurately for stretch_lost (A3)
    anchor3 = (
        "static void\n"
        "audio_play(const int16_t *frames, uint32_t count)\n"
        "{\n"
        "\tuint32_t loudest = 0, taken = 0;\n"
        "\tuint64_t deadline;\n"
        "\n"
        "\tfor (uint32_t i = 0; i < count * HAKIOS_AUDIO_CHANNELS; i++) {\n"
        "\t\tuint32_t level = frames[i] < 0 ? -(int32_t)frames[i] : frames[i];\n"
        "\n"
        "\t\tif (level > loudest) {\n"
        "\t\t\tloudest = level;\n"
        "\t\t}\n"
        "\t}\n"
        "\tlck_mtx_lock(&audio_lock);\n"
        "\tif (!rec_fed && !rec_mic) {\n"
        "\t\taudio_record(frames, count);\n"
        "\t}\n"
        "\tif (audio_sink != NULL) {\n"
        "\t\ttaken = audio_sink(frames, count);\n"
        "\t\tstretch_lost += count - taken;\n"
        "\t}\n"
        "\tstretch_last = mach_absolute_time();\n"
        "\tif (stretch_frames == 0) {\n"
        "\t\tstretch_first = stretch_last;\n"
        "\t}\n"
        "\tstretch_frames += count;\n"
        "\tstretch_latest = count;\n"
        "\tif (loudest > SILENCE) {\n"
        "\t\tstretch_sound += count;\n"
        "\t}\n"
        "\tif (loudest > stretch_peak) {\n"
        "\t\tstretch_peak = loudest;\n"
        "\t}\n"
        "\tif (!report_armed && report_call != NULL) {\n"
        "\t\treport_armed = true;\n"
        "\t\tclock_interval_to_deadline(2 * QUIET_MS, NSEC_PER_MSEC, &deadline);\n"
        "\t\tthread_call_enter_delayed(report_call, deadline);\n"
        "\t}\n"
        "\tlck_mtx_unlock(&audio_lock);\n"
        "}"
    )
    repl3 = (
        "static uint32_t\n"
        "audio_play(const int16_t *frames, uint32_t count)\n"
        "{\n"
        "\tuint32_t loudest = 0, taken = count;\n"
        "\tuint64_t deadline;\n"
        "\n"
        "\tfor (uint32_t i = 0; i < count * HAKIOS_AUDIO_CHANNELS; i++) {\n"
        "\t\tuint32_t level = frames[i] < 0 ? -(int32_t)frames[i] : frames[i];\n"
        "\n"
        "\t\tif (level > loudest) {\n"
        "\t\t\tloudest = level;\n"
        "\t\t}\n"
        "\t}\n"
        "\tlck_mtx_lock(&audio_lock);\n"
        "\tif (!rec_fed && !rec_mic) {\n"
        "\t\taudio_record(frames, count);\n"
        "\t}\n"
        "\tif (audio_sink != NULL) {\n"
        "\t\tstruct vayu_mac13_write_accounting acct =\n"
        "\t\t    vayu_mac13_audio_account_write(count, true, false, audio_sink(frames, count));\n"
        "\n"
        "\t\ttaken = acct.taken;\n"
        "\t\tstretch_lost += acct.lost;\n"
        "\t} else if (f44_drop_acct) {\n"
        "\t\tbool has_rec = rec_base != NULL && !rec_fed && !rec_mic && rec_frames < rec_frames_max;\n"
        "\t\tstruct vayu_mac13_write_accounting acct =\n"
        "\t\t    vayu_mac13_audio_account_write(count, false, has_rec, 0);\n"
        "\n"
        "\t\ttaken = acct.taken;\n"
        "\t\tstretch_lost += acct.lost;\n"
        "\t}\n"
        "\tstretch_last = mach_absolute_time();\n"
        "\tif (stretch_frames == 0) {\n"
        "\t\tstretch_first = stretch_last;\n"
        "\t}\n"
        "\tstretch_frames += count;\n"
        "\tstretch_latest = count;\n"
        "\tif (loudest > SILENCE) {\n"
        "\t\tstretch_sound += count;\n"
        "\t}\n"
        "\tif (loudest > stretch_peak) {\n"
        "\t\tstretch_peak = loudest;\n"
        "\t}\n"
        "\tif (!report_armed && report_call != NULL) {\n"
        "\t\treport_armed = true;\n"
        "\t\tclock_interval_to_deadline(2 * QUIET_MS, NSEC_PER_MSEC, &deadline);\n"
        "\t\tthread_call_enter_delayed(report_call, deadline);\n"
        "\t}\n"
        "\tlck_mtx_unlock(&audio_lock);\n"
        "\treturn taken;\n"
        "}"
    )
    text, ch = apply_hunk(
        text, anchor3, repl3, "vayu_mac13_audio_account_write(", "hakios.audio.c:audio_play"
    )
    any_changed |= ch

    # Hunk 4: parse opt-in f44_drop_acct boot-arg in hakios_audio_init()
    anchor4 = (
        "\taudio_initialized = true;\n"
        '\tPE_parse_boot_argn("macos_vol_sync", &vol_sync, sizeof(vol_sync));'
    )
    repl4 = (
        "\taudio_initialized = true;\n"
        "\t{\n"
        "\t\tstruct vayu_mac13_f44_flags_in f44_in = { 0 };\n"
        "\t\tstruct vayu_mac13_f44_flags f44_out;\n"
        "\n"
        '\t\tf44_in.f44_master_explicit = PE_parse_boot_argn("macos_audio_f44", &f44_in.f44_master_arg, sizeof(f44_in.f44_master_arg));\n'
        '\t\tf44_in.drop_acct_explicit = PE_parse_boot_argn("macos_audio_drop_acct", &f44_in.drop_acct_arg, sizeof(f44_in.drop_acct_arg));\n'
        "\t\tf44_out = vayu_mac13_resolve_f44_flags(&f44_in);\n"
        "\t\tf44_drop_acct = f44_out.drop_acct;\n"
        "\t}\n"
        '\tPE_parse_boot_argn("macos_vol_sync", &vol_sync, sizeof(vol_sync));'
    )
    text, ch = apply_hunk(
        text, anchor4, repl4, "f44_drop_acct = f44_out.drop_acct;", "hakios.audio.c:init"
    )
    any_changed |= ch

    # Hunk 5: hakios_audio_user_write_ex + hakios_audio_user_write wrapper
    anchor5 = (
        "int\n"
        "hakios_audio_user_write(const int16_t *frames, uint32_t count)\n"
        "{\n"
        "\tif (!audio_initialized) return ENXIO;\n"
        "\tif (!frames || count == 0 || count > 256) return EINVAL;\n"
        "\taudio_play(frames, count);\n"
        "\treturn 0;\n"
        "}"
    )
    repl5 = (
        "int\n"
        "hakios_audio_user_write_ex(const int16_t *frames, uint32_t count, uint32_t *taken_out)\n"
        "{\n"
        "\tuint32_t taken;\n"
        "\n"
        "\tif (!audio_initialized) return ENXIO;\n"
        "\tif (!frames || count == 0 || count > 256) return EINVAL;\n"
        "\ttaken = audio_play(frames, count);\n"
        "\tif (taken_out != NULL) {\n"
        "\t\t*taken_out = taken;\n"
        "\t}\n"
        "\treturn 0;\n"
        "}\n"
        "\n"
        "int\n"
        "hakios_audio_user_write(const int16_t *frames, uint32_t count)\n"
        "{\n"
        "\treturn hakios_audio_user_write_ex(frames, count, NULL);\n"
        "}"
    )
    text, ch = apply_hunk(
        text, anchor5, repl5, "hakios_audio_user_write_ex(", "hakios.audio.c:user_write"
    )
    any_changed |= ch

    check_c_braces(text, str(path))
    if any_changed and not dry_run:
        path.write_text(text, encoding="utf-8")
    return any_changed


def patch_vayu_audio_c(path: Path, dry_run: bool) -> bool:
    text = path.read_text(encoding="utf-8")
    any_changed = False

    # Hunk 1: include logic header + F44 static state
    anchor1 = (
        '#include "vayu_voice.h"                 /* the voice services\' packets (MVM/CVS/CVP); host-tested */\n'
        "\n"
        "extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);\n"
        "extern kern_return_t thread_terminate(thread_t thread);\n"
        "extern uint64_t kvtophys(vm_offset_t va);\n"
        "extern void loader_log_putc(char c);\n"
        "\n"
        "static uint32_t level, want_i2c, xnu_tlmm;"
    )
    repl1 = (
        '#include "vayu_voice.h"                 /* the voice services\' packets (MVM/CVS/CVP); host-tested */\n'
        "#include <sys/vayu_mac13_audio_f44_logic.h>\n"
        "\n"
        "extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);\n"
        "extern kern_return_t thread_terminate(thread_t thread);\n"
        "extern uint64_t kvtophys(vm_offset_t va);\n"
        "extern void loader_log_putc(char c);\n"
        "\n"
        "static uint32_t level, want_i2c, xnu_tlmm, amp_enabled;\n"
        "static bool f44_mic_refcount, f44_amp_auto;"
    )
    text, ch = apply_hunk(
        text, anchor1, repl1, "vayu_mac13_audio_f44_logic.h", "vayu_audio.c:include_globals"
    )
    any_changed |= ch

    # Hunk 2: mic_wants_lock + ios_mic_clients refcount next to ios_wants
    anchor2 = "static volatile uint32_t ios_wants;             /* /dev/hakios-mic is open */"
    repl2 = (
        "static volatile uint32_t ios_wants;             /* /dev/hakios-mic is open */\n"
        "static LCK_MTX_DECLARE(mic_wants_lock, &vayu_audio_lock_group);\n"
        "static uint32_t ios_mic_clients;                /* F44-06 A2: shared refcount for mic users */"
    )
    text, ch = apply_hunk(
        text, anchor2, repl2, "ios_mic_clients", "vayu_audio.c:mic_wants_lock"
    )
    any_changed |= ch

    # Hunk 3: locked refcount in vayu_audio_mic_want / ios_mic_open / ios_mic_close (A2)
    anchor3 = (
        "void\n"
        "vayu_audio_mic_want(bool on)\n"
        "{\n"
        "\tif (!macos_full) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tif (on && !ios_wants) {\n"
        "\t\t/* No stale samples from a recording before: the reader starts where the DSP last stopped. */\n"
        "\t\t__atomic_store_n(&ios_ring_read, __atomic_load_n(&ios_ring_written, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);\n"
        "\t\tios_ring_primed = false;\n"
        "\t}\n"
        "\tios_wants = on ? 1 : 0;\n"
        "}\n"
        "\n"
        "static int\n"
        "ios_mic_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)\n"
        "{\n"
        "\t/* No stale samples from the recording before: the reader starts where the DSP last stopped. */\n"
        "\t__atomic_store_n(&ios_ring_read, __atomic_load_n(&ios_ring_written, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);\n"
        "\tios_ring_primed = false;\n"
        "\tios_wants = 1;\n"
        "\treturn 0;\n"
        "}\n"
        "\n"
        "/* (on the last close) */\n"
        "static int\n"
        "ios_mic_close(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)\n"
        "{\n"
        "\tios_wants = 0;\n"
        "\treturn 0;\n"
        "}"
    )
    repl3 = (
        "void\n"
        "vayu_audio_mic_want(bool on)\n"
        "{\n"
        "\tif (!macos_full) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tif (f44_mic_refcount) {\n"
        "\t\tlck_mtx_lock(&mic_wants_lock);\n"
        "\t\tif (vayu_mac13_mic_kernel_refcount_step(&ios_mic_clients, on)) {\n"
        "\t\t\tif (on) {\n"
        "\t\t\t\t__atomic_store_n(&ios_ring_read, __atomic_load_n(&ios_ring_written, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);\n"
        "\t\t\t\tios_ring_primed = false;\n"
        "\t\t\t\t__atomic_store_n(&ios_wants, 1u, __ATOMIC_RELEASE);\n"
        "\t\t\t} else {\n"
        "\t\t\t\t__atomic_store_n(&ios_wants, 0u, __ATOMIC_RELEASE);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tlck_mtx_unlock(&mic_wants_lock);\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tif (on && !ios_wants) {\n"
        "\t\t/* No stale samples from a recording before: the reader starts where the DSP last stopped. */\n"
        "\t\t__atomic_store_n(&ios_ring_read, __atomic_load_n(&ios_ring_written, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);\n"
        "\t\tios_ring_primed = false;\n"
        "\t}\n"
        "\tios_wants = on ? 1 : 0;\n"
        "}\n"
        "\n"
        "static int\n"
        "ios_mic_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)\n"
        "{\n"
        "\tif (f44_mic_refcount) {\n"
        "\t\tlck_mtx_lock(&mic_wants_lock);\n"
        "\t\tif (vayu_mac13_mic_kernel_refcount_step(&ios_mic_clients, true)) {\n"
        "\t\t\t__atomic_store_n(&ios_ring_read, __atomic_load_n(&ios_ring_written, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);\n"
        "\t\t\tios_ring_primed = false;\n"
        "\t\t\t__atomic_store_n(&ios_wants, 1u, __ATOMIC_RELEASE);\n"
        "\t\t}\n"
        "\t\tlck_mtx_unlock(&mic_wants_lock);\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\t/* No stale samples from the recording before: the reader starts where the DSP last stopped. */\n"
        "\t__atomic_store_n(&ios_ring_read, __atomic_load_n(&ios_ring_written, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);\n"
        "\tios_ring_primed = false;\n"
        "\tios_wants = 1;\n"
        "\treturn 0;\n"
        "}\n"
        "\n"
        "/* (on the last close) */\n"
        "static int\n"
        "ios_mic_close(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)\n"
        "{\n"
        "\tif (f44_mic_refcount) {\n"
        "\t\tlck_mtx_lock(&mic_wants_lock);\n"
        "\t\tif (vayu_mac13_mic_kernel_refcount_step(&ios_mic_clients, false)) {\n"
        "\t\t\t__atomic_store_n(&ios_wants, 0u, __ATOMIC_RELEASE);\n"
        "\t\t}\n"
        "\t\tlck_mtx_unlock(&mic_wants_lock);\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tios_wants = 0;\n"
        "\treturn 0;\n"
        "}"
    )
    text, ch = apply_hunk(
        text, anchor3, repl3, "vayu_mac13_mic_kernel_refcount_step(", "vayu_audio.c:mic_want"
    )
    any_changed |= ch

    # Hunk 4: step_sound() uses resolved amp_enabled default (A5)
    anchor4 = "\t\t\t\tuint32_t gain = speaker_gain, amp = 0, release = 11, guard_gain, quiet_ms = 3000, fade = 1;"
    repl4 = "\t\t\t\tuint32_t gain = speaker_gain, amp = amp_enabled, release = 11, guard_gain, quiet_ms = 3000, fade = 1;"
    text, ch = apply_hunk(
        text, anchor4, repl4, "amp = amp_enabled,", "vayu_audio.c:step_sound_amp"
    )
    any_changed |= ch

    # Hunk 5: vayu_audio_init() opt-in F44 amp auto-enable + balanced L/R + accurate log line (A4/A5)
    anchor5 = (
        '\tPE_parse_boot_argn("vayu_audio_i2c", &want_i2c, sizeof(want_i2c));\n'
        '\tPE_parse_boot_argn("vayu_audio_xnu_tlmm", &xnu_tlmm, sizeof(xnu_tlmm));\n'
        "\t/*\n"
        "\t * macos_audio_full=1: the plug-in's volume is the level, so the path starts at the vendor's 0 dB (tas256x.c:262,\n"
        "\t * the table's last row) instead of -6 dB, and the earpiece comes up with it (one stereo pair: the bottom\n"
        "\t * speaker the right channel, the earpiece the left). The guard's gain is left where vayu_sound_gain puts it:\n"
        "\t * its power and peak limits are what hold the path to the speakers' level, so it is loud and not overdriven,\n"
        "\t * and a boost that were dropped would only make the top of the plug-in's scale quieter than Android's. Every\n"
        "\t * argument that is given wins as it always did, and vayu_audio_amp=1 with vayu_audio_xnu_tlmm=1 are still what\n"
        "\t * makes the amplifiers be spoken to at all.\n"
        "\t */\n"
        "\tif (macos_full) {\n"
        "\t\tdvc_index = DVC_TOP;\n"
        "\t\tdvc_most = DVC_TOP;\n"
        "\t\tear = 1;\n"
        "\t}\n"
        '\tPE_parse_boot_argn("vayu_audio_dvc", &dvc_index, sizeof(dvc_index));\n'
        '\tPE_parse_boot_argn("vayu_jack_gain", &jack_gain, sizeof(jack_gain));\n'
        "\tjack_gain = jack_gain > JACK_GAIN_MAX ? JACK_GAIN_MAX : jack_gain;\n"
        '\tPE_parse_boot_argn("vayu_sound_gain", &speaker_gain, sizeof(speaker_gain));\n'
        "\tspeaker_gain = speaker_gain > HAKIOS_GUARD_MAX_GAIN ? HAKIOS_GUARD_MAX_GAIN : speaker_gain;\n"
        '\tPE_parse_boot_argn("vayu_amp_vendor", &amp_vendor, sizeof(amp_vendor));\n'
        '\tPE_parse_boot_argn("vayu_amp_boost", &amp_boost, sizeof(amp_boost));\n'
        '\tPE_parse_boot_argn("vayu_amp_limiter", &amp_limiter, sizeof(amp_limiter));\n'
        '\tPE_parse_boot_argn("vayu_audio_dvc_max", &dvc_most, sizeof(dvc_most));\n'
        '\tPE_parse_boot_argn("vayu_audio_ear", &ear, sizeof(ear));\n'
        '\tif (PE_parse_boot_argn("vayu_audio_ear_dvc", &ear_dvc_arg, sizeof(ear_dvc_arg))) {\n'
        "\t\tear_dvc_index = ear_dvc_arg;\n"
        "\t} else if (macos_full) {\n"
        "\t\t/*\n"
        "\t\t * The earpiece follows the bottom speaker's level (a stereo pair: one volume, two amplifiers), as Android's\n"
        "\t\t * two ASI switches share the vendor's 0 dB default; EAR_DVC_TOP (-6 dB) is still its own ceiling, since\n"
        "\t\t * receiver mode at 16 dBV is not the speaker mode the bottom chip runs in.\n"
        "\t\t */\n"
        "\t\tear_dvc_index = dvc_index > EAR_DVC_TOP ? EAR_DVC_TOP : dvc_index;\n"
        "\t}\n"
        '\tPE_parse_boot_argn("vayu_sound_diag", &diag, sizeof(diag));\n'
        "\tamp_ear_enabled = ear != 0;\n"
        "\tear_dvc_index = ear_dvc_index > EAR_DVC_TOP ? EAR_DVC_TOP : ear_dvc_index;\n"
        "\tdvc_most = dvc_most > DVC_TOP ? DVC_TOP : dvc_most;\n"
        '\tif (PE_parse_boot_argn("vayu_sound_keep", &sound_keep, sizeof(sound_keep)) && sound_keep != 0) {\n'
        "\t\tsound_keep = 1;\n"
        '\t\tPE_parse_boot_argn("vayu_sound_idle_ms", &sound_idle_ms, sizeof(sound_idle_ms));\n'
        "\t\tsound_idle_ms = sound_idle_ms < 1000 ? 1000 : sound_idle_ms > 600000 ? 600000 : sound_idle_ms;\n"
        "\t\tif (dvc_most > DVC_DEFAULT && !macos_full) {\n"
        '\t\t\tsay("vayu-audio: keep: vayu_audio_dvc_max=%u is held to %u (-6 dB) with vayu_sound_keep=1\\n", dvc_most,\n'
        "\t\t\t    DVC_DEFAULT);\n"
        "\t\t\tdvc_most = DVC_DEFAULT;\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (dvc_index > dvc_most) {\n"
        "\t\tdvc_index = dvc_most;                   /* -6 dB at the most, unless vayu_audio_dvc_max says more */\n"
        "\t}"
    )
    repl5 = (
        '\tPE_parse_boot_argn("vayu_audio_i2c", &want_i2c, sizeof(want_i2c));\n'
        '\tPE_parse_boot_argn("vayu_jack_gain", &jack_gain, sizeof(jack_gain));\n'
        "\tjack_gain = jack_gain > JACK_GAIN_MAX ? JACK_GAIN_MAX : jack_gain;\n"
        '\tPE_parse_boot_argn("vayu_sound_gain", &speaker_gain, sizeof(speaker_gain));\n'
        "\tspeaker_gain = speaker_gain > HAKIOS_GUARD_MAX_GAIN ? HAKIOS_GUARD_MAX_GAIN : speaker_gain;\n"
        '\tPE_parse_boot_argn("vayu_amp_vendor", &amp_vendor, sizeof(amp_vendor));\n'
        '\tPE_parse_boot_argn("vayu_amp_boost", &amp_boost, sizeof(amp_boost));\n'
        '\tPE_parse_boot_argn("vayu_amp_limiter", &amp_limiter, sizeof(amp_limiter));\n'
        '\tPE_parse_boot_argn("vayu_sound_diag", &diag, sizeof(diag));\n'
        '\tif (PE_parse_boot_argn("vayu_sound_keep", &sound_keep, sizeof(sound_keep)) && sound_keep != 0) {\n'
        "\t\tsound_keep = 1;\n"
        '\t\tPE_parse_boot_argn("vayu_sound_idle_ms", &sound_idle_ms, sizeof(sound_idle_ms));\n'
        "\t\tsound_idle_ms = sound_idle_ms < 1000 ? 1000 : sound_idle_ms > 600000 ? 600000 : sound_idle_ms;\n"
        "\t}\n"
        "\t/*\n"
        "\t * F44-06 (A2/A4/A5): strictly opt-in behind macos_audio_f44=1 (default 0).\n"
        "\t * Resolves vayu_audio_amp/vayu_audio_xnu_tlmm (implying 1 under macos_audio_full=1 + f44_amp_auto=1\n"
        "\t * unless explicitly overridden to =0) and enforces balanced stereo L/R within DVC_TOP=55 / EAR_DVC_TOP=52.\n"
        "\t */\n"
        "\t{\n"
        "\t\tstruct vayu_mac13_f44_flags_in f44_in = { 0 };\n"
        "\t\tstruct vayu_mac13_f44_flags f44_out;\n"
        "\t\tstruct vayu_mac13_boot_cfg bcfg = { 0 };\n"
        "\t\tstruct vayu_mac13_resolved_cfg rcfg;\n"
        "\n"
        '\t\tf44_in.f44_master_explicit = PE_parse_boot_argn("macos_audio_f44", &f44_in.f44_master_arg, sizeof(f44_in.f44_master_arg));\n'
        '\t\tf44_in.mic_refcount_explicit = PE_parse_boot_argn("macos_audio_mic_refcount", &f44_in.mic_refcount_arg, sizeof(f44_in.mic_refcount_arg));\n'
        '\t\tf44_in.amp_auto_explicit = PE_parse_boot_argn("macos_audio_amp_auto", &f44_in.amp_auto_arg, sizeof(f44_in.amp_auto_arg));\n'
        "\t\tf44_out = vayu_mac13_resolve_f44_flags(&f44_in);\n"
        "\t\tf44_mic_refcount = f44_out.mic_refcount;\n"
        "\t\tf44_amp_auto = f44_out.amp_auto;\n"
        "\n"
        "\t\tbcfg.macos_full = macos_full != 0;\n"
        "\t\tbcfg.f44_amp_auto = f44_amp_auto;\n"
        '\t\tbcfg.amp_explicit = PE_parse_boot_argn("vayu_audio_amp", &bcfg.amp_arg, sizeof(bcfg.amp_arg));\n'
        '\t\tbcfg.tlmm_explicit = PE_parse_boot_argn("vayu_audio_xnu_tlmm", &bcfg.tlmm_arg, sizeof(bcfg.tlmm_arg));\n'
        '\t\tbcfg.ear_explicit = PE_parse_boot_argn("vayu_audio_ear", &ear, sizeof(ear));\n'
        "\t\tbcfg.ear_arg = ear;\n"
        '\t\tbcfg.dvc_explicit = PE_parse_boot_argn("vayu_audio_dvc", &bcfg.dvc_arg, sizeof(bcfg.dvc_arg));\n'
        '\t\tbcfg.dvc_max_explicit = PE_parse_boot_argn("vayu_audio_dvc_max", &bcfg.dvc_max_arg, sizeof(bcfg.dvc_max_arg));\n'
        '\t\tbcfg.ear_dvc_explicit = PE_parse_boot_argn("vayu_audio_ear_dvc", &ear_dvc_arg, sizeof(ear_dvc_arg));\n'
        "\t\tbcfg.ear_dvc_arg = ear_dvc_arg;\n"
        "\t\tbcfg.sound_keep = sound_keep != 0;\n"
        "\t\tif (bcfg.sound_keep && !bcfg.macos_full && bcfg.dvc_max_explicit && bcfg.dvc_max_arg > DVC_DEFAULT) {\n"
        "\t\t\tuint32_t clamped = bcfg.dvc_max_arg > DVC_TOP ? DVC_TOP : bcfg.dvc_max_arg;\n"
        '\t\t\tsay("vayu-audio: keep: vayu_audio_dvc_max=%u is held to %u (-6 dB) with vayu_sound_keep=1\\n", clamped,\n'
        "\t\t\t    DVC_DEFAULT);\n"
        "\t\t}\n"
        "\t\trcfg = vayu_mac13_audio_resolve_boot_cfg(&bcfg);\n"
        "\t\tamp_enabled = rcfg.amp_enabled;\n"
        "\t\txnu_tlmm = rcfg.xnu_tlmm;\n"
        "\t\tamp_ear_enabled = rcfg.ear_enabled;\n"
        "\t\tdvc_index = rcfg.dvc_index;\n"
        "\t\tdvc_most = rcfg.dvc_most;\n"
        "\t\tear_dvc_index = rcfg.ear_dvc_index;\n"
        "\t\tif (rcfg.amp_auto_implied) {\n"
        '\t\t\tsay("vayu-audio: macos_audio_f44=1: implied vayu_audio_amp=%u vayu_audio_xnu_tlmm=%u\\n",\n'
        "\t\t\t    amp_enabled, xnu_tlmm);\n"
        "\t\t}\n"
        "\t\tif (rcfg.lr_balance_corrected) {\n"
        '\t\t\tsay("vayu-audio: macos_audio_f44=1: balanced L/R stereo earpiece DVC %u -> %u (%d dB, ceiling EAR_DVC_TOP %d dB)\\n",\n'
        "\t\t\t    rcfg.ear_dvc_before, ear_dvc_index, rcfg.ear_dvc_db, vayu_mac13_dvc_to_db(EAR_DVC_TOP));\n"
        "\t\t}\n"
        "\t}"
    )
    text, ch = apply_hunk(
        text, anchor5, repl5, "vayu_mac13_audio_resolve_boot_cfg(", "vayu_audio.c:boot_cfg"
    )
    any_changed |= ch

    # Hunk 6: fix misleading macos_audio_full log line (A4/A5) + swap_lr amp_arg default
    anchor6 = (
        "\tif (macos_full) {\n"
        '\t\tsay("vayu-audio: macos_audio_full=1: %s (the earpiece\'s TAS2564 at 0x4d %s at DVC %u, %d dB, which is its own "\n'
        '\t\t    "ceiling EAR_DVC_TOP %d dB), the level from DVC %u (%d dB) down, the guard\'s gain %u.%03u dB, the "\n'
        '\t\t    "capture as %s; the AFE ports and the capture run at %d Hz, the one rate the plug-in is fixed to "\n'
        '\t\t    "(RATE, and the HAL converts a client\'s 44100); the sound itself is still only made when "\n'
        '\t\t    "vayu_audio_amp=1 and vayu_audio_xnu_tlmm=1 ask for the amplifiers (kern.macos_audio_full 1)\\n",\n'
        '\t\t    amp_ear_enabled ? "stereo" : "mono (vayu_audio_ear=0)", amp_ear_enabled ? "on" : "off", ear_dvc_index,\n'
        "\t\t    2 * (int)ear_dvc_index - 110, 2 * (int)EAR_DVC_TOP - 110, dvc_index, 2 * (int)dvc_index - 110,\n"
        '\t\t    speaker_gain / 8, speaker_gain % 8 * 125, mic_ios ? mic_arg : "not asked for", RATE);\n'
        "\t}\n"
        "\tif (amp_ear_enabled) {\n"
        '\t\tsay("vayu-audio: vayu_audio_ear=1: the earpiece\'s TAS2564 at 0x4d, DVC index %u (%d dB)\\n", ear_dvc_index,\n'
        "\t\t    2 * (int)ear_dvc_index - 110);\n"
        "\t}\n"
        "\tif (swap_lr != 0) {\n"
        "\t\tuint32_t amp_arg = 0;\n"
        "\n"
        '\t\tPE_parse_boot_argn("vayu_audio_amp", &amp_arg, sizeof(amp_arg));'
    )
    repl6 = (
        "\tif (macos_full) {\n"
        '\t\tsay("vayu-audio: macos_audio_full=1: %s (the earpiece\'s TAS2564 at 0x4d %s at DVC %u, %d dB, %s "\n'
        '\t\t    "EAR_DVC_TOP %d dB), the level from DVC %u (%d dB) down, the guard\'s gain %u.%03u dB, the "\n'
        '\t\t    "capture as %s; the AFE ports and the capture run at %d Hz, the one rate the plug-in is fixed to "\n'
        '\t\t    "(RATE, and the HAL converts a client\'s 44100); amplifiers vayu_audio_amp=%u vayu_audio_xnu_tlmm=%u "\n'
        '\t\t    "(kern.macos_audio_full 1)\\n",\n'
        '\t\t    amp_ear_enabled ? "stereo" : "mono (vayu_audio_ear=0)", amp_ear_enabled ? "on" : "off", ear_dvc_index,\n'
        "\t\t    2 * (int)ear_dvc_index - 110,\n"
        '\t\t    ear_dvc_index == EAR_DVC_TOP ? "which is its own ceiling" : "below ceiling",\n'
        "\t\t    2 * (int)EAR_DVC_TOP - 110, dvc_index, 2 * (int)dvc_index - 110,\n"
        '\t\t    speaker_gain / 8, speaker_gain % 8 * 125, mic_ios ? mic_arg : "not asked for", RATE,\n'
        "\t\t    amp_enabled, xnu_tlmm);\n"
        "\t}\n"
        "\tif (amp_ear_enabled) {\n"
        '\t\tsay("vayu-audio: vayu_audio_ear=1: the earpiece\'s TAS2564 at 0x4d, DVC index %u (%d dB)\\n", ear_dvc_index,\n'
        "\t\t    2 * (int)ear_dvc_index - 110);\n"
        "\t}\n"
        "\tif (swap_lr != 0) {\n"
        "\t\tuint32_t amp_arg = amp_enabled;\n"
        "\n"
        '\t\tPE_parse_boot_argn("vayu_audio_amp", &amp_arg, sizeof(amp_arg));'
    )
    text, ch = apply_hunk(
        text, anchor6, repl6, 'ear_dvc_index == EAR_DVC_TOP ? "which is its own ceiling"', "vayu_audio.c:log_fix"
    )
    any_changed |= ch

    check_c_braces(text, str(path))
    if any_changed and not dry_run:
        path.write_text(text, encoding="utf-8")
    return any_changed


def patch_hakios_audio_plugin_c(path: Path, dry_run: bool) -> bool:
    text = path.read_text(encoding="utf-8")
    any_changed = False

    # Hunk 1: include logic header
    anchor1 = '#include "audio_userclient.h"\n'
    repl1 = (
        '#include "audio_userclient.h"\n'
        '#include "vayu_mac13_audio_f44_logic.h"\n'
    )
    text, ch = apply_hunk(
        text, anchor1, repl1, "vayu_mac13_audio_f44_logic.h", "HakiosAudioPlugin.c:include"
    )
    any_changed |= ch

    # Hunk 2: property() accepts elements 0, 1, 2 for volume/mute controls & stereo channel names (A7)
    anchor2 = (
        "\tif (address == NULL || address->mElement != kAudioObjectPropertyElementMain || !object_known(object)) {\n"
        "\t\treturn v;\n"
        "\t}"
    )
    repl2 = (
        "\tif (address == NULL || !object_known(object)) {\n"
        "\t\treturn v;\n"
        "\t}\n"
        "\tif (!vayu_mac13_hal_element_allowed(address->mElement, is_volume_control(object),\n"
        "\t    is_mute_control(object), device != NULL && !device->input,\n"
        "\t    address->mSelector == kAudioObjectPropertyElementName)) {\n"
        "\t\treturn v;\n"
        "\t}"
    )
    text, ch = apply_hunk(
        text, anchor2, repl2, "vayu_mac13_hal_element_allowed(", "HakiosAudioPlugin.c:property_element"
    )
    any_changed |= ch

    # Hunk 3: handle kAudioObjectPropertyElementName for stereo Left/Right on output devices (A7)
    anchor3 = (
        "\t\tcase kAudioDevicePropertyPreferredChannelsForStereo:\n"
        "\t\t\tif (device->input || !scope_matches(device, address->mScope)) {\n"
        "\t\t\t\treturn v;\n"
        "\t\t\t}\n"
        "\t\t\tLIST(1);\n"
        "\t\t\tLIST(2);\n"
        "\t\t\treturn v;"
    )
    repl3 = (
        "\t\tcase kAudioDevicePropertyPreferredChannelsForStereo:\n"
        "\t\t\tif (device->input || !scope_matches(device, address->mScope)) {\n"
        "\t\t\t\treturn v;\n"
        "\t\t\t}\n"
        "\t\t\tLIST(1);\n"
        "\t\t\tLIST(2);\n"
        "\t\t\treturn v;\n"
        "\t\tcase kAudioObjectPropertyElementName:\n"
        "\t\t\tif (!device->input && (address->mElement == 1 || address->mElement == 2)) {\n"
        '\t\t\t\tTEXT(address->mElement == 1 ? CFSTR("Left") : CFSTR("Right"));\n'
        "\t\t\t}\n"
        "\t\t\treturn v;"
    )
    text, ch = apply_hunk(
        text, anchor3, repl3, "case kAudioObjectPropertyElementName:", "HakiosAudioPlugin.c:element_name"
    )
    any_changed |= ch

    # Hunk 4: set_property_data() validates elements 0/1/2 on mute/volume controls and Main on stream/device (A7)
    anchor4 = (
        "\tif (is_mute_control(object) && address->mSelector == kAudioBooleanControlPropertyValue) {\n"
        "\t\tAudioObjectPropertyAddress changed = *address;\n"
        "\t\tUInt32 raw = 0;\n"
        "\t\tFloat32 cur_vol;\n"
        "\t\tBoolean cur_muted;\n"
        "\n"
        "\t\tif (size != sizeof(UInt32)) {\n"
        "\t\t\treturn kAudioHardwareBadPropertySizeError;\n"
        "\t\t}\n"
        "\t\tmemcpy(&raw, data, sizeof(raw));\n"
        "\t\tpthread_mutex_lock(&lock);\n"
        "\t\tmuted = raw != 0;\n"
        "\t\tcur_vol = volume;\n"
        "\t\tcur_muted = muted;\n"
        "\t\tpthread_mutex_unlock(&lock);\n"
        "\t\tlevel_to_kernel_values(cur_vol, cur_muted);\n"
        "\t\tnotify(OBJECT_SPEAKER_MUTE, changed);\n"
        "\t\tif (atomic_load(&jack_present)) {\n"
        "\t\t\tnotify(OBJECT_JACK_MUTE, changed);\n"
        "\t\t}\n"
        '\t\tsay("hakios-audio: mute %s\\n", cur_muted ? "on" : "off");\n'
        "\t\treturn kAudioHardwareNoError;\n"
        "\t}\n"
        "\tif (is_volume_control(object) &&\n"
        "\t    (address->mSelector == kAudioLevelControlPropertyScalarValue ||\n"
        "\t     address->mSelector == kAudioLevelControlPropertyDecibelValue)) {\n"
        "\t\tAudioObjectPropertyAddress changed[2] = {\n"
        "\t\t\t{ kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal,\n"
        "\t\t\t  kAudioObjectPropertyElementMain },\n"
        "\t\t\t{ kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal,\n"
        "\t\t\t  kAudioObjectPropertyElementMain },\n"
        "\t\t};\n"
        "\t\tFloat32 raw = 0.0f, wanted, cur_vol;\n"
        "\t\tBoolean was_muted, cur_muted;\n"
        "\n"
        "\t\tif (size != sizeof(Float32)) {\n"
        "\t\t\treturn kAudioHardwareBadPropertySizeError;\n"
        "\t\t}\n"
        "\t\tmemcpy(&raw, data, sizeof(raw));\n"
        "\t\tif (!isfinite(raw)) {\n"
        "\t\t\treturn kAudioHardwareIllegalOperationError;\n"
        "\t\t}\n"
        "\t\twanted = address->mSelector == kAudioLevelControlPropertyScalarValue ? raw : decibels_to_scalar(raw);\n"
        "\t\tif (wanted < 0.0f) {\n"
        "\t\t\twanted = 0.0f;\n"
        "\t\t}\n"
        "\t\tif (wanted > 1.0f) {\n"
        "\t\t\twanted = 1.0f;\n"
        "\t\t}\n"
        "\t\tpthread_mutex_lock(&lock);\n"
        "\t\tvolume = wanted;\n"
        "\t\twas_muted = muted;\n"
        "\t\tif (wanted > 0.0f) {\n"
        "\t\t\tmuted = false;\n"
        "\t\t}\n"
        "\t\tcur_vol = volume;\n"
        "\t\tcur_muted = muted;\n"
        "\t\tpthread_mutex_unlock(&lock);\n"
        "\t\tlevel_to_kernel_values(cur_vol, cur_muted);\n"
        "\t\tnotify_many(OBJECT_SPEAKER_VOLUME, 2, changed);\n"
        "\t\tif (atomic_load(&jack_present)) {\n"
        "\t\t\tnotify_many(OBJECT_JACK_VOLUME, 2, changed);\n"
        "\t\t}\n"
        "\t\tif (was_muted && !cur_muted) {\n"
        "\t\t\tAudioObjectPropertyAddress mute_changed = { kAudioBooleanControlPropertyValue,\n"
        "\t\t\t    kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };\n"
        "\n"
        "\t\t\tnotify(OBJECT_SPEAKER_MUTE, mute_changed);\n"
        "\t\t\tif (atomic_load(&jack_present)) {\n"
        "\t\t\t\tnotify(OBJECT_JACK_MUTE, mute_changed);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        '\t\tsay("hakios-audio: volume %.3f (%.1f dB under the loudest)\\n", cur_vol, (double)scalar_to_decibels(cur_vol));\n'
        "\t\treturn kAudioHardwareNoError;\n"
        "\t}\n"
        "\tif (stream != NULL && address->mSelector == kAudioStreamPropertyIsActive) {"
    )
    repl4 = (
        "\tif (is_mute_control(object) && address->mSelector == kAudioBooleanControlPropertyValue) {\n"
        "\t\tAudioObjectPropertyAddress changed[3] = {\n"
        "\t\t\t{ kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },\n"
        "\t\t\t{ kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, 1 },\n"
        "\t\t\t{ kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, 2 },\n"
        "\t\t};\n"
        "\t\tUInt32 raw = 0;\n"
        "\t\tFloat32 cur_vol;\n"
        "\t\tBoolean cur_muted;\n"
        "\n"
        "\t\tif (!vayu_mac13_hal_element_allowed(address->mElement, false, true, false, false)) {\n"
        "\t\t\treturn kAudioHardwareUnknownPropertyError;\n"
        "\t\t}\n"
        "\t\tif (size != sizeof(UInt32)) {\n"
        "\t\t\treturn kAudioHardwareBadPropertySizeError;\n"
        "\t\t}\n"
        "\t\tmemcpy(&raw, data, sizeof(raw));\n"
        "\t\tpthread_mutex_lock(&lock);\n"
        "\t\tmuted = raw != 0;\n"
        "\t\tcur_vol = volume;\n"
        "\t\tcur_muted = muted;\n"
        "\t\tpthread_mutex_unlock(&lock);\n"
        "\t\tlevel_to_kernel_values(cur_vol, cur_muted);\n"
        "\t\tnotify_many(OBJECT_SPEAKER_MUTE, 3, changed);\n"
        "\t\tif (atomic_load(&jack_present)) {\n"
        "\t\t\tnotify_many(OBJECT_JACK_MUTE, 3, changed);\n"
        "\t\t}\n"
        '\t\tsay("hakios-audio: mute %s\\n", cur_muted ? "on" : "off");\n'
        "\t\treturn kAudioHardwareNoError;\n"
        "\t}\n"
        "\tif (is_volume_control(object) &&\n"
        "\t    (address->mSelector == kAudioLevelControlPropertyScalarValue ||\n"
        "\t     address->mSelector == kAudioLevelControlPropertyDecibelValue)) {\n"
        "\t\tAudioObjectPropertyAddress changed[6] = {\n"
        "\t\t\t{ kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },\n"
        "\t\t\t{ kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },\n"
        "\t\t\t{ kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, 1 },\n"
        "\t\t\t{ kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, 1 },\n"
        "\t\t\t{ kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, 2 },\n"
        "\t\t\t{ kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, 2 },\n"
        "\t\t};\n"
        "\t\tFloat32 raw = 0.0f, wanted, cur_vol;\n"
        "\t\tBoolean was_muted, cur_muted;\n"
        "\n"
        "\t\tif (!vayu_mac13_hal_element_allowed(address->mElement, true, false, false, false)) {\n"
        "\t\t\treturn kAudioHardwareUnknownPropertyError;\n"
        "\t\t}\n"
        "\t\tif (size != sizeof(Float32)) {\n"
        "\t\t\treturn kAudioHardwareBadPropertySizeError;\n"
        "\t\t}\n"
        "\t\tmemcpy(&raw, data, sizeof(raw));\n"
        "\t\tif (!isfinite(raw)) {\n"
        "\t\t\treturn kAudioHardwareIllegalOperationError;\n"
        "\t\t}\n"
        "\t\twanted = address->mSelector == kAudioLevelControlPropertyScalarValue ? raw : decibels_to_scalar(raw);\n"
        "\t\tif (wanted < 0.0f) {\n"
        "\t\t\twanted = 0.0f;\n"
        "\t\t}\n"
        "\t\tif (wanted > 1.0f) {\n"
        "\t\t\twanted = 1.0f;\n"
        "\t\t}\n"
        "\t\tpthread_mutex_lock(&lock);\n"
        "\t\tvolume = wanted;\n"
        "\t\twas_muted = muted;\n"
        "\t\tif (wanted > 0.0f) {\n"
        "\t\t\tmuted = false;\n"
        "\t\t}\n"
        "\t\tcur_vol = volume;\n"
        "\t\tcur_muted = muted;\n"
        "\t\tpthread_mutex_unlock(&lock);\n"
        "\t\tlevel_to_kernel_values(cur_vol, cur_muted);\n"
        "\t\tnotify_many(OBJECT_SPEAKER_VOLUME, 6, changed);\n"
        "\t\tif (atomic_load(&jack_present)) {\n"
        "\t\t\tnotify_many(OBJECT_JACK_VOLUME, 6, changed);\n"
        "\t\t}\n"
        "\t\tif (was_muted && !cur_muted) {\n"
        "\t\t\tAudioObjectPropertyAddress mute_changed[3] = {\n"
        "\t\t\t\t{ kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },\n"
        "\t\t\t\t{ kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, 1 },\n"
        "\t\t\t\t{ kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, 2 },\n"
        "\t\t\t};\n"
        "\n"
        "\t\t\tnotify_many(OBJECT_SPEAKER_MUTE, 3, mute_changed);\n"
        "\t\t\tif (atomic_load(&jack_present)) {\n"
        "\t\t\t\tnotify_many(OBJECT_JACK_MUTE, 3, mute_changed);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        '\t\tsay("hakios-audio: volume %.3f (%.1f dB under the loudest)\\n", cur_vol, (double)scalar_to_decibels(cur_vol));\n'
        "\t\treturn kAudioHardwareNoError;\n"
        "\t}\n"
        "\tif (address->mElement != kAudioObjectPropertyElementMain) {\n"
        "\t\treturn kAudioHardwareUnknownPropertyError;\n"
        "\t}\n"
        "\tif (stream != NULL && address->mSelector == kAudioStreamPropertyIsActive) {"
    )
    text, ch = apply_hunk(
        text, anchor4, repl4, "notify_many(OBJECT_SPEAKER_VOLUME, 6, changed);", "HakiosAudioPlugin.c:set_property"
    )
    any_changed |= ch

    # Hunk 5: read_jack() clears stale jack_present & jack_routed on state <= 0 (including < 0 error) (A8)
    anchor5 = (
        "\tatomic_store(&jack_routed, route == 1);\n"
        "\tread_swap_lr();\n"
        "\tif (state >= 1 && !atomic_load(&jack_present)) {\n"
        "\t\tAudioObjectPropertyAddress changed[2] = {\n"
        "\t\t\t{ kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },\n"
        "\t\t\t{ kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },\n"
        "\t\t};\n"
        "\n"
        "\t\tatomic_store(&jack_present, true);\n"
        '\t\tsay("hakios-audio: a plug in the jack (kern.vayu_jack %d, kern.macos_audio_jack %d): Headphones listed\\n",\n'
        "\t\t    state, capability);\n"
        "\t\tnotify_many(OBJECT_PLUGIN, 2, changed);\n"
        "\t} else if (state == 0 && atomic_load(&jack_present)) {\n"
        "\t\tAudioObjectPropertyAddress changed[2] = {\n"
        "\t\t\t{ kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },\n"
        "\t\t\t{ kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },\n"
        "\t\t};\n"
        "\n"
        "\t\tatomic_store(&jack_present, false);\n"
        '\t\tsay("hakios-audio: the plug is out: Headphones gone\\n");\n'
        "\t\tnotify_many(OBJECT_PLUGIN, 2, changed);\n"
        "\t}"
    )
    repl5 = (
        "\tenum vayu_mac13_jack_event jack_ev;\n"
        "\n"
        "\tatomic_store(&jack_routed, vayu_mac13_jack_route_active(state, route));\n"
        "\tread_swap_lr();\n"
        "\tjack_ev = vayu_mac13_jack_transition(state, atomic_load(&jack_present));\n"
        "\tif (jack_ev == VAYU_MAC13_JACK_ATTACH) {\n"
        "\t\tAudioObjectPropertyAddress changed[2] = {\n"
        "\t\t\t{ kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },\n"
        "\t\t\t{ kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },\n"
        "\t\t};\n"
        "\n"
        "\t\tatomic_store(&jack_present, true);\n"
        '\t\tsay("hakios-audio: a plug in the jack (kern.vayu_jack %d, kern.macos_audio_jack %d): Headphones listed\\n",\n'
        "\t\t    state, capability);\n"
        "\t\tnotify_many(OBJECT_PLUGIN, 2, changed);\n"
        "\t} else if (jack_ev == VAYU_MAC13_JACK_DETACH) {\n"
        "\t\tAudioObjectPropertyAddress changed[2] = {\n"
        "\t\t\t{ kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },\n"
        "\t\t\t{ kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },\n"
        "\t\t};\n"
        "\n"
        "\t\tatomic_store(&jack_present, false);\n"
        '\t\tsay("hakios-audio: %s (kern.vayu_jack %d): Headphones gone\\n",\n'
        '\t\t    state < 0 ? "jack sysctl unavailable" : "the plug is out", state);\n'
        "\t\tnotify_many(OBJECT_PLUGIN, 2, changed);\n"
        "\t}"
    )
    text, ch = apply_hunk(
        text, anchor5, repl5, "vayu_mac13_jack_transition(", "HakiosAudioPlugin.c:read_jack"
    )
    any_changed |= ch

    check_c_braces(text, str(path))
    if any_changed and not dry_run:
        path.write_text(text, encoding="utf-8")
    return any_changed


def patch_optional_maudio_test(path: Path, dry_run: bool) -> bool:
    """If an external maudio-test source is supplied, allow matching Built-in Speakers + Vayu Speaker."""
    text = path.read_text(encoding="utf-8")
    if "Built-in Speakers" in text:
        check_c_braces(text, str(path))
        return False
    changed = False
    for pattern, repl in [
        ('strcmp(name, "Vayu Speaker") == 0',
         '(strcmp(name, "Built-in Speakers") == 0 || strcmp(name, "Vayu Speaker") == 0)'),
        ('strstr(name, "Vayu Speaker") != NULL',
         '(strstr(name, "Built-in Speakers") != NULL || strstr(name, "Vayu Speaker") != NULL)'),
        ('CFEqual(name, CFSTR("Vayu Speaker"))',
         '(CFEqual(name, CFSTR("Built-in Speakers")) || CFEqual(name, CFSTR("Vayu Speaker")))'),
    ]:
        if pattern in text:
            text = text.replace(pattern, repl)
            changed = True
    check_c_braces(text, str(path))
    if changed and not dry_run:
        path.write_text(text, encoding="utf-8")
    return changed


def apply_all(
    kernel_tree: Path | None,
    userland_src: Path | None,
    maudio_test: Path | None,
    dry_run: bool,
) -> dict[str, bool]:
    results: dict[str, bool] = {}
    if kernel_tree is not None:
        results["bsd/sys/vayu_mac13_audio_f44_logic.h"] = deploy_header(
            kernel_tree / "bsd/sys" / LOGIC_HEADER_NAME, dry_run
        )
        results["bsd/sys/hakios.audio.h"] = patch_hakios_audio_h(
            kernel_tree / "bsd/sys/hakios.audio.h", dry_run
        )
        results["iokit/Kernel/HakiosAudio.cpp"] = patch_hakios_audio_cpp(
            kernel_tree / "iokit/Kernel/HakiosAudio.cpp", dry_run
        )
        results["bsd/dev/hakios.audio.c"] = patch_hakios_audio_c(
            kernel_tree / "bsd/dev/hakios.audio.c", dry_run
        )
        results["bsd/dev/vayu_audio.c"] = patch_vayu_audio_c(
            kernel_tree / "bsd/dev/vayu_audio.c", dry_run
        )
    if userland_src is not None:
        results["userland/src/vayu_mac13_audio_f44_logic.h"] = deploy_header(
            userland_src / LOGIC_HEADER_NAME, dry_run
        )
        results["userland/src/HakiosAudioPlugin.c"] = patch_hakios_audio_plugin_c(
            userland_src / "HakiosAudioPlugin.c", dry_run
        )
        candidate = maudio_test
        if candidate is None:
            for name in ("maudio-test.c", "maudio_test.c", "maudio-test.m", "maudio_test.m"):
                p = userland_src / name
                if p.is_file():
                    candidate = p
                    break
        if candidate is not None and candidate.is_file():
            results[f"maudio-test:{candidate.name}"] = patch_optional_maudio_test(candidate, dry_run)
        else:
            results["maudio-test:(not present in userland/src; macos_audio_check.c uses HakiosBuiltInSpeakers)"] = False
    return results


def verify_two_pass(kernel_tree: Path | None, userland_src: Path | None, maudio_test: Path | None) -> None:
    """Copy target files into an isolated temp dir, run pass 1 + pass 2, verify idempotency + braces."""
    with tempfile.TemporaryDirectory(prefix="f44_06_2pass_") as tmp:
        tmp_path = Path(tmp)
        k_copy: Path | None = None
        u_copy: Path | None = None
        m_copy: Path | None = None
        tracked: List[Path] = []

        if kernel_tree is not None:
            k_copy = tmp_path / "kernel"
            for rel in (
                "bsd/sys/hakios.audio.h",
                "iokit/Kernel/HakiosAudio.cpp",
                "bsd/dev/hakios.audio.c",
                "bsd/dev/vayu_audio.c",
            ):
                src = kernel_tree / rel
                dst = k_copy / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src, dst)
                tracked.append(dst)
            tracked.append(k_copy / "bsd/sys" / LOGIC_HEADER_NAME)

        if userland_src is not None:
            u_copy = tmp_path / "userland_src"
            u_copy.mkdir(parents=True, exist_ok=True)
            shutil.copy2(userland_src / "HakiosAudioPlugin.c", u_copy / "HakiosAudioPlugin.c")
            tracked.append(u_copy / "HakiosAudioPlugin.c")
            tracked.append(u_copy / LOGIC_HEADER_NAME)

        if maudio_test is not None and maudio_test.is_file():
            m_copy = tmp_path / maudio_test.name
            shutil.copy2(maudio_test, m_copy)
            tracked.append(m_copy)

        pass1 = apply_all(k_copy, u_copy, m_copy, dry_run=False)
        snap1 = {p: p.read_bytes() for p in tracked if p.is_file()}
        pass2 = apply_all(k_copy, u_copy, m_copy, dry_run=False)
        snap2 = {p: p.read_bytes() for p in tracked if p.is_file()}

        for name, changed in pass2.items():
            if changed:
                raise PatchError(f"2-pass idempotency FAILED: {name} changed on pass 2!")
        if snap1 != snap2:
            raise PatchError("2-pass idempotency FAILED: byte snapshots differ between pass 1 and pass 2!")
        for p in tracked:
            if p.is_file():
                check_c_braces(p.read_text(encoding="utf-8"), str(p))

        changed_cnt = sum(1 for v in pass1.values() if v)
        print(f"2-PASS VERIFY OK: pass1 changed={changed_cnt}, pass2 changed=0, all brace checks PASS")
        for k, v in pass1.items():
            print(f"  pass1 {k}: {'PATCHED' if v else 'UNCHANGED'}")


def main(argv: List[str]) -> int:
    ap = argparse.ArgumentParser(description="F44-06 macOS 13.4 Audio idempotent patcher")
    ap.add_argument("--kernel-tree", type=Path, default=None, help="Path to XNU kernel tree (mac-f12/tree)")
    ap.add_argument("--userland-src", type=Path, default=None, help="Path to userland/src directory")
    ap.add_argument("--maudio-test", type=Path, default=None, help="Optional path to maudio-test source")
    ap.add_argument("--check", action="store_true", help="Dry-run: validate anchors & braces without writing")
    ap.add_argument("--verify-2pass", action="store_true", help="Run isolated 2-pass idempotency check in temp copy")
    args = ap.parse_args(argv)

    if args.kernel_tree is None and args.userland_src is None:
        ap.error("Specify at least one of --kernel-tree or --userland-src")

    if args.verify_2pass:
        verify_two_pass(args.kernel_tree, args.userland_src, args.maudio_test)
        return 0

    results = apply_all(args.kernel_tree, args.userland_src, args.maudio_test, dry_run=args.check)
    mode = "DRY-RUN" if args.check else "APPLIED"
    for name, changed in results.items():
        print(f"[{mode}] {name}: {'PATCHED' if changed else 'UNCHANGED'}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except PatchError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
