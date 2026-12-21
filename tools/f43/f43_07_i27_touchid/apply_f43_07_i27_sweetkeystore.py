#!/usr/bin/env python3
"""
apply_f43_07_i27_sweetkeystore.py -- Idempotent Round f43 (F43-07) patcher for:
  1. macbuild:~/hakios-build/vayu-shared/iokit/Kernel/arm/SweetKeyStore.cpp
     - Strictly opt-in behind vayu_bio27=1 (and vayu_bio_unlock_f41=1, default 0).
     - Ports kHKChangeSecret (0x100), kHKCopyBlob (0x101), kHKStatus (0x102),
       and root-only (kauth_cred_getuid(kauth_cred_get()) == 0) kHKBioUnlock (0x103)
       + BioUnlocked (7) 15s TTL & nil-passcode promotion + F42-09 no-passcode guard.
     - Preserves sweetspeed&0x400000 no-passcode contract 100%.
     - Copies vayu_sweetkeystore_f43_logic.h next to SweetKeyStore.cpp.
  2. macbuild:~/hakios-build/vayu-shared/bsd/dev/vayu_fp.c (line ~2516)
     - Adds safe opt-in vayu_bio27_hw=1 read-only alias (default 0; vayu_bio27=1
       alone never touches SPI/GPIO/QSEECOM).
  3. macbuild:~/hakios-build/vayu-shared/iokit/Kernel/arm/MiniAppleBiometric.cpp (line ~169)
     - Adds matching safe opt-in vayu_bio27_hw=1 read-only alias (default 0).
  4. Optional staged iOS 27 arm64e userland sources (--patch-userland-dir):
     - vayu_biod.c, inject_bio.c, passcoded.m (adds vayu_bio27=1 recognition,
       arm64e -fno-ptrauth-returns guard, and 8 KB debugging() bootargs buffer
       while preserving all F41-03 0x208 and F42-09 BFU fixes).
"""

from __future__ import annotations

import argparse
import os
import shutil
import sys
from pathlib import Path


SCRIPT_DIR = Path(__file__).resolve().parent
LOGIC_HEADER_NAME = "vayu_sweetkeystore_f43_logic.h"


def check_brace_balance(text: str, label: str) -> None:
    """Quick C/C++/ObjC brace & paren balance check (ignoring strings/comments)."""
    i = 0
    n = len(text)
    braces = 0
    parens = 0
    in_line_comment = False
    in_block_comment = False
    in_str = False
    in_chr = False
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if in_line_comment:
            if ch == "\n":
                in_line_comment = False
        elif in_block_comment:
            if ch == "*" and nxt == "/":
                in_block_comment = False
                i += 1
        elif in_str:
            if ch == "\\":
                i += 1
            elif ch == '"':
                in_str = False
        elif in_chr:
            if ch == "\\":
                i += 1
            elif ch == "'":
                in_chr = False
        else:
            if ch == "/" and nxt == "/":
                in_line_comment = True
                i += 1
            elif ch == "/" and nxt == "*":
                in_block_comment = True
                i += 1
            elif ch == '"':
                in_str = True
            elif ch == "'":
                in_chr = True
            elif ch == "{":
                braces += 1
            elif ch == "}":
                braces -= 1
                if braces < 0:
                    raise RuntimeError(f"{label}: negative brace depth")
            elif ch == "(":
                parens += 1
            elif ch == ")":
                parens -= 1
                if parens < 0:
                    raise RuntimeError(f"{label}: negative paren depth")
        i += 1
    if braces != 0 or parens != 0:
        raise RuntimeError(f"{label}: unbalanced delimiters (braces={braces}, parens={parens})")


def apply_replace(text: str, marker: str, old: str, new: str, label: str) -> tuple[str, int]:
    if marker in text:
        return text, 0
    count = text.count(old)
    if count != 1:
        raise RuntimeError(f"{label}: expected 1 match for anchor ({marker}), found {count}")
    return text.replace(old, new, 1), 1


def patch_sweetkeystore_text(text: str) -> tuple[str, int]:
    edits = 0

    # 1. Includes
    text, c = apply_replace(
        text,
        '#include "vayu_sweetkeystore_f43_logic.h"',
        "#include <libkern/c++/OSString.h>\n#include <sys/proc.h>\n",
        "#include <libkern/c++/OSString.h>\n"
        "#include <IOKit/IOLocks.h>\n"
        "#include <pexpert/pexpert.h>\n"
        "#include <sys/kauth.h>\n"
        "#include <sys/proc.h>\n"
        "#include <sys/random.h>\n"
        '#include "vayu_sweetkeystore_f43_logic.h"\n',
        "SweetKeyStore.cpp includes",
    )
    edits += c

    # 2. kHK* selectors in enum
    text, c = apply_replace(
        text,
        "/* F43-07: kHK* selectors */",
        "\tkAKSNotifyStateSet   = 102,\n"
        "\tkAKSNotifyStateIsSet = 103,\n"
        "\tkAKSAssertConsume    = 101,     /* aks_assert_consume */\n"
        "};\n",
        "\tkAKSNotifyStateSet   = 102,\n"
        "\tkAKSNotifyStateIsSet = 103,\n"
        "\tkAKSAssertConsume    = 101,     /* aks_assert_consume */\n"
        "\t/* F43-07: kHK* selectors */\n"
        "\tkHKChangeSecret      = VAYU_SKS_SEL_HK_CHANGE_SECRET, /* 0x100 */\n"
        "\tkHKCopyBlob          = VAYU_SKS_SEL_HK_COPY_BLOB,     /* 0x101 */\n"
        "\tkHKStatus            = VAYU_SKS_SEL_HK_STATUS,        /* 0x102 */\n"
        "\tkHKBioUnlock         = VAYU_SKS_SEL_HK_BIO_UNLOCK,    /* 0x103 */\n"
        "};\n",
        "SweetKeyStore.cpp enum kHK*",
    )
    edits += c

    # 3. F43-07 state & helpers after sweet_aks_notify_state
    bio27_helpers = (
        "static uint32_t sweet_aks_grace_period;         /* \"gp\", as set by selector 30; kept for this boot */\n"
        "static bool sweet_aks_notify_state;             /* selector 102 was called */\n"
        "\n"
        "/* F43-07: opt-in vayu_bio27=1 Touch ID keystore state (default 0: 100% legacy behavior) */\n"
        "class AppleKeyStore;\n"
        "static AppleKeyStore *sweet_aks_service = NULL;\n"
        "static IOLock *sweet_aks_bio27_lock = NULL;\n"
        "static struct vayu_sks_state sweet_aks_bio27_state;\n"
        "static bool sweet_aks_bio27_inited = false;\n"
        "\n"
        "static uint64_t\n"
        "sweet_aks_uptime_ns(void)\n"
        "{\n"
        "\tuint64_t ns = 0;\n"
        "\tabsolutetime_to_nanoseconds(mach_absolute_time(), &ns);\n"
        "\treturn ns;\n"
        "}\n"
        "\n"
        "static struct vayu_sks_config\n"
        "sweet_aks_bio27_config(void)\n"
        "{\n"
        "\tuint32_t bio27 = 0;\n"
        "\tuint32_t bio_f41 = 0;\n"
        "\tuint32_t bio_unlock = 0;\n"
        "\tuint32_t passcode = 0;\n"
        "\tuint32_t bfu_val = 0;\n"
        "\tbool has_bfu = false;\n"
        "\n"
        "\t(void)PE_parse_boot_argn(\"vayu_bio27\", &bio27, sizeof(bio27));\n"
        "\tif (bio27 != 0) {\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_bio_unlock_f41\", &bio_f41, sizeof(bio_f41));\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_bio_unlock\", &bio_unlock, sizeof(bio_unlock));\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_passcode\", &passcode, sizeof(passcode));\n"
        "\t\thas_bfu = PE_parse_boot_argn(\"vayu_bio_bfu_ok\", &bfu_val, sizeof(bfu_val));\n"
        "\t}\n"
        "\treturn vayu_sks_resolve_config(bio27, bio_f41, bio_unlock, passcode,\n"
        "\t    has_bfu, bfu_val, sweet_speed_flags());\n"
        "}\n"
        "\n"
        "static void\n"
        "sweet_aks_bio27_ensure_init(void)\n"
        "{\n"
        "\tif (!sweet_aks_bio27_inited) {\n"
        "\t\tvayu_sks_init(&sweet_aks_bio27_state);\n"
        "\t\tsweet_aks_bio27_inited = true;\n"
        "\t}\n"
        "\tif (sweet_aks_bio27_lock == NULL) {\n"
        "\t\tsweet_aks_bio27_lock = IOLockAlloc();\n"
        "\t}\n"
        "}\n"
        "\n"
        "static void\n"
        "sweet_aks_bio27_announce(bool changed, bool first)\n"
        "{\n"
        "\tif (sweet_aks_service == NULL) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tif (changed || first) {\n"
        "\t\tsweet_aks_service->messageClients(VAYU_SKS_MSG_STATUS_CHANGED);\n"
        "\t}\n"
        "\tif (first) {\n"
        "\t\tsweet_aks_service->messageClients(VAYU_SKS_MSG_FIRST_UNLOCK);\n"
        "\t}\n"
        "}\n"
    )
    text, c = apply_replace(
        text,
        "/* F43-07: opt-in vayu_bio27=1 Touch ID keystore state",
        "static uint32_t sweet_aks_grace_period;         /* \"gp\", as set by selector 30; kept for this boot */\n"
        "static bool sweet_aks_notify_state;             /* selector 102 was called */\n",
        bio27_helpers,
        "SweetKeyStore.cpp bio27 helpers",
    )
    edits += c

    # 4. Save service pointer & init state in AppleKeyStore::start()
    text, c = apply_replace(
        text,
        "/* F43-07: start registration */",
        "\tsetProperty(kIOUserClientClassKey, \"AppleKeyStoreUserClient\");\n"
        "\tregisterService();\n"
        "\tIOLog(\"SWEET AKS: AppleKeyStore registered (no passcode, unlocked%s)\\n\",\n"
        "\t    sweet_aks_nopasscode() ? \"; lock state 3, sweetspeed&0x400000\" : \"\");\n"
        "\treturn true;\n",
        "\t/* F43-07: start registration */\n"
        "\tsweet_aks_service = this;\n"
        "\tsweet_aks_bio27_ensure_init();\n"
        "\tstruct vayu_sks_config bio_cfg = sweet_aks_bio27_config();\n"
        "\tsetProperty(kIOUserClientClassKey, \"AppleKeyStoreUserClient\");\n"
        "\tregisterService();\n"
        "\tIOLog(\"SWEET AKS: AppleKeyStore registered (no passcode, unlocked%s%s)\\n\",\n"
        "\t    sweet_aks_nopasscode() ? \"; lock state 3, sweetspeed&0x400000\" : \"\",\n"
        "\t    bio_cfg.bio27_enabled ? \"; vayu_bio27=1 kHK* enabled\" : \"\");\n"
        "\treturn true;\n",
        "SweetKeyStore.cpp AppleKeyStore::start",
    )
    edits += c

    # 5. Dispatch opt-in vayu_bio27=1 kHK* and BioUnlocked(7) paths in externalMethod()
    #    When vayu_bio27=0 (default), bio_cfg.bio27_enabled is false so the entire block is
    #    skipped and SweetKeyStore behaves 100% identically to upstream.
    bio27_dispatch = (
        "\tuint64_t arg0 = in_scalars > 0 ? args->scalarInput[0] : 0;\n"
        "\tbool nopasscode = sweet_aks_nopasscode();\n"
        "\n"
        "\t/* F43-07: opt-in vayu_bio27=1 kHK* + BioUnlocked(7) path (no-op when vayu_bio27=0) */\n"
        "\tstruct vayu_sks_config bio_cfg = sweet_aks_bio27_config();\n"
        "\tif (bio_cfg.bio27_enabled) {\n"
        "\t\tsweet_aks_bio27_ensure_init();\n"
        "\t\tbool bio_handled = false;\n"
        "\t\tbool bio_changed = false;\n"
        "\t\tbool bio_first = false;\n"
        "\t\tuint64_t now_ns = sweet_aks_uptime_ns();\n"
        "\t\tuid_t caller_uid = kauth_cred_getuid(kauth_cred_get());\n"
        "\n"
        "\t\tif (sweet_aks_bio27_lock != NULL) {\n"
        "\t\t\tIOLockLock(sweet_aks_bio27_lock);\n"
        "\t\t}\n"
        "\t\tsweet_aks_bio27_state.grace_period = sweet_aks_grace_period;\n"
        "\t\tif (sweet_aks_notify_state) {\n"
        "\t\t\tsweet_aks_bio27_state.notify_state = true;\n"
        "\t\t}\n"
        "\n"
        "\t\tswitch (selector) {\n"
        "\t\tcase kHKStatus: {\n"
        "\t\t\tuint32_t cnt = 0;\n"
        "\t\t\tret = (IOReturn)vayu_sks_hk_status(&sweet_aks_bio27_state, &bio_cfg, now_ns,\n"
        "\t\t\t    args->scalarOutput, out_scalars, &cnt);\n"
        "\t\t\targs->scalarOutputCount = (ret == kIOReturnSuccess) ? cnt : 0;\n"
        "\t\t\tbio_handled = true;\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tcase kHKBioUnlock: {\n"
        "\t\t\targs->scalarOutputCount = 0;\n"
        "\t\t\tret = (IOReturn)vayu_sks_hk_bio_unlock(&sweet_aks_bio27_state, &bio_cfg,\n"
        "\t\t\t    (uint32_t)caller_uid, now_ns, &bio_changed, &bio_first);\n"
        "\t\t\tif (sweet_aks_bio27_state.notify_state) {\n"
        "\t\t\t\tsweet_aks_notify_state = true;\n"
        "\t\t\t}\n"
        "\t\t\tbio_handled = true;\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tcase kHKChangeSecret: {\n"
        "\t\t\targs->scalarOutputCount = 0;\n"
        "\t\t\tif (caller_uid != 0) {\n"
        "\t\t\t\tret = kIOReturnNotPrivileged;\n"
        "\t\t\t\tbio_handled = true;\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t\tuint32_t max_sz = (uint32_t)(sizeof(struct vayu_sks_hk_change_secret) +\n"
        "\t\t\t    2u * VAYU_SKS_MAX_SECRET + VAYU_SKS_MAX_BLOB);\n"
        "\t\t\tuint8_t *kbuf = (uint8_t *)IOMalloc(max_sz);\n"
        "\t\t\tif (kbuf == NULL) {\n"
        "\t\t\t\tret = kIOReturnNoMemory;\n"
        "\t\t\t} else {\n"
        "\t\t\t\tint32_t ilen = sweet_aks_struct_in(args, kbuf, max_sz);\n"
        "\t\t\t\tif (ilen < 0) {\n"
        "\t\t\t\t\tret = kIOReturnBadArgument;\n"
        "\t\t\t\t} else {\n"
        "\t\t\t\t\tuint8_t salt[16];\n"
        "\t\t\t\t\tread_random(salt, sizeof(salt));\n"
        "\t\t\t\t\tret = (IOReturn)vayu_sks_hk_change_secret(&sweet_aks_bio27_state,\n"
        "\t\t\t\t\t    &bio_cfg, (uint32_t)caller_uid, kbuf, (size_t)ilen, salt,\n"
        "\t\t\t\t\t    now_ns, &bio_changed, &bio_first);\n"
        "\t\t\t\t\tvayu_sks_zero(salt, sizeof(salt));\n"
        "\t\t\t\t}\n"
        "\t\t\t\tvayu_sks_zero(kbuf, max_sz);\n"
        "\t\t\t\tIOFree(kbuf, max_sz);\n"
        "\t\t\t}\n"
        "\t\t\tif (sweet_aks_bio27_state.notify_state) {\n"
        "\t\t\t\tsweet_aks_notify_state = true;\n"
        "\t\t\t}\n"
        "\t\t\tbio_handled = true;\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tcase kHKCopyBlob: {\n"
        "\t\t\tuint8_t blob_tmp[VAYU_SKS_MAX_BLOB];\n"
        "\t\t\tuint32_t blob_len = 0;\n"
        "\t\t\targs->scalarOutputCount = 0;\n"
        "\t\t\tret = (IOReturn)vayu_sks_hk_copy_blob(&sweet_aks_bio27_state, &bio_cfg,\n"
        "\t\t\t    blob_tmp, sizeof(blob_tmp), &blob_len);\n"
        "\t\t\tif (ret == kIOReturnSuccess) {\n"
        "\t\t\t\tret = sweet_aks_struct_out(args, blob_tmp, blob_len);\n"
        "\t\t\t}\n"
        "\t\t\tvayu_sks_zero(blob_tmp, sizeof(blob_tmp));\n"
        "\t\t\tbio_handled = true;\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tcase kAKSGetLockState:\n"
        "\t\t\tif (out_scalars < 1) {\n"
        "\t\t\t\tret = kIOReturnBadArgument;\n"
        "\t\t\t} else {\n"
        "\t\t\t\targs->scalarOutput[0] = vayu_sks_state_flags(&sweet_aks_bio27_state, &bio_cfg, now_ns);\n"
        "\t\t\t\targs->scalarOutputCount = 1;\n"
        "\t\t\t}\n"
        "\t\t\tbio_handled = true;\n"
        "\t\t\tbreak;\n"
        "\t\tcase kAKSLockDevice:\n"
        "\t\tcase kAKSLockDeviceNow:\n"
        "\t\t\targs->scalarOutputCount = 0;\n"
        "\t\t\tret = (IOReturn)vayu_sks_lock_device(&sweet_aks_bio27_state, &bio_changed);\n"
        "\t\t\tbio_handled = true;\n"
        "\t\t\tbreak;\n"
        "\t\tcase kAKSUnlockDevice: {\n"
        "\t\t\tuint8_t passcode[VAYU_SKS_MAX_SECRET];\n"
        "\t\t\tsize_t plen = 0;\n"
        "\t\t\targs->scalarOutputCount = 0;\n"
        "\t\t\tif (in_scalars >= 3 && args->scalarInput[1] != 0 && args->scalarInput[2] != 0) {\n"
        "\t\t\t\tplen = (size_t)args->scalarInput[2];\n"
        "\t\t\t\tif (plen > sizeof(passcode) ||\n"
        "\t\t\t\t    copyin((user_addr_t)args->scalarInput[1], passcode, plen) != 0) {\n"
        "\t\t\t\t\tret = kIOReturnBadArgument;\n"
        "\t\t\t\t\tbio_handled = true;\n"
        "\t\t\t\t\tbreak;\n"
        "\t\t\t\t}\n"
        "\t\t\t} else if (args->structureInput != NULL && args->structureInputSize > 0) {\n"
        "\t\t\t\tif (args->structureInputSize > sizeof(passcode)) {\n"
        "\t\t\t\t\tret = kIOReturnBadArgument;\n"
        "\t\t\t\t\tbio_handled = true;\n"
        "\t\t\t\t\tbreak;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tplen = args->structureInputSize;\n"
        "\t\t\t\tmemcpy(passcode, args->structureInput, plen);\n"
        "\t\t\t}\n"
        "\t\t\tret = (IOReturn)vayu_sks_try_passcode(&sweet_aks_bio27_state, &bio_cfg,\n"
        "\t\t\t    passcode, plen, true, now_ns, &bio_changed, &bio_first);\n"
        "\t\t\tvayu_sks_zero(passcode, sizeof(passcode));\n"
        "\t\t\tif (sweet_aks_bio27_state.notify_state) {\n"
        "\t\t\t\tsweet_aks_notify_state = true;\n"
        "\t\t\t}\n"
        "\t\t\tbio_handled = true;\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tcase kAKSGetDeviceState:\n"
        "\t\tcase kAKSGetExtDeviceState: {\n"
        "\t\t\tuint8_t der[192];\n"
        "\t\t\tsize_t dlen = vayu_sks_encode_device_state_der(&sweet_aks_bio27_state, &bio_cfg,\n"
        "\t\t\t    selector == kAKSGetExtDeviceState, now_ns, der, sizeof(der));\n"
        "\t\t\targs->scalarOutputCount = 0;\n"
        "\t\t\tret = dlen > 0 ? sweet_aks_struct_out(args, der, (uint32_t)dlen) : kIOReturnNoSpace;\n"
        "\t\t\tbio_handled = true;\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tcase kAKSAssertHold:\n"
        "\t\tcase kAKSAssertPromote:\n"
        "\t\tcase kAKSAssertConsume:\n"
        "\t\t\tif (sweet_aks_bio27_state.has_passcode && sweet_aks_bio27_state.locked) {\n"
        "\t\t\t\targs->scalarOutputCount = 0;\n"
        "\t\t\t\tret = kIOReturnNotPermitted;\n"
        "\t\t\t\tbio_handled = true;\n"
        "\t\t\t}\n"
        "\t\t\tbreak;\n"
        "\t\tdefault:\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\n"
        "\t\tif (sweet_aks_bio27_lock != NULL) {\n"
        "\t\t\tIOLockUnlock(sweet_aks_bio27_lock);\n"
        "\t\t}\n"
        "\t\tif (bio_changed || bio_first) {\n"
        "\t\t\tsweet_aks_bio27_announce(bio_changed, bio_first);\n"
        "\t\t}\n"
        "\t\tif (bio_handled) {\n"
        "\t\t\tgoto done;\n"
        "\t\t}\n"
        "\t}\n"
    )
    text, c = apply_replace(
        text,
        "/* F43-07: opt-in vayu_bio27=1 kHK* + BioUnlocked(7) path",
        "\tuint64_t arg0 = in_scalars > 0 ? args->scalarInput[0] : 0;\n"
        "\tbool nopasscode = sweet_aks_nopasscode();\n",
        bio27_dispatch,
        "SweetKeyStore.cpp externalMethod bio27 dispatch",
    )
    edits += c

    check_brace_balance(text, "SweetKeyStore.cpp")
    return text, edits


def patch_vayu_fp_text(text: str) -> tuple[str, int]:
    old = (
        "\tif (!vayu27_enabled() || !PE_parse_boot_argn(\"vayu_fp_real\", &fp_level, sizeof(fp_level)) || fp_level == 0) {\n"
        "\t\treturn;\n"
        "\t}\n"
    )
    new = (
        "\t/* F43-07: vayu_bio27_hw safe read-only alias (default 0; vayu_bio27=1 alone never touches QSEECOM) */\n"
        "\t{\n"
        "\t\tuint32_t bio27_hw = 0;\n"
        "\t\tfp_level = 0;\n"
        "\t\tbool has_real = PE_parse_boot_argn(\"vayu_fp_real\", &fp_level, sizeof(fp_level)) && fp_level != 0;\n"
        "\t\tif (!has_real && PE_parse_boot_argn(\"vayu_bio27_hw\", &bio27_hw, sizeof(bio27_hw)) && bio27_hw != 0) {\n"
        "\t\t\tfp_level = 1;\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (!vayu27_enabled() || fp_level == 0) {\n"
        "\t\treturn;\n"
        "\t}\n"
    )
    text, edits = apply_replace(
        text,
        "/* F43-07: vayu_bio27_hw safe read-only alias",
        old,
        new,
        "vayu_fp.c:2516 vayu_bio27_hw alias",
    )
    check_brace_balance(text, "vayu_fp.c")
    return text, edits


def patch_biometric_text(text: str) -> tuple[str, int]:
    old = (
        "\tif (!vayu27_enabled() || !PE_parse_boot_argn(\"vayu_fp_real\", &level, sizeof(level)) || level == 0) {\n"
        "\t\tIOLog(\"VAYU FP: AppleBiometricServices not registered (vayu27=1 vayu_fp_real=N are needed)\\n\");\n"
        "\t\treturn false;\n"
        "\t}\n"
    )
    new = (
        "\t/* F43-07: vayu_bio27_hw safe read-only alias (default 0; vayu_bio27=1 alone never touches QSEECOM) */\n"
        "\t{\n"
        "\t\tuint32_t bio27_hw = 0;\n"
        "\t\tlevel = 0;\n"
        "\t\tbool has_real = PE_parse_boot_argn(\"vayu_fp_real\", &level, sizeof(level)) && level != 0;\n"
        "\t\tif (!has_real && PE_parse_boot_argn(\"vayu_bio27_hw\", &bio27_hw, sizeof(bio27_hw)) && bio27_hw != 0) {\n"
        "\t\t\tlevel = 1;\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (!vayu27_enabled() || level == 0) {\n"
        "\t\tIOLog(\"VAYU FP: AppleBiometricServices not registered (vayu27=1 and vayu_fp_real=N or vayu_bio27_hw=1 are needed)\\n\");\n"
        "\t\treturn false;\n"
        "\t}\n"
    )
    text, edits = apply_replace(
        text,
        "/* F43-07: vayu_bio27_hw safe read-only alias",
        old,
        new,
        "MiniAppleBiometric.cpp:169 vayu_bio27_hw alias",
    )
    check_brace_balance(text, "MiniAppleBiometric.cpp")
    return text, edits


PTRAUTH_GUARD = (
    "/* F43-07: iOS 27 SM8150 arm64e PAC-return build guard */\n"
    "#if defined(__arm64e__) && defined(__has_feature)\n"
    "#if __has_feature(ptrauth_returns)\n"
    '#error "iOS 27 SM8150 arm64e binaries MUST be built with -fno-ptrauth-returns"\n'
    "#endif\n"
    "#endif\n"
)


def patch_userland_vayu_biod(text: str) -> tuple[str, int]:
    edits = 0
    text, c = apply_replace(
        text,
        "/* F43-07: iOS 27 SM8150 arm64e PAC-return build guard */",
        "#include <IOKit/IOKitLib.h>\n",
        PTRAUTH_GUARD + "#include <IOKit/IOKitLib.h>\n",
        "vayu_biod.c arm64e guard",
    )
    edits += c

    text, c = apply_replace(
        text,
        "/* F43-07: recognize vayu_bio27=1 */",
        "\t\t\tlong own = boot_arg(\"vayu_biod\");\n"
        "\n"
        "\t\t\tif (own > 0 && level <= 0) {\n"
        "\t\t\t\tlevel = own;\n"
        "\t\t\t}\n",
        "\t\t\tlong own = boot_arg(\"vayu_biod\");\n"
        "\t\t\t/* F43-07: recognize vayu_bio27=1 */\n"
        "\t\t\tlong bio27 = boot_arg(\"vayu_bio27\");\n"
        "\n"
        "\t\t\tif (own > 0 && level <= 0) {\n"
        "\t\t\t\tlevel = own;\n"
        "\t\t\t}\n"
        "\t\t\tif (bio27 > 0 && level <= 0) {\n"
        "\t\t\t\tlevel = bio27;\n"
        "\t\t\t}\n",
        "vayu_biod.c vayu_bio27 startup",
    )
    edits += c
    check_brace_balance(text, "vayu_biod.c")
    return text, edits


def patch_userland_inject_bio(text: str) -> tuple[str, int]:
    edits = 0
    text, c = apply_replace(
        text,
        "/* F43-07: iOS 27 SM8150 arm64e PAC-return build guard */",
        "#include <IOKit/IOKitLib.h>\n",
        PTRAUTH_GUARD + "#include <IOKit/IOKitLib.h>\n",
        "inject_bio.c arm64e guard",
    )
    edits += c

    text, c = apply_replace(
        text,
        "/* F43-07: bio_mg_active vayu_bio27 */",
        "\tif (cached < 0) {\n"
        "\t\tcached = (boot_arg(\"vayu_bio\") > 0 && bio_mesa_present()) ? 1 : 0;\n"
        "\t}\n",
        "\tif (cached < 0) {\n"
        "\t\t/* F43-07: bio_mg_active vayu_bio27 */\n"
        "\t\tcached = ((boot_arg(\"vayu_bio\") > 0 || boot_arg(\"vayu_bio27\") > 0) && bio_mesa_present()) ? 1 : 0;\n"
        "\t}\n",
        "inject_bio.c bio_mg_active",
    )
    edits += c

    text, c = apply_replace(
        text,
        "/* F43-07: enabled vayu_bio27 */",
        "\tif (answer < 0) {\n"
        "\t\tanswer = boot_arg(\"vayu_bio\") > 0 || boot_arg(\"vayu_fp_real\") > 0;\n"
        "\t}\n",
        "\tif (answer < 0) {\n"
        "\t\t/* F43-07: enabled vayu_bio27 */\n"
        "\t\tanswer = boot_arg(\"vayu_bio\") > 0 || boot_arg(\"vayu_bio27\") > 0 ||\n"
        "\t\t    boot_arg(\"vayu_fp_real\") > 0 || boot_arg(\"vayu_bio27_hw\") > 0;\n"
        "\t}\n",
        "inject_bio.c enabled()",
    )
    edits += c

    text, c = apply_replace(
        text,
        "/* F43-07: bio_driver_usable vayu_bio27_hw */",
        "\tif (boot_arg(\"vayu_fp_gf_real\") <= 0 && boot_arg(\"vayu_fp_real\") <= 0) {\n"
        "\t\treturn false;\n"
        "\t}\n",
        "\t/* F43-07: bio_driver_usable vayu_bio27_hw */\n"
        "\tif (boot_arg(\"vayu_fp_gf_real\") <= 0 && boot_arg(\"vayu_fp_real\") <= 0 &&\n"
        "\t    boot_arg(\"vayu_bio27_hw\") <= 0) {\n"
        "\t\treturn false;\n"
        "\t}\n",
        "inject_bio.c bio_driver_usable",
    )
    edits += c
    check_brace_balance(text, "inject_bio.c")
    return text, edits


def patch_userland_passcoded(text: str) -> tuple[str, int]:
    edits = 0
    text, c = apply_replace(
        text,
        "/* F43-07: iOS 27 SM8150 arm64e PAC-return build guard */",
        "#include <IOKit/IOKitLib.h>\n",
        PTRAUTH_GUARD + "#include <IOKit/IOKitLib.h>\n",
        "passcoded.m arm64e guard",
    )
    edits += c

    text, c = apply_replace(
        text,
        "/* F43-07: 8KB bootargs buffer in debugging() */",
        "static bool\n"
        "debugging(void)\n"
        "{\n"
        "\tstatic int known = -1;\n"
        "\tchar args[4096];\n",
        "static bool\n"
        "debugging(void)\n"
        "{\n"
        "\tstatic int known = -1;\n"
        "\t/* F43-07: 8KB bootargs buffer in debugging() */\n"
        "\tchar args[8192];\n",
        "passcoded.m debugging 8KB buffer",
    )
    edits += c

    text, c = apply_replace(
        text,
        "/* F43-07: bio_bfu_ok recognizes vayu_bio27=1",
        "\treturn strstr(args, \"vayu_bio_bfu_ok=1\") != NULL ||\n"
        "\t    strstr(args, \"vayu_bio_unlock_f41=1\") != NULL ||\n"
        "\t    strstr(args, \"vayu_f37=1\") != NULL ||\n"
        "\t    strstr(args, \"vayu_f38=1\") != NULL ||\n"
        "\t    strstr(args, \"vayu_f39_hw=1\") != NULL;\n",
        "\t/* F43-07: bio_bfu_ok recognizes vayu_bio27=1 (vayu_bio_bfu_ok=0 above still overrides) */\n"
        "\treturn strstr(args, \"vayu_bio_bfu_ok=1\") != NULL ||\n"
        "\t    strstr(args, \"vayu_bio_unlock_f41=1\") != NULL ||\n"
        "\t    strstr(args, \"vayu_bio27=1\") != NULL ||\n"
        "\t    strstr(args, \"vayu_f37=1\") != NULL ||\n"
        "\t    strstr(args, \"vayu_f38=1\") != NULL ||\n"
        "\t    strstr(args, \"vayu_f39_hw=1\") != NULL;\n",
        "passcoded.m bio_bfu_ok vayu_bio27",
    )
    edits += c
    check_brace_balance(text, "passcoded.m")
    return text, edits


def process_file(path: Path, patch_fn, dry_run: bool, verify_idempotent: bool) -> int:
    orig = path.read_text(encoding="utf-8")
    p1, edits1 = patch_fn(orig)
    if verify_idempotent:
        p2, edits2 = patch_fn(p1)
        if edits2 != 0 or p2 != p1:
            raise RuntimeError(f"{path}: 2nd pass was not idempotent (edits2={edits2})")
    if not dry_run and p1 != orig:
        path.write_text(p1, encoding="utf-8")
    status = "DRY-RUN" if dry_run else ("PATCHED" if edits1 > 0 else "ALREADY-PATCHED")
    print(f"[{status}] {path}: {edits1} edit(s) (idempotency verified={verify_idempotent})")
    return edits1


def main() -> int:
    ap = argparse.ArgumentParser(description="F43-07 iOS 27 SweetKeyStore + Touch ID patcher")
    ap.add_argument("--sweetkeystore", type=Path, help="Path to SweetKeyStore.cpp")
    ap.add_argument("--vayu-fp", type=Path, help="Path to bsd/dev/vayu_fp.c")
    ap.add_argument("--biometric", type=Path, help="Path to iokit/Kernel/arm/MiniAppleBiometric.cpp")
    ap.add_argument("--patch-userland-dir", type=Path, help="Staged dir containing vayu_biod.c, inject_bio.c, passcoded.m")
    ap.add_argument("--no-copy-header", action="store_true", help="Do not copy vayu_sweetkeystore_f43_logic.h next to SweetKeyStore.cpp")
    ap.add_argument("--dry-run", action="store_true", help="Verify patch & 2-pass idempotency without writing")
    args = ap.parse_args()

    if not any([args.sweetkeystore, args.vayu_fp, args.biometric, args.patch_userland_dir]):
        ap.error("Specify at least one target (--sweetkeystore, --vayu-fp, --biometric, --patch-userland-dir)")

    if args.sweetkeystore:
        process_file(args.sweetkeystore, patch_sweetkeystore_text, args.dry_run, True)
        if not args.no_copy_header:
            src_hdr = SCRIPT_DIR / LOGIC_HEADER_NAME
            dst_hdr = args.sweetkeystore.parent / LOGIC_HEADER_NAME
            if not src_hdr.is_file():
                raise RuntimeError(f"Missing header: {src_hdr}")
            if not args.dry_run:
                shutil.copy2(src_hdr, dst_hdr)
                print(f"[COPIED] {src_hdr} -> {dst_hdr}")
            else:
                print(f"[DRY-RUN] would copy {src_hdr} -> {dst_hdr}")

    if args.vayu_fp:
        process_file(args.vayu_fp, patch_vayu_fp_text, args.dry_run, True)

    if args.biometric:
        process_file(args.biometric, patch_biometric_text, args.dry_run, True)

    if args.patch_userland_dir:
        d = args.patch_userland_dir
        for fname, fn in [
            ("vayu_biod.c", patch_userland_vayu_biod),
            ("inject_bio.c", patch_userland_inject_bio),
            ("passcoded.m", patch_userland_passcoded),
        ]:
            fp = d / fname
            if not fp.is_file():
                raise RuntimeError(f"Missing staged userland source: {fp}")
            process_file(fp, fn, args.dry_run, True)

    return 0


if __name__ == "__main__":
    sys.exit(main())
