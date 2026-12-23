#!/usr/bin/env python3
"""
F46-08: 2-pass idempotent, lexer-aware brace-checked patcher for SM8150 Venus VPU5
M2 Hardware Video Encode (SESSION_OPEN + Frame Encode) fixes.

Targets:
  --vayu-shared <dir>   XNU-12377 iOS 27 tree (macbuild:~/hakios-build/vayu-shared)
                        Patches:
                          - bsd/sys/vayu_venus_m2_f46_logic.h (installed)
                          - bsd/sys/vayu_venus_hfi_ext.h (60B compressed ETB)
                          - bsd/dev/vayu_venus.c (12 hunks)
  --xnu8796 <dir>       XNU-8796 iOS 16.5 / macOS 13.4 tree (i16-f12 / mac-f12)
                        Patches:
                          - bsd/sys/vayu_venus_m2_f46_logic.h (installed)
                          - bsd/dev/vayu_venus.c (9 hunks)
  --userland <file>     Optional venus_vt_ctl.c diagnostic enhancement (works on
                        both stock f40 and post-F45-07 venus_vt_ctl.c)

Modes:
  --check               Strict read-only verification (validates anchors, 2-pass
                        idempotency, and C delimiter balance in memory; writes ZERO bytes)
  --apply               Applies changes atomically after passing all checks
  --self-test           Copies given targets to an ephemeral temp dir, runs pass-1 +
                        pass-2 idempotency and delimiter verification
"""
import argparse
import os
import shutil
import sys
import tempfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
LOGIC_H_SRC = os.path.join(SCRIPT_DIR, "vayu_venus_m2_f46_logic.h")


def check_c_delimiters(text: str, label: str) -> tuple[int, int, int]:
    """Lexer-aware C brace/paren/bracket balance check (skips strings, chars, comments)."""
    n = len(text)
    i = 0
    braces = 0
    parens = 0
    brackets = 0
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue
        if c == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                i += 1
            i += 2
            continue
        if c in ('"', "'"):
            q = c
            i += 1
            while i < n and text[i] != q:
                if text[i] == "\\":
                    i += 2
                else:
                    i += 1
            i += 1
            continue
        if c == "{":
            braces += 1
        elif c == "}":
            braces -= 1
            if braces < 0:
                raise RuntimeError(f"{label}: unmatched '}}' at offset {i}")
        elif c == "(":
            parens += 1
        elif c == ")":
            parens -= 1
            if parens < 0:
                raise RuntimeError(f"{label}: unmatched ')' at offset {i}")
        elif c == "[":
            brackets += 1
        elif c == "]":
            brackets -= 1
            if brackets < 0:
                raise RuntimeError(f"{label}: unmatched ']' at offset {i}")
        i += 1
    if braces != 0 or parens != 0 or brackets != 0:
        raise RuntimeError(
            f"{label}: unbalanced C delimiters braces={braces} parens={parens} brackets={brackets}"
        )
    return (braces, parens, brackets)


def apply_hunk(text: str, name: str, marker: str, old: str, new: str) -> tuple[str, str]:
    if marker in text:
        return text, f"ALREADY_APPLIED:{name}"
    count = text.count(old)
    if count != 1:
        raise RuntimeError(f"Hunk {name}: expected 1 anchor match, found {count}")
    return text.replace(old, new, 1), f"APPLIED:{name}"


def patch_hfi_ext_h(text: str) -> tuple[str, list[str]]:
    logs = []
    # Fix compressed decoder ETB from 56 bytes (14 words) to official vayu-r-oss 60 bytes (15 words).
    old = """static inline uint32_t
vayu_hfi_session_empty_buffer_compressed(uint32_t *packet, uint32_t words, uint32_t session,
    uint64_t timestamp_us, uint32_t flags, uint32_t offset, uint32_t alloc_len,
    uint32_t filled_len, uint32_t input_tag, uint32_t address)
{
\tif (packet == NULL || words < 14u || session == 0u || address == 0u || alloc_len == 0u) {
\t\treturn 0u;
\t}
\tif (offset > alloc_len || filled_len > alloc_len - offset) {
\t\treturn 0u;
\t}
\tpacket[0] = 56u;
\tpacket[1] = VAYU_HFI_CMD_SESSION_EMPTY_BUFFER;
\tpacket[2] = session;
\tpacket[3] = (uint32_t)(timestamp_us >> 32);
\tpacket[4] = (uint32_t)(timestamp_us & 0xffffffffu);
\tpacket[5] = flags;
\tpacket[6] = 0u;                                 /* mark_target */
\tpacket[7] = 0u;                                 /* mark_data */
\tpacket[8] = offset;
\tpacket[9] = alloc_len;
\tpacket[10] = filled_len;
\tpacket[11] = input_tag;
\tpacket[12] = address;                           /* packet_buffer */
\tpacket[13] = 0u;                                /* data */
\treturn 56u;
}"""
    new = """/* F46_08_HFI_EXT_ETB_COMP_60B: exact vayu-r-oss 15-word (60-byte) compressed ETB */
static inline uint32_t
vayu_hfi_session_empty_buffer_compressed(uint32_t *packet, uint32_t words, uint32_t session,
    uint64_t timestamp_us, uint32_t flags, uint32_t offset, uint32_t alloc_len,
    uint32_t filled_len, uint32_t input_tag, uint32_t address)
{
\tif (packet == NULL || words < 15u || session == 0u || address == 0u || alloc_len == 0u) {
\t\treturn 0u;
\t}
\tif (offset > alloc_len || filled_len > alloc_len - offset) {
\t\treturn 0u;
\t}
\tpacket[0] = 60u;
\tpacket[1] = VAYU_HFI_CMD_SESSION_EMPTY_BUFFER;
\tpacket[2] = session;
\tpacket[3] = (uint32_t)(timestamp_us >> 32);
\tpacket[4] = (uint32_t)(timestamp_us & 0xffffffffu);
\tpacket[5] = flags;
\tpacket[6] = 0u;                                 /* mark_target */
\tpacket[7] = 0u;                                 /* mark_data */
\tpacket[8] = offset;
\tpacket[9] = alloc_len;
\tpacket[10] = filled_len;
\tpacket[11] = input_tag;
\tpacket[12] = address;                           /* packet_buffer */
\tpacket[13] = 0u;                                /* extra_data_buffer */
\tpacket[14] = 0u;                                /* data */
\treturn 60u;
}"""
    text, st = apply_hunk(text, "hfi_ext_etb_comp_60b", "F46_08_HFI_EXT_ETB_COMP_60B", old, new)
    logs.append(st)
    return text, logs


def patch_vayu_venus_c(text: str, is_i27: bool) -> tuple[str, list[str]]:
    logs = []

    # 1. Include <sys/vayu_venus_m2_f46_logic.h>
    if is_i27:
        old_inc = "#include <sys/vayu_venus_hfi_ext.h>\n#include <sys/vayu_venus_ioctl.h>"
        new_inc = (
            "#include <sys/vayu_venus_hfi_ext.h>\n"
            "/* F46_08_VENUS_M2_INCLUDE */\n"
            "#include <sys/vayu_venus_m2_f46_logic.h>\n"
            "static uint32_t g_vpu5_m2;\n"
            "#include <sys/vayu_venus_ioctl.h>"
        )
    else:
        old_inc = "#include <sys/vayu_venus_hfi.h>\n#include <sys/vayu_venus_pwr.h>"
        new_inc = (
            "#include <sys/vayu_venus_hfi.h>\n"
            "/* F46_08_VENUS_M2_INCLUDE */\n"
            "#include <sys/vayu_venus_m2_f46_logic.h>\n"
            "static uint32_t g_vpu5_m2;\n"
            "#include <sys/vayu_venus_pwr.h>"
        )
    text, st = apply_hunk(text, "01_include_logic", "F46_08_VENUS_M2_INCLUDE", old_inc, new_inc)
    logs.append(st)

    # 2. hfi_exchange(): skip broken SYS_PING (0x00210002 -> EVENT_NOTIFY 0x2/0x1004) when g_vpu5_m2 != 0
    old_exch = """\tsay("vayu-venus: 1: HFI: SYS_INIT, debug %#x, power plane on, image version, ping %#x; %u ms\\n",
\t    g_debug, HFI_PING_COOKIE, g_wait_ms);
\tif ((size = vayu_hfi_sys_init(packet, words)) == 0 || !hfi_write(packet, size, true) ||
\t    (size = vayu_hfi_sys_debug_config(packet, words, g_debug)) == 0 || !hfi_write(packet, size, false) ||
\t    (size = vayu_hfi_sys_codec_power_plane(packet, words, 1)) == 0 || !hfi_write(packet, size, false) ||
\t    (size = vayu_hfi_sys_get_image_version(packet, words)) == 0 || !hfi_write(packet, size, true) ||
\t    (size = vayu_hfi_sys_ping(packet, words, HFI_PING_COOKIE)) == 0 || !hfi_write(packet, size, true)) {
\t\tsay("vayu-venus: 1: FAILED: a command did not fit the queue\\n");
\t\treturn false;
\t}"""
    new_exch = """\t/* F46_08_VENUS_M2_NO_SYS_PING: IR.1.2 firmware rejects 0x00210002 with EVENT_NOTIFY 0x2/0x1004 */
\tsay("vayu-venus: 1: HFI: SYS_INIT, debug %#x, power plane on, image version%s; %u ms\\n",
\t    g_debug, g_vpu5_m2 ? " (vpu5: no SYS_PING)" : ", ping 0xbeef", g_wait_ms);
\tif ((size = vayu_hfi_sys_init(packet, words)) == 0 || !hfi_write(packet, size, true) ||
\t    (size = vayu_hfi_sys_debug_config(packet, words, g_debug)) == 0 || !hfi_write(packet, size, false) ||
\t    (size = vayu_hfi_sys_codec_power_plane(packet, words, 1)) == 0 || !hfi_write(packet, size, false) ||
\t    (size = vayu_hfi_sys_get_image_version(packet, words)) == 0 || !hfi_write(packet, size, true) ||
\t    (g_vpu5_m2 == 0u &&
\t    ((size = vayu_hfi_sys_ping(packet, words, HFI_PING_COOKIE)) == 0 || !hfi_write(packet, size, true)))) {
\t\tsay("vayu-venus: 1: FAILED: a command did not fit the queue\\n");
\t\treturn false;
\t}"""
    text, st = apply_hunk(text, "02_hfi_exchange_no_ping", "F46_08_VENUS_M2_NO_SYS_PING", old_exch, new_exch)
    logs.append(st)

    # 3. Session state globals: bump buffer limits to 8, add g_vpu5_m2, g_hfi_diag, g_nv12_geom, g_vt_stage
    old_vars = """#define HFI_SESSION_ID          0x5e551001u
#define VENUS_INPUT_MAX         4u
#define VENUS_OUTPUT_MAX        4u
#define VENUS_INTERNAL_MAX      5u
#define VENUS_INTERNAL_COUNT_MAX 4u

struct venus_buffer {
\tuint32_t iova;
\tvm_offset_t kva;
\tuint32_t bytes;
\tuint32_t type;
};

struct venus_internal_set {
\tuint32_t type;
\tuint32_t count;
\tstruct venus_buffer buffer[VENUS_INTERNAL_COUNT_MAX];
};

static uint32_t g_session = HFI_SESSION_ID;
static uint32_t g_session_frames;
static bool g_session_open, g_session_started, g_hfi_fatal;
static struct venus_buffer g_input[VENUS_INPUT_MAX], g_output[VENUS_OUTPUT_MAX];
static uint32_t g_input_n, g_output_n;
static struct venus_internal_set g_internal[VENUS_INTERNAL_MAX];
static uint32_t g_internal_n;"""
    stage_decl = "\nstatic struct venus_buffer g_vt_stage;" if is_i27 else ""
    new_vars = f"""/* F46_08_VENUS_M2_STATE */
#define HFI_SESSION_ID          0x5e551001u
#define VENUS_INPUT_MAX         8u
#define VENUS_OUTPUT_MAX        8u
#define VENUS_INTERNAL_MAX      5u
#define VENUS_INTERNAL_COUNT_MAX 8u

struct venus_buffer {{
\tuint32_t iova;
\tvm_offset_t kva;
\tuint32_t bytes;
\tuint32_t type;
}};

struct venus_internal_set {{
\tuint32_t type;
\tuint32_t count;
\tstruct venus_buffer buffer[VENUS_INTERNAL_COUNT_MAX];
}};

static uint32_t g_vpu5_m2 = 1u;         /* vayu_venus_vpu5_m2=1: official vayu-r-oss VPU5 M2 HFI (=0 legacy A/B) */
static struct vayu_hfi_vpu5_diag g_hfi_diag;
static struct vayu_venus_vpu5_nv12_geom g_nv12_geom;
static uint32_t g_session = HFI_SESSION_ID;
static uint32_t g_session_frames;
static bool g_session_open, g_session_started, g_hfi_fatal;
static struct venus_buffer g_input[VENUS_INPUT_MAX], g_output[VENUS_OUTPUT_MAX];{stage_decl}
static uint32_t g_input_n, g_output_n;
static struct venus_internal_set g_internal[VENUS_INTERNAL_MAX];
static uint32_t g_internal_n;"""
    text, st = apply_hunk(text, "03_m2_state_vars", "F46_08_VENUS_M2_STATE", old_vars, new_vars)
    logs.append(st)

    # 4. hfi_wait(): structured diagnostics + SYS_ERROR vs SESSION_ERROR classification
    old_wait_ev = """\t\t\t\tif (vayu_hfi_event(p, size, &session, &event, &data0, &data1)) {
\t\t\t\t\tsay("vayu-venus: 2: HFI: EVENT_NOTIFY: session %#x, event %#x, data %#x/%#x\\n",
\t\t\t\t\t    session, event, data0, data1);
\t\t\t\t\tif (event == VAYU_HFI_EVENT_SYS_ERROR ||
\t\t\t\t\t    event == VAYU_HFI_EVENT_SESSION_ERROR) {
\t\t\t\t\t\tg_hfi_fatal = true;
\t\t\t\t\t\tshow_sfr();
\t\t\t\t\t}
\t\t\t\t}"""
    new_wait_ev = """\t\t\t\t/* F46_08_VENUS_M2_WAIT_DIAG */
\t\t\t\tif (vayu_hfi_event(p, size, &session, &event, &data0, &data1)) {
\t\t\t\t\tsay("vayu-venus: 2: HFI: EVENT_NOTIFY(%s=%#x) msg_hdr=%#x size=%u session=%#x "
\t\t\t\t\t    "err=%#x(%s) data2=%#x stage=%s\\n",
\t\t\t\t\t    vayu_hfi_vpu5_event_name(event), event, type, size, session,
\t\t\t\t\t    data0, vayu_hfi_vpu5_err_name(data0), data1,
\t\t\t\t\t    vayu_hfi_vpu5_stage_name(g_hfi_diag.stage));
\t\t\t\t\tif (vayu_hfi_vpu5_record_event(&g_hfi_diag, size, session, event, data0, data1)) {
\t\t\t\t\t\tg_hfi_fatal = true;
\t\t\t\t\t\tshow_sfr();
\t\t\t\t\t}
\t\t\t\t}"""
    text, st = apply_hunk(text, "04_hfi_wait_diag", "F46_08_VENUS_M2_WAIT_DIAG", old_wait_ev, new_wait_ev)
    logs.append(st)

    # 5. venus_session_open() + venus_session_properties() (VPU5 vayu-r-oss exact property sequence)
    old_open_props = """static bool
venus_session_open(void)
{
\tuint32_t size, session = 0, error = ~0u, properties = 0;

\tsay("vayu-venus: 2: M2: SESSION_INIT: domain ENC, codec %s, session %#x\\n",
\t    g_codec == VAYU_HFI_CODEC_HEVC ? "HEVC" : "H.264", g_session);
\tsize = vayu_hfi_session_init((uint32_t *)g_packet, sizeof(g_packet) / 4, g_session,
\t    VAYU_HFI_SESSION_TYPE_ENC, g_codec);
\tif (!hfi_command("SESSION_INIT", size, true) ||
\t    !hfi_wait(HFI_MSG_SYS_SESSION_INIT, g_wait_ms, &size)) {
\t\tsay("vayu-venus: 2: FAILED: no SESSION_INIT done in %u ms\\n", g_wait_ms);
\t\treturn false;
\t}
\tif (!vayu_hfi_session_init_done((uint32_t *)g_packet, size, &session, &error, &properties)) {
\t\tsay("vayu-venus: 2: FAILED: SESSION_INIT done, %u bytes, malformed\\n", size);
\t\treturn false;
\t}
\tsay("vayu-venus: 2: HFI: SESSION_INIT done: session %#x, error %u, %u properties, %u bytes\\n",
\t    session, error, properties, size);
\tif (error != 0) {
\t\tsay("vayu-venus: 2: FAILED: the firmware refused the session (error %u)\\n", error);
\t\treturn false;
\t}
\tif (session != g_session) {
\t\tsay("vayu-venus: 2: FAILED: the firmware answered session %#x, not ours %#x\\n", session, g_session);
\t\treturn false;
\t}
\tg_session_open = true;
\treturn true;
}

static bool
venus_session_properties(void)
{
\tuint32_t packet_words = sizeof(g_packet) / 4;
\tconst uint32_t stride[6] = { VAYU_HFI_BUFFER_INPUT, 2, g_width, g_height, g_width, g_height / 2 };
\tuint32_t max_bitrate = g_bitrate > 0x7fffffffu / 2 ? g_bitrate : g_bitrate * 2;

\tif (!hfi_property("plane actual info (stride)", VAYU_HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_INFO,
\t    vayu_hfi_session_property((uint32_t *)g_packet, packet_words, g_session,
\t    VAYU_HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_INFO, stride, 6)) ||
\t    !hfi_property("FRAME_SIZE input", VAYU_HFI_PROPERTY_PARAM_FRAME_SIZE,
\t    vayu_hfi_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t    VAYU_HFI_BUFFER_INPUT, g_width, g_height)) ||
\t    !hfi_property("FRAME_SIZE output", VAYU_HFI_PROPERTY_PARAM_FRAME_SIZE,
\t    vayu_hfi_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t    VAYU_HFI_BUFFER_OUTPUT, g_width, g_height)) ||
\t    !hfi_property("color format NV12", VAYU_HFI_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SELECT,
\t    vayu_hfi_session_color_format((uint32_t *)g_packet, packet_words, g_session,
\t    VAYU_HFI_BUFFER_INPUT, VAYU_HFI_COLOR_FORMAT_NV12)) ||
\t    !hfi_property("work mode 2", VAYU_HFI_PROPERTY_PARAM_WORK_MODE,
\t    vayu_hfi_session_scalar((uint32_t *)g_packet, packet_words, g_session,
\t    VAYU_HFI_PROPERTY_PARAM_WORK_MODE, VAYU_HFI_WORK_MODE_2)) ||
\t    !hfi_property("frame rate", VAYU_HFI_PROPERTY_CONFIG_FRAME_RATE,
\t    vayu_hfi_session_frame_rate((uint32_t *)g_packet, packet_words, g_session,
\t    VAYU_HFI_BUFFER_OUTPUT, g_fps))) {
\t\treturn false;
\t}
\tif (g_codec == VAYU_HFI_CODEC_HEVC &&
\t    !hfi_property("profile/level", VAYU_HFI_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT,
\t    vayu_hfi_session_profile_level((uint32_t *)g_packet, packet_words, g_session,
\t    VAYU_HFI_HEVC_PROFILE_MAIN, VAYU_HFI_HEVC_LEVEL_51))) {
\t\treturn false;
\t}
\treturn hfi_property("rate control VBR_CFR", VAYU_HFI_PROPERTY_PARAM_VENC_RATE_CONTROL,
\t           vayu_hfi_session_scalar((uint32_t *)g_packet, packet_words, g_session,
\t           VAYU_HFI_PROPERTY_PARAM_VENC_RATE_CONTROL, VAYU_HFI_RATE_CONTROL_VBR_CFR)) &&
\t       hfi_property("target bitrate", VAYU_HFI_PROPERTY_CONFIG_VENC_TARGET_BITRATE,
\t           vayu_hfi_session_bitrate((uint32_t *)g_packet, packet_words, g_session,
\t           VAYU_HFI_PROPERTY_CONFIG_VENC_TARGET_BITRATE, g_bitrate, 0)) &&
\t       hfi_property("maximum bitrate", VAYU_HFI_PROPERTY_CONFIG_VENC_MAX_BITRATE,
\t           vayu_hfi_session_bitrate((uint32_t *)g_packet, packet_words, g_session,
\t           VAYU_HFI_PROPERTY_CONFIG_VENC_MAX_BITRATE, max_bitrate, 0)) &&
\t       hfi_property("sequence header with frame", VAYU_HFI_PROPERTY_CONFIG_VENC_SYNC_FRAME_SEQUENCE_HEADER,
\t           vayu_hfi_session_scalar((uint32_t *)g_packet, packet_words, g_session,
\t           VAYU_HFI_PROPERTY_CONFIG_VENC_SYNC_FRAME_SEQUENCE_HEADER, 1));
}"""
    new_open_props = """/* F46_08_VENUS_M2_SESSION_OPEN_AND_PROPS */
static bool
venus_session_open(void)
{
\tuint32_t size, session = 0, error = ~0u, properties = 0;

\tvayu_hfi_vpu5_diag_reset(&g_hfi_diag, VAYU_HFI_STAGE_SESSION_INIT);
\tg_hfi_fatal = false;
\tsay("vayu-venus: 2: M2: SESSION_INIT: domain ENC, codec %s (%#x), session %#x (vpu5_m2=%u)\\n",
\t    g_codec == VAYU_HFI_CODEC_HEVC ? "HEVC" : "H.264", g_codec, g_session, g_vpu5_m2);
\tsize = vayu_hfi_vpu5_session_init((uint32_t *)g_packet, sizeof(g_packet) / 4u, g_session,
\t    VAYU_HFI_VPU5_DOMAIN_ENC, g_codec);
\tif (!hfi_command("SESSION_INIT", size, true) ||
\t    !hfi_wait(HFI_MSG_SYS_SESSION_INIT, g_wait_ms, &size)) {
\t\tsay("vayu-venus: 2: FAILED: SESSION_INIT in %u ms (stage=%s msg_hdr=%#x err=%#x(%s))\\n",
\t\t    g_wait_ms, vayu_hfi_vpu5_stage_name(g_hfi_diag.stage), g_hfi_diag.msg_hdr,
\t\t    g_hfi_diag.error_type, vayu_hfi_vpu5_err_name(g_hfi_diag.error_type));
\t\treturn false;
\t}
\tif (!vayu_hfi_session_init_done((uint32_t *)g_packet, size, &session, &error, &properties)) {
\t\tsay("vayu-venus: 2: FAILED: SESSION_INIT done, %u bytes, malformed (msg_hdr=%#x)\\n",
\t\t    size, ((const uint32_t *)g_packet)[1]);
\t\treturn false;
\t}
\tsay("vayu-venus: 2: HFI: SESSION_INIT done: session %#x, error %#x(%s), %u properties, %u bytes\\n",
\t    session, error, vayu_hfi_vpu5_err_name(error), properties, size);
\tif (error != 0u) {
\t\tvayu_hfi_vpu5_record_msg_error(&g_hfi_diag, VAYU_HFI_STAGE_SESSION_INIT,
\t\t    HFI_MSG_SYS_SESSION_INIT, size, session, error);
\t\tsay("vayu-venus: 2: FAILED: the firmware refused SESSION_INIT (err=%#x %s)\\n",
\t\t    error, vayu_hfi_vpu5_err_name(error));
\t\treturn false;
\t}
\tif (session != g_session) {
\t\tsay("vayu-venus: 2: FAILED: the firmware answered session %#x, not ours %#x\\n", session, g_session);
\t\treturn false;
\t}
\tg_session_open = true;
\treturn true;
}

static bool
venus_session_properties(void)
{
\tuint32_t packet_words = sizeof(g_packet) / 4u;
\tuint32_t pframes = g_fps > 1u ? g_fps - 1u : 29u;

\tg_hfi_diag.stage = VAYU_HFI_STAGE_SET_PROPERTIES;
\tif (g_vpu5_m2 == 0u) {
\t\tconst uint32_t stride[6] = { VAYU_HFI_BUFFER_INPUT, 2, g_width, g_height, g_width, g_height / 2 };
\t\tuint32_t max_bitrate = g_bitrate > 0x7fffffffu / 2 ? g_bitrate : g_bitrate * 2;
\t\tif (!hfi_property("plane actual info (stride)", VAYU_HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_INFO,
\t\t    vayu_hfi_session_property((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_INFO, stride, 6)) ||
\t\t    !hfi_property("FRAME_SIZE input", VAYU_HFI_PROPERTY_PARAM_FRAME_SIZE,
\t\t    vayu_hfi_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_BUFFER_INPUT, g_width, g_height)) ||
\t\t    !hfi_property("FRAME_SIZE output", VAYU_HFI_PROPERTY_PARAM_FRAME_SIZE,
\t\t    vayu_hfi_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_BUFFER_OUTPUT, g_width, g_height)) ||
\t\t    !hfi_property("color format NV12", VAYU_HFI_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SELECT,
\t\t    vayu_hfi_session_color_format((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_BUFFER_INPUT, VAYU_HFI_COLOR_FORMAT_NV12)) ||
\t\t    !hfi_property("work mode 2", VAYU_HFI_PROPERTY_PARAM_WORK_MODE,
\t\t    vayu_hfi_session_scalar((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_PROPERTY_PARAM_WORK_MODE, VAYU_HFI_WORK_MODE_2)) ||
\t\t    !hfi_property("frame rate", VAYU_HFI_PROPERTY_CONFIG_FRAME_RATE,
\t\t    vayu_hfi_session_frame_rate((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_BUFFER_OUTPUT, g_fps))) {
\t\t\treturn false;
\t\t}
\t\tif (g_codec == VAYU_HFI_CODEC_HEVC &&
\t\t    !hfi_property("profile/level", VAYU_HFI_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT,
\t\t    vayu_hfi_session_profile_level((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_HEVC_PROFILE_MAIN, VAYU_HFI_HEVC_LEVEL_51))) {
\t\t\treturn false;
\t\t}
\t\treturn hfi_property("rate control VBR_CFR", VAYU_HFI_PROPERTY_PARAM_VENC_RATE_CONTROL,
\t\t           vayu_hfi_session_scalar((uint32_t *)g_packet, packet_words, g_session,
\t\t           VAYU_HFI_PROPERTY_PARAM_VENC_RATE_CONTROL, VAYU_HFI_RATE_CONTROL_VBR_CFR)) &&
\t\t       hfi_property("target bitrate", VAYU_HFI_PROPERTY_CONFIG_VENC_TARGET_BITRATE,
\t\t           vayu_hfi_session_bitrate((uint32_t *)g_packet, packet_words, g_session,
\t\t           VAYU_HFI_PROPERTY_CONFIG_VENC_TARGET_BITRATE, g_bitrate, 0)) &&
\t\t       hfi_property("maximum bitrate", VAYU_HFI_PROPERTY_CONFIG_VENC_MAX_BITRATE,
\t\t           vayu_hfi_session_bitrate((uint32_t *)g_packet, packet_words, g_session,
\t\t           VAYU_HFI_PROPERTY_CONFIG_VENC_MAX_BITRATE, max_bitrate, 0)) &&
\t\t       hfi_property("sequence header with frame", VAYU_HFI_PROPERTY_CONFIG_VENC_SYNC_FRAME_SEQUENCE_HEADER,
\t\t           vayu_hfi_session_scalar((uint32_t *)g_packet, packet_words, g_session,
\t\t           VAYU_HFI_PROPERTY_CONFIG_VENC_SYNC_FRAME_SEQUENCE_HEADER, 1));
\t}

\t/*
\t * Official SM8150 VPU5 (vayu-r-oss) encoder property sequence:
\t *   - NO 0x00001002 (UNCOMPRESSED_PLANE_ACTUAL_INFO is a no-op in vayu-r-oss)
\t *   - NO 0x02006007 (CONFIG_VENC_MAX_BITRATE does not exist in SM8150 VPU5 firmware!)
\t *   - TARGET_BITRATE uses MSM_VIDC_ALL_LAYER_ID = 0xFF
\t *   - WORK_ROUTE = 2 + WORK_MODE = 2 per msm_vidc_clocks.c core_ops_vpu5
\t */
\treturn hfi_property("FRAME_SIZE output", VAYU_HFI_VPU5_PROP_PARAM_FRAME_SIZE,
\t           vayu_hfi_vpu5_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t           VAYU_HFI_VPU5_BUF_OUTPUT, g_width, g_height)) &&
\t       hfi_property("FRAME_SIZE input", VAYU_HFI_VPU5_PROP_PARAM_FRAME_SIZE,
\t           vayu_hfi_vpu5_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t           VAYU_HFI_VPU5_BUF_INPUT, g_width, g_height)) &&
\t       hfi_property("color format NV12", VAYU_HFI_VPU5_PROP_PARAM_UNCOMP_FMT_SELECT,
\t           vayu_hfi_vpu5_session_color_format((uint32_t *)g_packet, packet_words, g_session,
\t           VAYU_HFI_VPU5_BUF_INPUT, VAYU_HFI_VPU5_COLOR_NV12)) &&
\t       hfi_property("frame rate", VAYU_HFI_VPU5_PROP_CONFIG_FRAME_RATE,
\t           vayu_hfi_vpu5_session_frame_rate((uint32_t *)g_packet, packet_words, g_session,
\t           VAYU_HFI_VPU5_BUF_OUTPUT, g_fps)) &&
\t       hfi_property("profile/level", VAYU_HFI_VPU5_PROP_PARAM_PROFILE_LEVEL_CURRENT,
\t           vayu_hfi_vpu5_session_profile_level((uint32_t *)g_packet, packet_words, g_session,
\t           g_codec)) &&
\t       hfi_property("rate control VBR_CFR", VAYU_HFI_VPU5_PROP_PARAM_VENC_RATE_CONTROL,
\t           vayu_hfi_vpu5_session_rate_control((uint32_t *)g_packet, packet_words, g_session,
\t           VAYU_HFI_VPU5_RC_VBR_CFR)) &&
\t       hfi_property("target bitrate (all layers)", VAYU_HFI_VPU5_PROP_CONFIG_VENC_TARGET_BITRATE,
\t           vayu_hfi_vpu5_session_target_bitrate((uint32_t *)g_packet, packet_words, g_session,
\t           g_bitrate)) &&
\t       hfi_property("idr period", VAYU_HFI_VPU5_PROP_CONFIG_VENC_IDR_PERIOD,
\t           vayu_hfi_vpu5_session_idr_period((uint32_t *)g_packet, packet_words, g_session, 1u)) &&
\t       hfi_property("intra period", VAYU_HFI_VPU5_PROP_CONFIG_VENC_INTRA_PERIOD,
\t           vayu_hfi_vpu5_session_intra_period((uint32_t *)g_packet, packet_words, g_session,
\t           pframes, 0u)) &&
\t       hfi_property("sequence header with frame", VAYU_HFI_VPU5_PROP_CONFIG_VENC_SYNC_SEQ_HDR,
\t           vayu_hfi_vpu5_session_sync_hdr((uint32_t *)g_packet, packet_words, g_session, 1u)) &&
\t       hfi_property("work route 2", VAYU_HFI_VPU5_PROP_PARAM_WORK_ROUTE,
\t           vayu_hfi_vpu5_session_work_route((uint32_t *)g_packet, packet_words, g_session,
\t           VAYU_HFI_VPU5_WORK_ROUTE_2)) &&
\t       hfi_property("work mode 2", VAYU_HFI_VPU5_PROP_PARAM_WORK_MODE,
\t           vayu_hfi_vpu5_session_work_mode((uint32_t *)g_packet, packet_words, g_session,
\t           VAYU_HFI_VPU5_WORK_MODE_2));
}"""
    text, st = apply_hunk(
        text, "05_session_open_and_props", "F46_08_VENUS_M2_SESSION_OPEN_AND_PROPS",
        old_open_props, new_open_props
    )
    logs.append(st)

    # 6. venus_buffer_requirements() + venus_input_and_output() + venus_internal_buffers() + venus_session_start()
    old_bufs = """static bool
venus_buffer_requirements(struct vayu_hfi_buffer_requirement *req)
{
\tuint32_t size, session = 0, property = 0, words = 0, records;
\tconst uint32_t *data = NULL;

\tif (!hfi_command("GET BUFFER_REQUIREMENTS",
\t    vayu_hfi_session_get_property((uint32_t *)g_packet, sizeof(g_packet) / 4, g_session,
\t    VAYU_HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS), true) ||
\t    !hfi_wait(HFI_MSG_SESSION_PROPERTY_INFO, g_wait_ms, &size)) {
\t\tsay("vayu-venus: 2: FAILED: no BUFFER_REQUIREMENTS answer in %u ms\\n", g_wait_ms);
\t\treturn false;
\t}
\tif (!vayu_hfi_session_property_info((uint32_t *)g_packet, size, &session, &property,
\t    &data, &words)) {
\t\tsay("vayu-venus: 2: FAILED: BUFFER_REQUIREMENTS answer, %u bytes, malformed\\n", size);
\t\treturn false;
\t}
\tif (session != g_session || property != VAYU_HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS) {
\t\tsay("vayu-venus: 2: FAILED: property info for session %#x property %#x, not the buffer requirements\\n",
\t\t    session, property);
\t\treturn false;
\t}
\trecords = words / VAYU_HFI_BUFFER_REQUIREMENT_WORDS;
\tsay("vayu-venus: 2: HFI: BUFFER_REQUIREMENTS: %u records, %u bytes\\n", records, size);
\tfor (uint32_t i = 0; i < records; i++) {
\t\tstruct vayu_hfi_buffer_requirement one;

\t\tif (!vayu_hfi_buffer_requirement(data, words, i, &one)) {
\t\t\tbreak;
\t\t}
\t\tif (one.type >= VAYU_HFI_BUFFER_TYPE_MAX) {
\t\t\tcontinue;
\t\t}
\t\treq[one.type] = one;
\t\tsay("vayu-venus: 2: HFI: buffer type %u: size %u, region %u, min %u, actual %u, "
\t\t    "contiguous %u, alignment %u\\n", one.type, one.size, one.region_size,
\t\t    one.count_min, one.count_actual, one.contiguous, one.alignment);
\t}
\treturn records != 0;
}

static uint32_t
venus_align_up(uint32_t value, uint32_t alignment)
{
\tif (alignment < 4096 || (alignment & (alignment - 1)) != 0 || alignment > 0x100000) {
\t\talignment = 4096;
\t}
\treturn (value + alignment - 1) & ~(alignment - 1);
}

static bool
venus_input_and_output(const struct vayu_hfi_buffer_requirement *req)
{
\tuint32_t addresses[VENUS_OUTPUT_MAX], frame = g_width * g_height * 3 / 2;
\tuint32_t in_size = req[VAYU_HFI_BUFFER_INPUT].size, out_size = req[VAYU_HFI_BUFFER_OUTPUT].size;
\tuint32_t in_count = req[VAYU_HFI_BUFFER_INPUT].count_actual;
\tuint32_t out_count = req[VAYU_HFI_BUFFER_OUTPUT].count_actual;

\tif (in_size < frame) {
\t\tin_size = frame;
\t}
\tin_size = venus_align_up(in_size, req[VAYU_HFI_BUFFER_INPUT].alignment);
\tif (out_size < 0x100000) {
\t\tout_size = 0x100000;
\t}
\tout_size = venus_align_up(out_size, req[VAYU_HFI_BUFFER_OUTPUT].alignment);
\tin_count = in_count == 0 ? 2 : in_count;
\tout_count = out_count == 0 ? 2 : out_count;
\tif (in_count > VENUS_INPUT_MAX) {
\t\tin_count = VENUS_INPUT_MAX;
\t}
\tif (out_count > VENUS_OUTPUT_MAX) {
\t\tout_count = VENUS_OUTPUT_MAX;
\t}
\tfor (g_input_n = 0; g_input_n < in_count; g_input_n++) {
\t\tif (!pool_take(in_size, req[VAYU_HFI_BUFFER_INPUT].alignment,
\t\t    &g_input[g_input_n].iova, &g_input[g_input_n].kva)) {
\t\t\treturn false;
\t\t}
\t\tg_input[g_input_n].bytes = in_size;
\t\tg_input[g_input_n].type = VAYU_HFI_BUFFER_INPUT;
\t\taddresses[g_input_n] = g_input[g_input_n].iova;
\t}
\tif (!hfi_command("SET_BUFFERS input",
\t    vayu_hfi_session_set_buffers((uint32_t *)g_packet, sizeof(g_packet) / 4, g_session,
\t    VAYU_HFI_BUFFER_INPUT, in_size, addresses, g_input_n), true)) {
\t\treturn false;
\t}
\tsay("vayu-venus: 2: HFI: %u input buffers of %u bytes at %#x (%ux%u NV12)\\n",
\t    g_input_n, in_size, g_input[0].iova, g_width, g_height);
\tfor (g_output_n = 0; g_output_n < out_count; g_output_n++) {
\t\tif (!pool_take(out_size, req[VAYU_HFI_BUFFER_OUTPUT].alignment,
\t\t    &g_output[g_output_n].iova, &g_output[g_output_n].kva)) {
\t\t\treturn false;
\t\t}
\t\tg_output[g_output_n].bytes = out_size;
\t\tg_output[g_output_n].type = VAYU_HFI_BUFFER_OUTPUT;
\t\taddresses[g_output_n] = g_output[g_output_n].iova;
\t}
\tif (!hfi_command("SET_BUFFERS output",
\t    vayu_hfi_session_set_buffers((uint32_t *)g_packet, sizeof(g_packet) / 4, g_session,
\t    VAYU_HFI_BUFFER_OUTPUT, out_size, addresses, g_output_n), true)) {
\t\treturn false;
\t}
\tsay("vayu-venus: 2: HFI: %u output buffers of %u bytes at %#x\\n", g_output_n, out_size,
\t    g_output[0].iova);
\treturn true;
}

/* The firmware's own scratch/persistent buffers: one SET_BUFFERS per buffer, as mainline does. */
static bool
venus_internal_buffers(const struct vayu_hfi_buffer_requirement *req)
{
\tstatic const uint32_t types[VENUS_INTERNAL_MAX] = {
\t\tVAYU_HFI_BUFFER_INTERNAL_SCRATCH, VAYU_HFI_BUFFER_INTERNAL_SCRATCH_1,
\t\tVAYU_HFI_BUFFER_INTERNAL_SCRATCH_2, VAYU_HFI_BUFFER_INTERNAL_PERSIST,
\t\tVAYU_HFI_BUFFER_INTERNAL_PERSIST_1,
\t};

\tg_internal_n = 0;
\tfor (uint32_t t = 0; t < VENUS_INTERNAL_MAX; t++) {
\t\tstruct venus_internal_set *set = &g_internal[g_internal_n];
\t\tuint32_t type = types[t], count = req[type].count_actual;

\t\tif (req[type].size == 0 || count == 0) {
\t\t\tcontinue;
\t\t}
\t\tif (count > VENUS_INTERNAL_COUNT_MAX) {
\t\t\tcount = VENUS_INTERNAL_COUNT_MAX;
\t\t}
\t\tset->type = type;
\t\tset->count = 0;
\t\tfor (uint32_t i = 0; i < count; i++) {
\t\t\tuint32_t address;

\t\t\tif (!pool_take(req[type].size, req[type].alignment, &address,
\t\t\t    &set->buffer[i].kva)) {
\t\t\t\treturn false;
\t\t\t}
\t\t\tset->buffer[i].iova = address;
\t\t\tset->buffer[i].bytes = req[type].size;
\t\t\tset->buffer[i].type = type;
\t\t\tif (!hfi_command("SET_BUFFERS internal",
\t\t\t    vayu_hfi_session_set_buffers((uint32_t *)g_packet, sizeof(g_packet) / 4,
\t\t\t    g_session, type, req[type].size, &address, 1), true)) {
\t\t\t\treturn false;
\t\t\t}
\t\t\tset->count++;
\t\t}
\t\tsay("vayu-venus: 2: HFI: %u internal buffers of type %u, %u bytes each\\n", set->count,
\t\t    type, req[type].size);
\t\tg_internal_n++;
\t}
\treturn true;
}

static bool
venus_session_start(void)
{
\tuint32_t size, session = 0, error = ~0u;

\tif (!hfi_command("LOAD_RESOURCES",
\t    vayu_hfi_session_command((uint32_t *)g_packet, sizeof(g_packet) / 4, g_session,
\t    VAYU_HFI_CMD_SESSION_LOAD_RESOURCES), true) ||
\t    !hfi_wait(HFI_MSG_SESSION_LOAD_RESOURCES, g_wait_ms, &size)) {
\t\tsay("vayu-venus: 2: FAILED: no LOAD_RESOURCES done in %u ms\\n", g_wait_ms);
\t\treturn false;
\t}
\tif (!vayu_hfi_session_done((uint32_t *)g_packet, size, HFI_MSG_SESSION_LOAD_RESOURCES,
\t    &session, &error)) {
\t\tsay("vayu-venus: 2: FAILED: LOAD_RESOURCES done, %u bytes, malformed\\n", size);
\t\treturn false;
\t}
\tsay("vayu-venus: 2: HFI: LOAD_RESOURCES done: error %u\\n", error);
\tif (error != 0 || !hfi_command("START",
\t    vayu_hfi_session_command((uint32_t *)g_packet, sizeof(g_packet) / 4, g_session,
\t    VAYU_HFI_CMD_SESSION_START), true) ||
\t    !hfi_wait(HFI_MSG_SESSION_START, g_wait_ms, &size)) {
\t\tsay("vayu-venus: 2: FAILED: the session did not start (error %u)\\n", error);
\t\treturn false;
\t}
\tif (!vayu_hfi_session_done((uint32_t *)g_packet, size, HFI_MSG_SESSION_START, &session,
\t    &error) || error != 0) {
\t\tsay("vayu-venus: 2: FAILED: START done, %u bytes, error %u\\n", size, error);
\t\treturn false;
\t}
\tsay("vayu-venus: 2: HFI: START done: error %u\\n", error);
\tg_session_started = true;
\treturn true;
}"""
    new_bufs = """/* F46_08_VENUS_M2_DYNAMIC_BUFFERS_AND_START */
static bool
venus_buffer_requirements(struct vayu_hfi_buffer_requirement *req)
{
\tuint32_t size, session = 0, property = 0, words = 0, records;
\tconst uint32_t *data = NULL;

\tg_hfi_diag.stage = VAYU_HFI_STAGE_GET_BUF_REQS;
\tif (!hfi_command("GET BUFFER_REQUIREMENTS",
\t    vayu_hfi_session_get_property((uint32_t *)g_packet, sizeof(g_packet) / 4u, g_session,
\t    VAYU_HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS), true) ||
\t    !hfi_wait(HFI_MSG_SESSION_PROPERTY_INFO, g_wait_ms, &size)) {
\t\tsay("vayu-venus: 2: FAILED: no BUFFER_REQUIREMENTS answer in %u ms (msg_hdr=%#x err=%#x %s)\\n",
\t\t    g_wait_ms, g_hfi_diag.msg_hdr, g_hfi_diag.error_type,
\t\t    vayu_hfi_vpu5_err_name(g_hfi_diag.error_type));
\t\treturn false;
\t}
\tif (!vayu_hfi_session_property_info((uint32_t *)g_packet, size, &session, &property,
\t    &data, &words)) {
\t\tsay("vayu-venus: 2: FAILED: BUFFER_REQUIREMENTS answer, %u bytes, malformed (msg_hdr=%#x)\\n",
\t\t    size, ((const uint32_t *)g_packet)[1]);
\t\treturn false;
\t}
\tif (session != g_session || property != VAYU_HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS) {
\t\tsay("vayu-venus: 2: FAILED: property info for session %#x property %#x, not buffer requirements\\n",
\t\t    session, property);
\t\treturn false;
\t}
\trecords = words / VAYU_HFI_BUFFER_REQUIREMENT_WORDS;
\tsay("vayu-venus: 2: HFI: BUFFER_REQUIREMENTS: %u records, %u bytes\\n", records, size);
\tfor (uint32_t i = 0; i < records; i++) {
\t\tstruct vayu_hfi_vpu5_buf_req v5;

\t\tif (!vayu_hfi_vpu5_parse_buf_req(data, words, i, &v5)) {
\t\t\tbreak;
\t\t}
\t\tif (v5.type >= VAYU_HFI_BUFFER_TYPE_MAX) {
\t\t\tcontinue;
\t\t}
\t\t/* Preserve struct vayu_hfi_buffer_requirement ABI while storing exact vidc_hfi.h words:
\t\t * hold_count <- count_min (w[3]), count_min <- count_min_host (w[4]), count_actual <- w[5]. */
\t\treq[v5.type].type = v5.type;
\t\treq[v5.type].size = v5.size;
\t\treq[v5.type].region_size = v5.region_size;
\t\treq[v5.type].hold_count = v5.count_min;
\t\treq[v5.type].count_min = v5.count_min_host;
\t\treq[v5.type].count_actual = v5.count_actual;
\t\treq[v5.type].contiguous = v5.contiguous;
\t\treq[v5.type].alignment = v5.alignment;
\t\tsay("vayu-venus: 2: HFI: buf type %u: size %u, region %u, min %u, min_host %u, actual %u, "
\t\t    "contig %u, align %u\\n", v5.type, v5.size, v5.region_size,
\t\t    v5.count_min, v5.count_min_host, v5.count_actual, v5.contiguous, v5.alignment);
\t}
\treturn records != 0;
}

static uint32_t
venus_align_up(uint32_t value, uint32_t alignment)
{
\tif (alignment < 4096 || (alignment & (alignment - 1)) != 0 || alignment > 0x100000) {
\t\talignment = 4096;
\t}
\treturn (value + alignment - 1) & ~(alignment - 1);
}

static bool
venus_input_and_output(const struct vayu_hfi_buffer_requirement *req)
{
\tuint32_t addresses[VENUS_OUTPUT_MAX];
\tuint32_t packet_words = sizeof(g_packet) / 4u;
\tuint32_t frame, in_size, out_size, in_count, out_count, in_min_host = 2u, out_min_host = 2u;
\tstruct vayu_hfi_vpu5_buf_req in_req, out_req;

\tif (!vayu_venus_vpu5_nv12_geometry(g_width, g_height, &g_nv12_geom)) {
\t\tsay("vayu-venus: 2: FAILED: invalid NV12 geometry %ux%u\\n", g_width, g_height);
\t\treturn false;
\t}
\tframe = g_vpu5_m2 ? g_nv12_geom.total_bytes : (g_width * g_height * 3u / 2u);
\tin_req.type = req[VAYU_HFI_BUFFER_INPUT].type;
\tin_req.size = req[VAYU_HFI_BUFFER_INPUT].size;
\tin_req.region_size = req[VAYU_HFI_BUFFER_INPUT].region_size;
\tin_req.count_min = req[VAYU_HFI_BUFFER_INPUT].hold_count;
\tin_req.count_min_host = req[VAYU_HFI_BUFFER_INPUT].count_min;
\tin_req.count_actual = req[VAYU_HFI_BUFFER_INPUT].count_actual;
\tin_req.contiguous = req[VAYU_HFI_BUFFER_INPUT].contiguous;
\tin_req.alignment = req[VAYU_HFI_BUFFER_INPUT].alignment;

\tout_req.type = req[VAYU_HFI_BUFFER_OUTPUT].type;
\tout_req.size = req[VAYU_HFI_BUFFER_OUTPUT].size;
\tout_req.region_size = req[VAYU_HFI_BUFFER_OUTPUT].region_size;
\tout_req.count_min = req[VAYU_HFI_BUFFER_OUTPUT].hold_count;
\tout_req.count_min_host = req[VAYU_HFI_BUFFER_OUTPUT].count_min;
\tout_req.count_actual = req[VAYU_HFI_BUFFER_OUTPUT].count_actual;
\tout_req.contiguous = req[VAYU_HFI_BUFFER_OUTPUT].contiguous;
\tout_req.alignment = req[VAYU_HFI_BUFFER_OUTPUT].alignment;

\tin_size = in_req.size < frame ? frame : in_req.size;
\tin_size = venus_align_up(in_size, in_req.alignment);
\tout_size = out_req.size < 0x100000u ? 0x100000u : out_req.size;
\tout_size = venus_align_up(out_size, out_req.alignment);
\tin_count = vayu_hfi_vpu5_port_buf_count(&in_req, 2u, VENUS_INPUT_MAX, &in_min_host);
\tout_count = vayu_hfi_vpu5_port_buf_count(&out_req, 2u, VENUS_OUTPUT_MAX, &out_min_host);

\tfor (g_input_n = 0; g_input_n < in_count; g_input_n++) {
\t\tif (!pool_take(in_size, in_req.alignment,
\t\t    &g_input[g_input_n].iova, &g_input[g_input_n].kva)) {
\t\t\treturn false;
\t\t}
\t\tg_input[g_input_n].bytes = in_size;
\t\tg_input[g_input_n].type = VAYU_HFI_BUFFER_INPUT;
\t\taddresses[g_input_n] = g_input[g_input_n].iova;
\t}
\tif (g_vpu5_m2 == 0u) {
\t\tif (!hfi_command("SET_BUFFERS input",
\t\t    vayu_hfi_session_set_buffers((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_BUFFER_INPUT, in_size, addresses, g_input_n), true)) {
\t\t\treturn false;
\t\t}
\t} else {
\t\t/* SM8150 VPU5 HFI_BUFFER_MODE_DYNAMIC: declare BUFFER_COUNT_ACTUAL, NEVER SET_BUFFERS(INPUT)! */
\t\tg_hfi_diag.stage = VAYU_HFI_STAGE_SET_BUF_COUNTS;
\t\tif (!hfi_property("BUFFER_COUNT_ACTUAL input", VAYU_HFI_VPU5_PROP_PARAM_BUFFER_COUNT_ACTUAL,
\t\t    vayu_hfi_vpu5_session_buffer_count_actual((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_BUF_INPUT, g_input_n, in_min_host))) {
\t\t\treturn false;
\t\t}
\t}
\tsay("vayu-venus: 2: HFI: %u input buffers of %u bytes at %#x (%ux%u NV12 %ux%u aligned, dynamic=%u)\\n",
\t    g_input_n, in_size, g_input[0].iova, g_width, g_height,
\t    g_nv12_geom.y_stride, g_nv12_geom.y_scanlines, g_vpu5_m2);

\tfor (g_output_n = 0; g_output_n < out_count; g_output_n++) {
\t\tif (!pool_take(out_size, out_req.alignment,
\t\t    &g_output[g_output_n].iova, &g_output[g_output_n].kva)) {
\t\t\treturn false;
\t\t}
\t\tg_output[g_output_n].bytes = out_size;
\t\tg_output[g_output_n].type = VAYU_HFI_BUFFER_OUTPUT;
\t\taddresses[g_output_n] = g_output[g_output_n].iova;
\t}
\tif (g_vpu5_m2 == 0u) {
\t\tif (!hfi_command("SET_BUFFERS output",
\t\t    vayu_hfi_session_set_buffers((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_BUFFER_OUTPUT, out_size, addresses, g_output_n), true)) {
\t\t\treturn false;
\t\t}
\t} else {
\t\t/* SM8150 VPU5 dynamic output: BUFFER_COUNT_ACTUAL + BUFFER_SIZE_MINIMUM (msm_vidc.c:1181) */
\t\tg_hfi_diag.stage = VAYU_HFI_STAGE_SET_BUF_COUNTS;
\t\tif (!hfi_property("BUFFER_COUNT_ACTUAL output", VAYU_HFI_VPU5_PROP_PARAM_BUFFER_COUNT_ACTUAL,
\t\t    vayu_hfi_vpu5_session_buffer_count_actual((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_BUF_OUTPUT, g_output_n, out_min_host))) {
\t\t\treturn false;
\t\t}
\t\tg_hfi_diag.stage = VAYU_HFI_STAGE_SET_BUF_SIZE_MIN;
\t\tif (!hfi_property("BUFFER_SIZE_MINIMUM output", VAYU_HFI_VPU5_PROP_PARAM_BUFFER_SIZE_MINIMUM,
\t\t    vayu_hfi_vpu5_session_buffer_size_minimum((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_BUF_OUTPUT, out_size))) {
\t\t\treturn false;
\t\t}
\t}
\tsay("vayu-venus: 2: HFI: %u output buffers of %u bytes at %#x (dynamic=%u)\\n", g_output_n, out_size,
\t    g_output[0].iova, g_vpu5_m2);
\treturn true;
}

/* The firmware's own scratch/persistent buffers: one SET_BUFFERS per buffer, as vayu-r-oss does. */
static bool
venus_internal_buffers(const struct vayu_hfi_buffer_requirement *req)
{
\tstatic const uint32_t types[VENUS_INTERNAL_MAX] = {
\t\tVAYU_HFI_BUFFER_INTERNAL_SCRATCH, VAYU_HFI_BUFFER_INTERNAL_SCRATCH_1,
\t\tVAYU_HFI_BUFFER_INTERNAL_SCRATCH_2, VAYU_HFI_BUFFER_INTERNAL_PERSIST,
\t\tVAYU_HFI_BUFFER_INTERNAL_PERSIST_1,
\t};

\tg_hfi_diag.stage = VAYU_HFI_STAGE_SET_INTERNAL_BUFS;
\tg_internal_n = 0;
\tfor (uint32_t t = 0; t < VENUS_INTERNAL_MAX; t++) {
\t\tstruct venus_internal_set *set = &g_internal[g_internal_n];
\t\tuint32_t type = types[t];
\t\tstruct vayu_hfi_vpu5_buf_req v5;
\t\tuint32_t count, alloc_sz;

\t\tv5.type = type;
\t\tv5.size = req[type].size;
\t\tv5.region_size = req[type].region_size;
\t\tv5.count_min = req[type].hold_count;
\t\tv5.count_min_host = req[type].count_min;
\t\tv5.count_actual = req[type].count_actual;
\t\tv5.contiguous = req[type].contiguous;
\t\tv5.alignment = req[type].alignment;
\t\tcount = vayu_hfi_vpu5_internal_buf_count(&v5, VENUS_INTERNAL_COUNT_MAX);
\t\tif (v5.size == 0u || count == 0u) {
\t\t\tcontinue;
\t\t}
\t\talloc_sz = venus_align_up(v5.size, v5.alignment);
\t\tset->type = type;
\t\tset->count = 0;
\t\tfor (uint32_t i = 0; i < count; i++) {
\t\t\tuint32_t address;

\t\t\tif (!pool_take(alloc_sz, v5.alignment, &address,
\t\t\t    &set->buffer[i].kva)) {
\t\t\t\treturn false;
\t\t\t}
\t\t\tset->buffer[i].iova = address;
\t\t\tset->buffer[i].bytes = alloc_sz;
\t\t\tset->buffer[i].type = type;
\t\t\tif (!hfi_command("SET_BUFFERS internal",
\t\t\t    vayu_hfi_vpu5_session_set_internal_buffer((uint32_t *)g_packet,
\t\t\t    sizeof(g_packet) / 4u, g_session, type, v5.size, address), true)) {
\t\t\t\treturn false;
\t\t\t}
\t\t\tset->count++;
\t\t}
\t\tsay("vayu-venus: 2: HFI: %u internal buffers of type %u, %u bytes each (alloc %u)\\n",
\t\t    set->count, type, v5.size, alloc_sz);
\t\tg_internal_n++;
\t}
\treturn true;
}

static bool
venus_session_start(void)
{
\tuint32_t size, session = 0, error = ~0u;

\tg_hfi_diag.stage = VAYU_HFI_STAGE_LOAD_RESOURCES;
\tif (!hfi_command("LOAD_RESOURCES",
\t    vayu_hfi_session_command((uint32_t *)g_packet, sizeof(g_packet) / 4u, g_session,
\t    VAYU_HFI_CMD_SESSION_LOAD_RESOURCES), true) ||
\t    !hfi_wait(HFI_MSG_SESSION_LOAD_RESOURCES, g_wait_ms, &size)) {
\t\tsay("vayu-venus: 2: FAILED: no LOAD_RESOURCES done in %u ms (msg_hdr=%#x err=%#x %s)\\n",
\t\t    g_wait_ms, g_hfi_diag.msg_hdr, g_hfi_diag.error_type,
\t\t    vayu_hfi_vpu5_err_name(g_hfi_diag.error_type));
\t\treturn false;
\t}
\tif (!vayu_hfi_session_done((uint32_t *)g_packet, size, HFI_MSG_SESSION_LOAD_RESOURCES,
\t    &session, &error)) {
\t\tsay("vayu-venus: 2: FAILED: LOAD_RESOURCES done, %u bytes, malformed (msg_hdr=%#x)\\n",
\t\t    size, ((const uint32_t *)g_packet)[1]);
\t\treturn false;
\t}
\tsay("vayu-venus: 2: HFI: LOAD_RESOURCES done: error %#x(%s)\\n",
\t    error, vayu_hfi_vpu5_err_name(error));
\tif (error != 0u) {
\t\tvayu_hfi_vpu5_record_msg_error(&g_hfi_diag, VAYU_HFI_STAGE_LOAD_RESOURCES,
\t\t    HFI_MSG_SESSION_LOAD_RESOURCES, size, session, error);
\t\treturn false;
\t}
\tg_hfi_diag.stage = VAYU_HFI_STAGE_START;
\tif (!hfi_command("START",
\t    vayu_hfi_session_command((uint32_t *)g_packet, sizeof(g_packet) / 4u, g_session,
\t    VAYU_HFI_CMD_SESSION_START), true) ||
\t    !hfi_wait(HFI_MSG_SESSION_START, g_wait_ms, &size)) {
\t\tsay("vayu-venus: 2: FAILED: no START done in %u ms (msg_hdr=%#x err=%#x %s)\\n",
\t\t    g_wait_ms, g_hfi_diag.msg_hdr, g_hfi_diag.error_type,
\t\t    vayu_hfi_vpu5_err_name(g_hfi_diag.error_type));
\t\treturn false;
\t}
\tif (!vayu_hfi_session_done((uint32_t *)g_packet, size, HFI_MSG_SESSION_START, &session,
\t    &error) || error != 0u) {
\t\tvayu_hfi_vpu5_record_msg_error(&g_hfi_diag, VAYU_HFI_STAGE_START,
\t\t    HFI_MSG_SESSION_START, size, session, error);
\t\tsay("vayu-venus: 2: FAILED: START done, %u bytes, error %#x(%s)\\n",
\t\t    size, error, vayu_hfi_vpu5_err_name(error));
\t\treturn false;
\t}
\tsay("vayu-venus: 2: HFI: START done: error %#x(%s)\\n", error, vayu_hfi_vpu5_err_name(error));
\tg_session_started = true;
\treturn true;
}"""
    text, st = apply_hunk(
        text, "06_bufreqs_dynamic_io_internal_start", "F46_08_VENUS_M2_DYNAMIC_BUFFERS_AND_START",
        old_bufs, new_bufs
    )
    logs.append(st)

    # 7. venus_fill_gradient() + venus_encode_frame(): SM8150 128x32 NV12 aligned gradient & filled_len
    old_grad = """static void
venus_fill_gradient(const struct venus_buffer *buffer, uint32_t frame)
{
\tuint8_t *y = (uint8_t *)buffer->kva;
\tuint8_t *uv = y + g_width * g_height;
\tuint32_t chroma_height = g_height / 2;

\tfor (uint32_t row = 0; row < g_height; row++) {
\t\tuint32_t tilt = row * 16 / g_height;
\t\tuint8_t *line = y + (uint64_t)row * g_width;

\t\tfor (uint32_t column = 0; column < g_width; column++) {
\t\t\tuint32_t value = 16 + (column * 219) / (g_width - 1) + tilt;

\t\t\tline[column] = (uint8_t)(value > 235 ? 235 : value);
\t\t}
\t}
\tmemset(uv, 128, g_width * chroma_height);
\tcache_clean(buffer->kva, frame);
}"""
    new_grad = """/* F46_08_VENUS_M2_ALIGNED_GRADIENT */
static void
venus_fill_gradient(const struct venus_buffer *buffer, uint32_t frame)
{
\tif (g_vpu5_m2 != 0u && g_nv12_geom.total_bytes != 0u &&
\t    vayu_venus_vpu5_fill_gradient_nv12((uint8_t *)buffer->kva, buffer->bytes, 0u, &g_nv12_geom)) {
\t\tcache_clean(buffer->kva, g_nv12_geom.total_bytes);
\t\treturn;
\t}
\tuint8_t *y = (uint8_t *)buffer->kva;
\tuint8_t *uv = y + g_width * g_height;
\tuint32_t chroma_height = g_height / 2;

\tfor (uint32_t row = 0; row < g_height; row++) {
\t\tuint32_t tilt = row * 16 / g_height;
\t\tuint8_t *line = y + (uint64_t)row * g_width;

\t\tfor (uint32_t column = 0; column < g_width; column++) {
\t\t\tuint32_t value = 16 + (column * 219) / (g_width - 1) + tilt;

\t\t\tline[column] = (uint8_t)(value > 235 ? 235 : value);
\t\t}
\t}
\tmemset(uv, 128, g_width * chroma_height);
\tcache_clean(buffer->kva, frame);
}"""
    text, st = apply_hunk(text, "07_aligned_gradient", "F46_08_VENUS_M2_ALIGNED_GRADIENT", old_grad, new_grad)
    logs.append(st)

    old_enc = """\tuint32_t frame = g_width * g_height * 3 / 2;
\tstruct vayu_hfi_fill_done fbd;"""
    new_enc = """\t/* F46_08_VENUS_M2_ENCODE_LEN */
\tuint32_t frame = (g_vpu5_m2 != 0u && g_nv12_geom.total_bytes != 0u) ?
\t    g_nv12_geom.total_bytes : (g_width * g_height * 3u / 2u);
\tstruct vayu_hfi_fill_done fbd;"""
    text, st = apply_hunk(text, "08_encode_frame_len", "F46_08_VENUS_M2_ENCODE_LEN", old_enc, new_enc)
    logs.append(st)

    if is_i27:
        # 9. venus_session_close(): clear g_vt_stage too
        old_cls = """\t/* N03_VENUS_VT_POOL_RESET: reclaim pool on close so repeated sessions never exhaust it */
\tg_input_n = 0;
\tg_output_n = 0;
\tg_internal_n = 0;
\tpool_reset();"""
        new_cls = """\t/* N03_VENUS_VT_POOL_RESET + F46_08_VENUS_M2_CLOSE_STAGE */
\tg_input_n = 0;
\tg_output_n = 0;
\tg_internal_n = 0;
\tmemset(&g_vt_stage, 0, sizeof(g_vt_stage));
\tpool_reset();"""
        text, st = apply_hunk(text, "09_vt_close_stage", "F46_08_VENUS_M2_CLOSE_STAGE", old_cls, new_cls)
        logs.append(st)

        # 10. vt_session_open_locked() + vt_process_frame_locked()
        old_vt = """/* Open an ENC or DEC session from validated struct vayu_venus_session_cfg; caller holds g_vt_lock. */
static int
vt_session_open_locked(struct vayu_venus_session_cfg *cfg)
{
\tstruct vayu_hfi_buffer_requirement req[VAYU_HFI_BUFFER_TYPE_MAX];
\tuint32_t packet_words = sizeof(g_packet) / 4u;
\tuint32_t size = 0, session = 0, error = ~0u, properties = 0;
\tuint32_t domain, codec, sid;
\tuint32_t stride_y, stride_uv, scanlines;

\tif (vt_is_quiescing() ||
\t    __atomic_load_n(&g_vt_state, __ATOMIC_ACQUIRE) != VAYU_VENUS_STATE_READY) {
\t\treturn ENODEV;
\t}
\tif (g_vt_session_active || g_session_open) {
\t\treturn EBUSY;
\t}
\tif (vayu_venus_validate_cfg(cfg, 1920u, 2400u) != VAYU_VENUS_VAL_OK ||
\t    (uint64_t)cfg->width * (uint64_t)cfg->height > (1080ull * 2400ull)) {
\t\treturn EINVAL;
\t}

\t/* Reclaim pool cleanly before every new session & reset FTB priming state. */
\tg_vt_out_primed = false;
\tg_vt_need_requeue = false;
\tg_vt_requeue_idx = 0u;
\tpool_reset();
\tg_hfi_fatal = false;
\tmemset(req, 0, sizeof(req));

\tsid = g_vt_next_sid++;
\tif (sid == 0u) {
\t\tsid = g_vt_next_sid++;
\t}
\tg_session = sid;
\tdomain = vt_hfi_domain(cfg->dir);
\tcodec = vt_hfi_codec(cfg->codec);
\tg_codec = codec;
\tg_width = cfg->width;
\tg_height = cfg->height;
\tg_fps = cfg->fps;
\tg_bitrate = cfg->bitrate != 0u ? cfg->bitrate : 8000000u;

\tsize = vayu_hfi_session_init((uint32_t *)g_packet, packet_words, g_session, domain, codec);
\tif (!hfi_command("VT SESSION_INIT", size, true) ||
\t    !hfi_wait(HFI_MSG_SYS_SESSION_INIT, 2000u, &size)) {
\t\tif (g_hfi_fatal) {
\t\t\t__atomic_store_n(&g_vt_state, VAYU_VENUS_STATE_FAULT, __ATOMIC_RELEASE);
\t\t\treturn EIO;
\t\t}
\t\treturn ETIMEDOUT;
\t}
\tif (!vayu_hfi_session_init_done((uint32_t *)g_packet, size, &session, &error, &properties) ||
\t    error != 0u || session != g_session) {
\t\treturn EIO;
\t}
\tg_session_open = true;

\tstride_y = cfg->stride_y != 0u ? cfg->stride_y : cfg->width;
\tstride_uv = cfg->stride_uv != 0u ? cfg->stride_uv : stride_y;
\tscanlines = cfg->scanlines != 0u ? cfg->scanlines : cfg->height;

\tif (cfg->dir == VAYU_VENUS_DIR_ENC) {
\t\tconst uint32_t plane_info[6] = {
\t\t\tVAYU_HFI_BUFFER_INPUT, 2u, stride_y, scanlines, stride_uv, cfg->height / 2u
\t\t};
\t\tuint32_t max_br = g_bitrate > 0x7fffffffu / 2u ? g_bitrate : g_bitrate * 2u;

\t\tif (!hfi_property("vt plane_info", VAYU_HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_INFO,
\t\t    vayu_hfi_session_property((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_INFO, plane_info, 6u)) ||
\t\t    !hfi_property("vt frame_size_in", VAYU_HFI_PROPERTY_PARAM_FRAME_SIZE,
\t\t    vayu_hfi_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_BUFFER_INPUT, cfg->width, cfg->height)) ||
\t\t    !hfi_property("vt frame_size_out", VAYU_HFI_PROPERTY_PARAM_FRAME_SIZE,
\t\t    vayu_hfi_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_BUFFER_OUTPUT, cfg->width, cfg->height)) ||
\t\t    !hfi_property("vt nv12", VAYU_HFI_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SELECT,
\t\t    vayu_hfi_session_color_format((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_BUFFER_INPUT, VAYU_HFI_COLOR_FORMAT_NV12)) ||
\t\t    !hfi_property("vt work_mode", VAYU_HFI_PROPERTY_PARAM_WORK_MODE,
\t\t    vayu_hfi_session_scalar((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_PROPERTY_PARAM_WORK_MODE, VAYU_HFI_WORK_MODE_2)) ||
\t\t    !hfi_property("vt fps", VAYU_HFI_PROPERTY_CONFIG_FRAME_RATE,
\t\t    vayu_hfi_session_frame_rate((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_BUFFER_OUTPUT, cfg->fps)) ||
\t\t    !hfi_property("vt rc", VAYU_HFI_PROPERTY_PARAM_VENC_RATE_CONTROL,
\t\t    vayu_hfi_session_scalar((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_PROPERTY_PARAM_VENC_RATE_CONTROL, VAYU_HFI_RATE_CONTROL_VBR_CFR)) ||
\t\t    !hfi_property("vt bitrate", VAYU_HFI_PROPERTY_CONFIG_VENC_TARGET_BITRATE,
\t\t    vayu_hfi_session_bitrate((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_PROPERTY_CONFIG_VENC_TARGET_BITRATE, g_bitrate, 0u)) ||
\t\t    !hfi_property("vt max_bitrate", VAYU_HFI_PROPERTY_CONFIG_VENC_MAX_BITRATE,
\t\t    vayu_hfi_session_bitrate((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_PROPERTY_CONFIG_VENC_MAX_BITRATE, max_br, 0u)) ||
\t\t    !hfi_property("vt sync_hdr", VAYU_HFI_PROPERTY_CONFIG_VENC_SYNC_FRAME_SEQUENCE_HEADER,
\t\t    vayu_hfi_session_scalar((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_PROPERTY_CONFIG_VENC_SYNC_FRAME_SEQUENCE_HEADER, 1u))) {
\t\t\tvenus_session_close();
\t\t\treturn EIO;
\t\t}
\t\tif (codec == VAYU_HFI_CODEC_HEVC &&
\t\t    !hfi_property("vt hevc_pl", VAYU_HFI_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT,
\t\t    vayu_hfi_session_profile_level((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_HEVC_PROFILE_MAIN, VAYU_HFI_HEVC_LEVEL_51))) {
\t\t\tvenus_session_close();
\t\t\treturn EIO;
\t\t}
\t} else {
\t\t/* Decoder Phase 1: force linear NV12 output (no UBWC). */
\t\tif (!hfi_property("vt dec_size_in", VAYU_HFI_PROPERTY_PARAM_FRAME_SIZE,
\t\t    vayu_hfi_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_BUFFER_INPUT, cfg->width, cfg->height)) ||
\t\t    !hfi_property("vt dec_size_out", VAYU_HFI_PROPERTY_PARAM_FRAME_SIZE,
\t\t    vayu_hfi_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_BUFFER_OUTPUT, cfg->width, cfg->height)) ||
\t\t    !hfi_property("vt dec_nv12", VAYU_HFI_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SELECT,
\t\t    vayu_hfi_session_color_format((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_BUFFER_OUTPUT, VAYU_HFI_COLOR_FORMAT_NV12)) ||
\t\t    !hfi_property("vt dec_work_mode", VAYU_HFI_PROPERTY_PARAM_WORK_MODE,
\t\t    vayu_hfi_session_scalar((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_PROPERTY_PARAM_WORK_MODE, VAYU_HFI_WORK_MODE_2))) {
\t\t\tvenus_session_close();
\t\t\treturn EIO;
\t\t}
\t}

\tif (!venus_buffer_requirements(req) ||
\t    !venus_input_and_output(req) ||
\t    !venus_internal_buffers(req) ||
\t    !venus_session_start()) {
\t\tbool fatal = g_hfi_fatal;
\t\tvenus_session_close();
\t\tif (fatal) {
\t\t\t__atomic_store_n(&g_vt_state, VAYU_VENUS_STATE_FAULT, __ATOMIC_RELEASE);
\t\t\treturn EIO;
\t\t}
\t\treturn ETIMEDOUT;
\t}

\tcfg->session_id = g_session;
\tcfg->out_min_buf_bytes = g_output_n > 0u ? g_output[0].bytes : 0u;
\tg_vt_cfg = *cfg;
\tg_vt_session_active = true;
\treturn 0;
}

static int
vt_process_frame_locked(struct vayu_venus_frame *f)
{
\tuint32_t packet_words = sizeof(g_packet) / 4u;
\tuint32_t timeout_ms, size = 0;
\tstruct venus_buffer *in_buf, *out_buf = NULL;
\tuint32_t hfi_flags = 0u;
\tint err;

\tif (vt_is_quiescing() ||
\t    __atomic_load_n(&g_vt_state, __ATOMIC_ACQUIRE) != VAYU_VENUS_STATE_READY) {
\t\treturn ENODEV;
\t}
\tif (!g_vt_session_active || !g_session_started || g_input_n == 0u || g_output_n == 0u) {
\t\treturn ENODEV;
\t}
\t/* F41_07_VENUS_VT_KEYFRAME */
\tif (vayu_venus_validate_frame(f, &g_vt_cfg, g_input[0].bytes, VAYU_VENUS_MAX_FRAME_BYTES) !=
\t    VAYU_VENUS_VAL_OK) {
\t\treturn EINVAL;
\t}

\ttimeout_ms = vayu_venus_clamp_timeout_ms(f->timeout_ms);
\tin_buf = &g_input[0];
\tf->out_bytes = 0u;
\tf->status = 0u;
\tf->picture_type = 0u;
\tf->out_width = g_vt_cfg.width;
\tf->out_height = g_vt_cfg.height;
\tg_vt_port_recfg = false;
\tg_vt_recfg_w = 0u;
\tg_vt_recfg_h = 0u;

\tif (f->in_bytes > 0u) {
\t\terr = copyin((user_addr_t)f->in_ptr, (void *)in_buf->kva, (size_t)f->in_bytes);
\t\tif (err != 0) {
\t\t\treturn err;
\t\t}
\t\tcache_clean(in_buf->kva, in_buf->bytes);
\t}
\tuint32_t in_flags = f->flags;
\tf->flags = 0u; /* F45-07: clear input request flags before writing output flags */
\tif ((in_flags & VAYU_VENUS_FRAME_EOS) != 0u) {
\t\thfi_flags |= VAYU_HFI_BUFFERFLAG_EOS;
\t}

\t/* F45-07: prime all g_output[] buffers once (or post-FLUSH), then re-queue only returned slot */
\tif (!g_vt_out_primed) {
\t\tfor (uint32_t oi = 0u; oi < g_output_n; oi++) {
\t\t\tif (!hfi_command("VT FILL_BUFFER_PRIME",
\t\t\t    vayu_hfi_session_fill_buffer((uint32_t *)g_packet, packet_words, g_session,
\t\t\t    0u, g_output[oi].iova, g_output[oi].bytes, oi), true)) {
\t\t\t\treturn EIO;
\t\t\t}
\t\t}
\t\tg_vt_out_primed = true;
\t\tg_vt_need_requeue = false;
\t} else if (g_vt_need_requeue && g_vt_requeue_idx < g_output_n) {
\t\tuint32_t ri = g_vt_requeue_idx;
\t\tif (!hfi_command("VT FILL_BUFFER",
\t\t    vayu_hfi_session_fill_buffer((uint32_t *)g_packet, packet_words, g_session,
\t\t    0u, g_output[ri].iova, g_output[ri].bytes, ri), true)) {
\t\t\treturn EIO;
\t\t}
\t\tg_vt_need_requeue = false;
\t}

\tif (g_vt_cfg.dir == VAYU_VENUS_DIR_ENC) {
\t\tif ((in_flags & VAYU_VENUS_FRAME_KEYFRAME) != 0u) {
\t\t\t/* HFI_PROPERTY_CONFIG_VENC_REQUEST_SYNC_FRAME (0x02006004u, zero payload words) */
\t\t\t(void)hfi_property("vt req_sync", 0x02006004u,
\t\t\t    vayu_hfi_session_property((uint32_t *)g_packet, packet_words, g_session,
\t\t\t    0x02006004u, NULL, 0u));
\t\t}
\t\tif (!hfi_command("VT EMPTY_BUFFER",
\t\t    vayu_hfi_session_empty_buffer((uint32_t *)g_packet, packet_words, g_session,
\t\t    in_buf->iova, in_buf->bytes, f->in_bytes, 0u), true)) {
\t\t\treturn EIO;
\t\t}
\t} else {
\t\tif (!hfi_command("VT EMPTY_BUFFER_COMP",
\t\t    vayu_hfi_session_empty_buffer_compressed((uint32_t *)g_packet, packet_words,
\t\t    g_session, f->pts_us, hfi_flags, 0u, in_buf->bytes, f->in_bytes, 0u,
\t\t    in_buf->iova), true)) {
\t\t\treturn EIO;
\t\t}
\t}

\tif (!hfi_wait(HFI_MSG_SESSION_FILL_BUFFER, timeout_ms, &size)) {
\t\tif (g_hfi_fatal || smmu_faults()) {
\t\t\t__atomic_store_n(&g_vt_state, VAYU_VENUS_STATE_FAULT, __ATOMIC_RELEASE);
\t\t\treturn EIO;
\t\t}
\t\treturn ETIMEDOUT;
\t}"""
        new_vt = """/* F46_08_VENUS_M2_VT_OPEN_AND_PROCESS */
/* Open an ENC or DEC session from validated struct vayu_venus_session_cfg; caller holds g_vt_lock. */
static int
vt_session_open_locked(struct vayu_venus_session_cfg *cfg)
{
\tstruct vayu_hfi_buffer_requirement req[VAYU_HFI_BUFFER_TYPE_MAX];
\tuint32_t packet_words = sizeof(g_packet) / 4u;
\tuint32_t size = 0, session = 0, error = ~0u, properties = 0;
\tuint32_t domain, codec, sid, pframes;

\tif (vt_is_quiescing() ||
\t    __atomic_load_n(&g_vt_state, __ATOMIC_ACQUIRE) != VAYU_VENUS_STATE_READY) {
\t\treturn ENODEV;
\t}
\tif (g_vt_session_active || g_session_open) {
\t\treturn EBUSY;
\t}
\tif (vayu_venus_validate_cfg(cfg, 1920u, 2400u) != VAYU_VENUS_VAL_OK ||
\t    (uint64_t)cfg->width * (uint64_t)cfg->height > (1080ull * 2400ull)) {
\t\treturn EINVAL;
\t}

\t/* Reclaim pool cleanly before every new session & reset FTB priming state. */
\tg_vt_out_primed = false;
\tg_vt_need_requeue = false;
\tg_vt_requeue_idx = 0u;
\tmemset(&g_vt_stage, 0, sizeof(g_vt_stage));
\tpool_reset();
\tg_hfi_fatal = false;
\tvayu_hfi_vpu5_diag_reset(&g_hfi_diag, VAYU_HFI_STAGE_SESSION_INIT);
\tmemset(req, 0, sizeof(req));

\tsid = g_vt_next_sid++;
\tif (sid == 0u) {
\t\tsid = g_vt_next_sid++;
\t}
\tg_session = sid;
\tdomain = vt_hfi_domain(cfg->dir);
\tcodec = vt_hfi_codec(cfg->codec);
\tg_codec = codec;
\tg_width = cfg->width;
\tg_height = cfg->height;
\tg_fps = cfg->fps;
\tg_bitrate = cfg->bitrate != 0u ? cfg->bitrate : 8000000u;

\tsize = vayu_hfi_vpu5_session_init((uint32_t *)g_packet, packet_words, g_session, domain, codec);
\tif (!hfi_command("VT SESSION_INIT", size, true) ||
\t    !hfi_wait(HFI_MSG_SYS_SESSION_INIT, 2000u, &size)) {
\t\tbool fault_core = vayu_hfi_vpu5_should_fault_core(&g_hfi_diag, smmu_faults());
\t\tsay("vayu-venus: vt: FAILED SESSION_INIT sid=%#x dom=%u codec=%#x stage=%s "
\t\t    "msg_hdr=%#x err=%#x(%s) data2=%#x core_fault=%u\\n",
\t\t    g_session, domain, codec, vayu_hfi_vpu5_stage_name(g_hfi_diag.stage),
\t\t    g_hfi_diag.msg_hdr, g_hfi_diag.error_type,
\t\t    vayu_hfi_vpu5_err_name(g_hfi_diag.error_type), g_hfi_diag.event_data2,
\t\t    fault_core ? 1u : 0u);
\t\tif (fault_core) {
\t\t\t__atomic_store_n(&g_vt_state, VAYU_VENUS_STATE_FAULT, __ATOMIC_RELEASE);
\t\t\treturn EIO;
\t\t}
\t\treturn g_hfi_fatal ? EIO : ETIMEDOUT;
\t}
\tif (!vayu_hfi_session_init_done((uint32_t *)g_packet, size, &session, &error, &properties) ||
\t    error != 0u || session != g_session) {
\t\tvayu_hfi_vpu5_record_msg_error(&g_hfi_diag, VAYU_HFI_STAGE_SESSION_INIT,
\t\t    ((const uint32_t *)g_packet)[1], size, session, error);
\t\tsay("vayu-venus: vt: FAILED SESSION_INIT_DONE sid=%#x got=%#x msg_hdr=%#x size=%u "
\t\t    "err=%#x(%s)\\n", g_session, session, ((const uint32_t *)g_packet)[1], size,
\t\t    error, vayu_hfi_vpu5_err_name(error));
\t\tif (vayu_hfi_vpu5_should_fault_core(&g_hfi_diag, smmu_faults())) {
\t\t\t__atomic_store_n(&g_vt_state, VAYU_VENUS_STATE_FAULT, __ATOMIC_RELEASE);
\t\t}
\t\treturn EIO;
\t}
\tg_session_open = true;

\tg_hfi_diag.stage = VAYU_HFI_STAGE_SET_PROPERTIES;
\tpframes = cfg->keyframe_interval > 1u ? cfg->keyframe_interval - 1u :
\t    (cfg->fps > 1u ? cfg->fps - 1u : 29u);

\tif (cfg->dir == VAYU_VENUS_DIR_ENC) {
\t\t/*
\t\t * Official SM8150 VPU5 (vayu-r-oss) encoder properties:
\t\t *   - NO 0x00001002 (UNCOMPRESSED_PLANE_ACTUAL_INFO)
\t\t *   - NO 0x02006007 (CONFIG_VENC_MAX_BITRATE)
\t\t *   - TARGET_BITRATE layer_id = 0xFF (MSM_VIDC_ALL_LAYER_ID)
\t\t *   - WORK_ROUTE = 2 + WORK_MODE = 2 + H.264/HEVC profile/level
\t\t */
\t\tif (!hfi_property("vt frame_size_out", VAYU_HFI_VPU5_PROP_PARAM_FRAME_SIZE,
\t\t    vayu_hfi_vpu5_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_BUF_OUTPUT, cfg->width, cfg->height)) ||
\t\t    !hfi_property("vt frame_size_in", VAYU_HFI_VPU5_PROP_PARAM_FRAME_SIZE,
\t\t    vayu_hfi_vpu5_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_BUF_INPUT, cfg->width, cfg->height)) ||
\t\t    !hfi_property("vt nv12", VAYU_HFI_VPU5_PROP_PARAM_UNCOMP_FMT_SELECT,
\t\t    vayu_hfi_vpu5_session_color_format((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_BUF_INPUT, VAYU_HFI_VPU5_COLOR_NV12)) ||
\t\t    !hfi_property("vt fps", VAYU_HFI_VPU5_PROP_CONFIG_FRAME_RATE,
\t\t    vayu_hfi_vpu5_session_frame_rate((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_BUF_OUTPUT, cfg->fps)) ||
\t\t    !hfi_property("vt profile_level", VAYU_HFI_VPU5_PROP_PARAM_PROFILE_LEVEL_CURRENT,
\t\t    vayu_hfi_vpu5_session_profile_level((uint32_t *)g_packet, packet_words, g_session,
\t\t    codec)) ||
\t\t    !hfi_property("vt rc", VAYU_HFI_VPU5_PROP_PARAM_VENC_RATE_CONTROL,
\t\t    vayu_hfi_vpu5_session_rate_control((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_RC_VBR_CFR)) ||
\t\t    !hfi_property("vt bitrate", VAYU_HFI_VPU5_PROP_CONFIG_VENC_TARGET_BITRATE,
\t\t    vayu_hfi_vpu5_session_target_bitrate((uint32_t *)g_packet, packet_words, g_session,
\t\t    g_bitrate)) ||
\t\t    !hfi_property("vt idr_period", VAYU_HFI_VPU5_PROP_CONFIG_VENC_IDR_PERIOD,
\t\t    vayu_hfi_vpu5_session_idr_period((uint32_t *)g_packet, packet_words, g_session, 1u)) ||
\t\t    !hfi_property("vt intra_period", VAYU_HFI_VPU5_PROP_CONFIG_VENC_INTRA_PERIOD,
\t\t    vayu_hfi_vpu5_session_intra_period((uint32_t *)g_packet, packet_words, g_session,
\t\t    pframes, 0u)) ||
\t\t    !hfi_property("vt sync_hdr", VAYU_HFI_VPU5_PROP_CONFIG_VENC_SYNC_SEQ_HDR,
\t\t    vayu_hfi_vpu5_session_sync_hdr((uint32_t *)g_packet, packet_words, g_session, 1u)) ||
\t\t    !hfi_property("vt work_route", VAYU_HFI_VPU5_PROP_PARAM_WORK_ROUTE,
\t\t    vayu_hfi_vpu5_session_work_route((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_WORK_ROUTE_2)) ||
\t\t    !hfi_property("vt work_mode", VAYU_HFI_VPU5_PROP_PARAM_WORK_MODE,
\t\t    vayu_hfi_vpu5_session_work_mode((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_WORK_MODE_2))) {
\t\t\tvenus_session_close();
\t\t\treturn EIO;
\t\t}
\t} else {
\t\t/* Decoder Phase 1: force linear NV12 output (no UBWC). */
\t\tuint32_t dec_wm = ((uint64_t)cfg->width * (uint64_t)cfg->height <= (1280ull * 720ull)) ?
\t\t    VAYU_HFI_VPU5_WORK_MODE_1 : VAYU_HFI_VPU5_WORK_MODE_2;
\t\tif (!hfi_property("vt dec_size_in", VAYU_HFI_VPU5_PROP_PARAM_FRAME_SIZE,
\t\t    vayu_hfi_vpu5_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_BUF_INPUT, cfg->width, cfg->height)) ||
\t\t    !hfi_property("vt dec_size_out", VAYU_HFI_VPU5_PROP_PARAM_FRAME_SIZE,
\t\t    vayu_hfi_vpu5_session_frame_size((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_BUF_OUTPUT, cfg->width, cfg->height)) ||
\t\t    !hfi_property("vt dec_nv12", VAYU_HFI_VPU5_PROP_PARAM_UNCOMP_FMT_SELECT,
\t\t    vayu_hfi_vpu5_session_color_format((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_BUF_OUTPUT, VAYU_HFI_VPU5_COLOR_NV12)) ||
\t\t    !hfi_property("vt dec_work_route", VAYU_HFI_VPU5_PROP_PARAM_WORK_ROUTE,
\t\t    vayu_hfi_vpu5_session_work_route((uint32_t *)g_packet, packet_words, g_session,
\t\t    VAYU_HFI_VPU5_WORK_ROUTE_2)) ||
\t\t    !hfi_property("vt dec_work_mode", VAYU_HFI_VPU5_PROP_PARAM_WORK_MODE,
\t\t    vayu_hfi_vpu5_session_work_mode((uint32_t *)g_packet, packet_words, g_session,
\t\t    dec_wm))) {
\t\t\tvenus_session_close();
\t\t\treturn EIO;
\t\t}
\t}

\tif (!venus_buffer_requirements(req) ||
\t    !venus_input_and_output(req) ||
\t    !venus_internal_buffers(req) ||
\t    !venus_session_start()) {
\t\tbool fault_core = vayu_hfi_vpu5_should_fault_core(&g_hfi_diag, smmu_faults());
\t\tbool sess_err = g_hfi_diag.sess_error || g_hfi_fatal;
\t\tsay("vayu-venus: vt: FAILED SESSION_OPEN sid=%#x %ux%u codec=%#x stage=%s "
\t\t    "msg_hdr=%#x err=%#x(%s) data2=%#x core_fault=%u\\n",
\t\t    g_session, cfg->width, cfg->height, codec,
\t\t    vayu_hfi_vpu5_stage_name(g_hfi_diag.stage), g_hfi_diag.msg_hdr,
\t\t    g_hfi_diag.error_type, vayu_hfi_vpu5_err_name(g_hfi_diag.error_type),
\t\t    g_hfi_diag.event_data2, fault_core ? 1u : 0u);
\t\tvenus_session_close();
\t\tif (fault_core) {
\t\t\t__atomic_store_n(&g_vt_state, VAYU_VENUS_STATE_FAULT, __ATOMIC_RELEASE);
\t\t\treturn EIO;
\t\t}
\t\t/* Session-scoped error: Venus core remains READY for subsequent sessions! */
\t\treturn sess_err ? EIO : ETIMEDOUT;
\t}

\t/* Reserve one reusable NV12 staging slice from pool for packed -> 128x32 repack. */
\tif (cfg->dir == VAYU_VENUS_DIR_ENC && g_vpu5_m2 != 0u && g_input_n > 0u) {
\t\tif (!pool_take(g_input[0].bytes, 4096u, &g_vt_stage.iova, &g_vt_stage.kva)) {
\t\t\tvenus_session_close();
\t\t\treturn ENOMEM;
\t\t}
\t\tg_vt_stage.bytes = g_input[0].bytes;
\t}

\tcfg->session_id = g_session;
\tcfg->out_min_buf_bytes = g_output_n > 0u ? g_output[0].bytes : 0u;
\tg_vt_cfg = *cfg;
\tg_vt_session_active = true;
\treturn 0;
}

static int
vt_process_frame_locked(struct vayu_venus_frame *f)
{
\tuint32_t packet_words = sizeof(g_packet) / 4u;
\tuint32_t timeout_ms, size = 0;
\tstruct venus_buffer *in_buf, *out_buf = NULL;
\tuint32_t hfi_flags = 0u, etb_filled_len;
\tint err;

\tif (vt_is_quiescing() ||
\t    __atomic_load_n(&g_vt_state, __ATOMIC_ACQUIRE) != VAYU_VENUS_STATE_READY) {
\t\treturn ENODEV;
\t}
\tif (!g_vt_session_active || !g_session_started || g_input_n == 0u || g_output_n == 0u) {
\t\treturn ENODEV;
\t}
\t/* F41_07_VENUS_VT_KEYFRAME */
\tif (vayu_venus_validate_frame(f, &g_vt_cfg, g_input[0].bytes, VAYU_VENUS_MAX_FRAME_BYTES) !=
\t    VAYU_VENUS_VAL_OK) {
\t\treturn EINVAL;
\t}

\ttimeout_ms = vayu_venus_clamp_timeout_ms(f->timeout_ms);
\tin_buf = &g_input[0];
\tf->out_bytes = 0u;
\tf->status = 0u;
\tf->picture_type = 0u;
\tf->out_width = g_vt_cfg.width;
\tf->out_height = g_vt_cfg.height;
\tg_vt_port_recfg = false;
\tg_vt_recfg_w = 0u;
\tg_vt_recfg_h = 0u;
\tg_hfi_fatal = false;
\tvayu_hfi_vpu5_diag_reset(&g_hfi_diag, VAYU_HFI_STAGE_ETB);
\tetb_filled_len = f->in_bytes;

\tif (f->in_bytes > 0u) {
\t\tif (g_vt_cfg.dir == VAYU_VENUS_DIR_ENC && g_vpu5_m2 != 0u && g_nv12_geom.total_bytes != 0u) {
\t\t\tuint32_t src_sy = f->in_stride_y != 0u ? f->in_stride_y :
\t\t\t    (g_vt_cfg.stride_y != 0u ? g_vt_cfg.stride_y : g_vt_cfg.width);
\t\t\tuint32_t src_suv = g_vt_cfg.stride_uv != 0u ? g_vt_cfg.stride_uv : src_sy;
\t\t\tuint32_t src_sc = g_vt_cfg.scanlines != 0u ? g_vt_cfg.scanlines : g_vt_cfg.height;

\t\t\tif (vayu_venus_vpu5_nv12_is_direct(src_sy, src_suv, src_sc, &g_nv12_geom) &&
\t\t\t    f->in_bytes >= g_nv12_geom.total_bytes) {
\t\t\t\terr = copyin((user_addr_t)f->in_ptr, (void *)in_buf->kva, (size_t)f->in_bytes);
\t\t\t\tif (err != 0) {
\t\t\t\t\treturn err;
\t\t\t\t}
\t\t\t\tetb_filled_len = g_nv12_geom.total_bytes;
\t\t\t} else {
\t\t\t\tif (g_vt_stage.kva == 0 || f->in_bytes > g_vt_stage.bytes) {
\t\t\t\t\treturn EINVAL;
\t\t\t\t}
\t\t\t\terr = copyin((user_addr_t)f->in_ptr, (void *)g_vt_stage.kva, (size_t)f->in_bytes);
\t\t\t\tif (err != 0) {
\t\t\t\t\treturn err;
\t\t\t\t}
\t\t\t\tif (!vayu_venus_vpu5_repack_nv12((uint8_t *)in_buf->kva, in_buf->bytes,
\t\t\t\t    (const uint8_t *)g_vt_stage.kva, f->in_bytes,
\t\t\t\t    src_sy, src_suv, src_sc, &g_nv12_geom)) {
\t\t\t\t\treturn EINVAL;
\t\t\t\t}
\t\t\t\tetb_filled_len = g_nv12_geom.total_bytes;
\t\t\t}
\t\t\tcache_clean(in_buf->kva, in_buf->bytes);
\t\t} else {
\t\t\terr = copyin((user_addr_t)f->in_ptr, (void *)in_buf->kva, (size_t)f->in_bytes);
\t\t\tif (err != 0) {
\t\t\t\treturn err;
\t\t\t}
\t\t\tcache_clean(in_buf->kva, in_buf->bytes);
\t\t}
\t}
\tuint32_t in_flags = f->flags;
\tf->flags = 0u; /* F45-07: clear input request flags before writing output flags */
\tif ((in_flags & VAYU_VENUS_FRAME_EOS) != 0u) {
\t\thfi_flags |= VAYU_HFI_BUFFERFLAG_EOS;
\t}

\t/* F45-07: prime all g_output[] buffers once (or post-FLUSH), then re-queue only returned slot */
\tg_hfi_diag.stage = VAYU_HFI_STAGE_FTB;
\tif (!g_vt_out_primed) {
\t\tfor (uint32_t oi = 0u; oi < g_output_n; oi++) {
\t\t\tif (!hfi_command("VT FILL_BUFFER_PRIME",
\t\t\t    vayu_hfi_vpu5_session_ftb((uint32_t *)g_packet, packet_words, g_session,
\t\t\t    0u, g_output[oi].iova, g_output[oi].bytes, oi), true)) {
\t\t\t\treturn EIO;
\t\t\t}
\t\t}
\t\tg_vt_out_primed = true;
\t\tg_vt_need_requeue = false;
\t} else if (g_vt_need_requeue && g_vt_requeue_idx < g_output_n) {
\t\tuint32_t ri = g_vt_requeue_idx;
\t\tif (!hfi_command("VT FILL_BUFFER",
\t\t    vayu_hfi_vpu5_session_ftb((uint32_t *)g_packet, packet_words, g_session,
\t\t    0u, g_output[ri].iova, g_output[ri].bytes, ri), true)) {
\t\t\treturn EIO;
\t\t}
\t\tg_vt_need_requeue = false;
\t}

\tg_hfi_diag.stage = VAYU_HFI_STAGE_ETB;
\tif (g_vt_cfg.dir == VAYU_VENUS_DIR_ENC) {
\t\tif ((in_flags & VAYU_VENUS_FRAME_KEYFRAME) != 0u) {
\t\t\t(void)hfi_property("vt req_sync", VAYU_HFI_VPU5_PROP_CONFIG_VENC_REQ_SYNC_FRAME,
\t\t\t    vayu_hfi_vpu5_session_request_sync_frame((uint32_t *)g_packet, packet_words, g_session));
\t\t}
\t\tif (!hfi_command("VT EMPTY_BUFFER",
\t\t    vayu_hfi_vpu5_session_etb_uncompressed((uint32_t *)g_packet, packet_words, g_session,
\t\t    f->pts_us, hfi_flags, in_buf->bytes, etb_filled_len, 0u, g_session_frames, in_buf->iova),
\t\t    true)) {
\t\t\treturn EIO;
\t\t}
\t} else {
\t\tif (!hfi_command("VT EMPTY_BUFFER_COMP",
\t\t    vayu_hfi_vpu5_session_etb_compressed((uint32_t *)g_packet, packet_words,
\t\t    g_session, f->pts_us, hfi_flags, 0u, in_buf->bytes, f->in_bytes, g_session_frames,
\t\t    in_buf->iova), true)) {
\t\t\treturn EIO;
\t\t}
\t}

\tg_hfi_diag.stage = VAYU_HFI_STAGE_FBD;
\tif (!hfi_wait(HFI_MSG_SESSION_FILL_BUFFER, timeout_ms, &size)) {
\t\tbool fault_core = vayu_hfi_vpu5_should_fault_core(&g_hfi_diag, smmu_faults());
\t\tf->status = g_hfi_diag.error_type;
\t\tsay("vayu-venus: vt: FAILED FBD wait sid=%#x msg_hdr=%#x err=%#x(%s) core_fault=%u\\n",
\t\t    g_session, g_hfi_diag.msg_hdr, g_hfi_diag.error_type,
\t\t    vayu_hfi_vpu5_err_name(g_hfi_diag.error_type), fault_core ? 1u : 0u);
\t\tif (fault_core) {
\t\t\t__atomic_store_n(&g_vt_state, VAYU_VENUS_STATE_FAULT, __ATOMIC_RELEASE);
\t\t\treturn EIO;
\t\t}
\t\treturn g_hfi_fatal ? EIO : ETIMEDOUT;
\t}"""
        text, st = apply_hunk(text, "10_vt_open_and_process", "F46_08_VENUS_M2_VT_OPEN_AND_PROCESS", old_vt, new_vt)
        logs.append(st)

        # 11. VAYU_VENUS_IOC_RESET: replace broken SYS_PING with SYS_GET_PROPERTY(IMAGE_VERSION)
        old_rst = """\t\tif (!hfi_command("VT PING",
\t\t    vayu_hfi_sys_ping((uint32_t *)g_packet, sizeof(g_packet) / 4u, HFI_PING_COOKIE),
\t\t    true) || !hfi_wait(HFI_MSG_SYS_PING_ACK, 500u, &sz)) {
\t\t\t__atomic_store_n(&g_vt_state, VAYU_VENUS_STATE_FAULT, __ATOMIC_RELEASE);
\t\t\terr = EIO;
\t\t\tbreak;
\t\t}"""
        new_rst = """\t\t/* F46_08_VENUS_M2_RESET_IMGVER: IR.1.2 firmware rejects SYS_PING; probe IMAGE_VERSION instead */
\t\tvayu_hfi_vpu5_diag_reset(&g_hfi_diag, VAYU_HFI_STAGE_RESET);
\t\tif (!hfi_command("VT RESET IMAGE_VERSION",
\t\t    vayu_hfi_sys_get_image_version((uint32_t *)g_packet, sizeof(g_packet) / 4u),
\t\t    true) || !hfi_wait(HFI_MSG_SYS_PROPERTY_INFO, 500u, &sz)) {
\t\t\t__atomic_store_n(&g_vt_state, VAYU_VENUS_STATE_FAULT, __ATOMIC_RELEASE);
\t\t\terr = EIO;
\t\t\tbreak;
\t\t}"""
        text, st = apply_hunk(text, "11_vt_ioc_reset", "F46_08_VENUS_M2_RESET_IMGVER", old_rst, new_rst)
        logs.append(st)

        # 12. Boot-arg vayu_venus_vpu5_m2 (i27)
        old_arg = """\t/* F44_01_VENUS_NC_BOOTARG */
\tPE_parse_boot_argn("vayu_venus_nc", &g_nc_req, sizeof(g_nc_req));
\tsay("vayu-venus: vayu_venus27=%u real=%u hfi=%u nc=%u wait=%u secs=%u rails=%u level=%u rate=%u xo=%u gdsc=%#x debug=%#x "
\t    "bcm=%u pwr=%u memprot=%u regs=%u voted=%u\\n",
\t    g_level, g_real, g_hfi, g_nc_req, g_wait_ms, g_secs, g_rails, g_rail_level, g_rate_mhz, g_xo, g_gdsc_mask, g_debug,
\t    g_bcm, g_pwr, g_memprot, g_regs, g_voted);"""
        new_arg = """\t/* F44_01_VENUS_NC_BOOTARG + F46_08_VENUS_M2_BOOTARG */
\tPE_parse_boot_argn("vayu_venus_nc", &g_nc_req, sizeof(g_nc_req));
\tPE_parse_boot_argn("vayu_venus_vpu5_m2", &g_vpu5_m2, sizeof(g_vpu5_m2));
\tsay("vayu-venus: vayu_venus27=%u real=%u hfi=%u nc=%u vpu5_m2=%u wait=%u secs=%u rails=%u level=%u rate=%u xo=%u gdsc=%#x debug=%#x "
\t    "bcm=%u pwr=%u memprot=%u regs=%u voted=%u\\n",
\t    g_level, g_real, g_hfi, g_nc_req, g_vpu5_m2, g_wait_ms, g_secs, g_rails, g_rail_level, g_rate_mhz, g_xo, g_gdsc_mask, g_debug,
\t    g_bcm, g_pwr, g_memprot, g_regs, g_voted);"""
        text, st = apply_hunk(text, "12_bootarg_i27", "F46_08_VENUS_M2_BOOTARG", old_arg, new_arg)
        logs.append(st)
    else:
        # 9. Boot-arg vayu_venus_vpu5_m2 (xnu-8796 i16/mac13)
        old_arg = """\tsay("vayu-venus: vayu_venus=%u wait=%u secs=%u rails=%u level=%u rate=%u xo=%u gdsc=%#x debug=%#x bcm=%u "
\t    "pwr=%u voted=%u imask=%#x%s wcomb=%u memprot=%u regs=%u\\n",
\t    g_level, g_wait_ms, g_secs, g_rails, g_rail_level, g_rate_mhz, g_xo, g_gdsc_mask, g_debug, g_bcm,
\t    g_pwr, g_voted, g_intr_mask, g_intr_mask_override ? "(override)" : "(vpu5)",
\t    g_wcomb, g_memprot, g_regs);"""
        new_arg = """\t/* F46_08_VENUS_M2_BOOTARG */
\tPE_parse_boot_argn("vayu_venus_vpu5_m2", &g_vpu5_m2, sizeof(g_vpu5_m2));
\tsay("vayu-venus: vayu_venus=%u vpu5_m2=%u wait=%u secs=%u rails=%u level=%u rate=%u xo=%u gdsc=%#x debug=%#x bcm=%u "
\t    "pwr=%u voted=%u imask=%#x%s wcomb=%u memprot=%u regs=%u\\n",
\t    g_level, g_vpu5_m2, g_wait_ms, g_secs, g_rails, g_rail_level, g_rate_mhz, g_xo, g_gdsc_mask, g_debug, g_bcm,
\t    g_pwr, g_voted, g_intr_mask, g_intr_mask_override ? "(override)" : "(vpu5)",
\t    g_wcomb, g_memprot, g_regs);"""
        text, st = apply_hunk(text, "09_bootarg_xnu8796", "F46_08_VENUS_M2_BOOTARG", old_arg, new_arg)
        logs.append(st)

    return text, logs


def patch_userland_ctl(text: str) -> tuple[str, list[str]]:
    logs = []
    marker = "F46_08_CTL_OPEN_DIAG"
    if marker in text:
        return text, [f"ALREADY_APPLIED:userland_ctl_diag"]
    # Support both post-F45-07 and stock f40 venus_vt_ctl.c
    old_f45 = """\tif (ioctl(fd, (unsigned long)VAYU_VENUS_IOC_SESSION_OPEN, &cfg) != 0) {
\t\tfprintf(stderr, "venus_vt_ctl: SESSION_OPEN[%u] failed: %s\\n", session_idx, strerror(errno));"""
    new_f45 = """\t/* F46_08_CTL_OPEN_DIAG */
\tif (ioctl(fd, (unsigned long)VAYU_VENUS_IOC_SESSION_OPEN, &cfg) != 0) {
\t\tint open_err = errno;
\t\tstruct vayu_venus_caps post_caps;
\t\tmemset(&post_caps, 0, sizeof(post_caps));
\t\t(void)ioctl(fd, (unsigned long)VAYU_VENUS_IOC_GET_CAPS, &post_caps);
\t\tfprintf(stderr, "venus_vt_ctl: SESSION_OPEN[%u] failed: %s (errno=%d, state=%u, smmu_faults=%u)\\n",
\t\t    session_idx, strerror(open_err), open_err, post_caps.state, post_caps.smmu_faults);
\t\terrno = open_err;"""
    if old_f45 in text:
        text, st = apply_hunk(text, "userland_ctl_diag_f45", marker, old_f45, new_f45)
        logs.append(st)
        return text, logs

    old_f40 = """\tif (ioctl(fd, (unsigned long)VAYU_VENUS_IOC_SESSION_OPEN, &cfg) != 0) {
\t\tfprintf(stderr, "venus_vt_ctl: SESSION_OPEN failed: %s\\n", strerror(errno));"""
    new_f40 = """\t/* F46_08_CTL_OPEN_DIAG */
\tif (ioctl(fd, (unsigned long)VAYU_VENUS_IOC_SESSION_OPEN, &cfg) != 0) {
\t\tint open_err = errno;
\t\tstruct vayu_venus_caps post_caps;
\t\tmemset(&post_caps, 0, sizeof(post_caps));
\t\t(void)ioctl(fd, (unsigned long)VAYU_VENUS_IOC_GET_CAPS, &post_caps);
\t\tfprintf(stderr, "venus_vt_ctl: SESSION_OPEN failed: %s (errno=%d, state=%u, smmu_faults=%u)\\n",
\t\t    strerror(open_err), open_err, post_caps.state, post_caps.smmu_faults);
\t\terrno = open_err;"""
    text, st = apply_hunk(text, "userland_ctl_diag_f40", marker, old_f40, new_f40)
    logs.append(st)
    return text, logs


def verify_and_write(path: str, patch_fn, label: str, apply_mode: bool) -> list[str]:
    orig = open(path, "r", encoding="utf-8").read()
    check_c_delimiters(orig, f"{label}:orig")
    p1, logs1 = patch_fn(orig)
    check_c_delimiters(p1, f"{label}:pass1")
    p2, logs2 = patch_fn(p1)
    if p2 != p1:
        raise RuntimeError(f"{label}: pass 2 NOT byte-identical to pass 1!")
    for st in logs2:
        if not st.startswith("ALREADY_APPLIED:"):
            raise RuntimeError(f"{label}: pass 2 not idempotent: {st}")
    if apply_mode:
        tmp = path + ".f46_08.tmp"
        with open(tmp, "w", encoding="utf-8") as fp:
            fp.write(p1)
        os.replace(tmp, path)
    return logs1


def run_tree(tree_dir: str, is_i27: bool, apply_mode: bool) -> None:
    tag = "vayu-shared(i27)" if is_i27 else "xnu8796(i16/mac13)"
    venus_c = os.path.join(tree_dir, "bsd", "dev", "vayu_venus.c")
    logic_dst = os.path.join(tree_dir, "bsd", "sys", "vayu_venus_m2_f46_logic.h")
    if not os.path.isfile(venus_c):
        raise RuntimeError(f"{tag}: missing {venus_c}")
    if not os.path.isfile(LOGIC_H_SRC):
        raise RuntimeError(f"missing {LOGIC_H_SRC}")

    logic_text = open(LOGIC_H_SRC, "r", encoding="utf-8").read()
    check_c_delimiters(logic_text, "vayu_venus_m2_f46_logic.h")
    if apply_mode:
        os.makedirs(os.path.dirname(logic_dst), exist_ok=True)
        shutil.copy2(LOGIC_H_SRC, logic_dst)

    logs = verify_and_write(venus_c, lambda s: patch_vayu_venus_c(s, is_i27), f"{tag}:vayu_venus.c", apply_mode)
    print(f"[{tag}] bsd/dev/vayu_venus.c: {len(logs)} hunks OK ({'APPLIED' if apply_mode else 'CHECK_OK'})")
    for ln in logs:
        print(f"    {ln}")

    if is_i27:
        hfi_ext = os.path.join(tree_dir, "bsd", "sys", "vayu_venus_hfi_ext.h")
        if not os.path.isfile(hfi_ext):
            raise RuntimeError(f"{tag}: missing {hfi_ext}")
        logs_ext = verify_and_write(hfi_ext, patch_hfi_ext_h, f"{tag}:vayu_venus_hfi_ext.h", apply_mode)
        print(f"[{tag}] bsd/sys/vayu_venus_hfi_ext.h: {len(logs_ext)} hunks OK ({'APPLIED' if apply_mode else 'CHECK_OK'})")
        for ln in logs_ext:
            print(f"    {ln}")


def run_self_test(args) -> int:
    with tempfile.TemporaryDirectory(prefix="f46_08_selftest_") as td:
        if args.vayu_shared:
            dst = os.path.join(td, "i27")
            os.makedirs(os.path.join(dst, "bsd", "dev"), exist_ok=True)
            os.makedirs(os.path.join(dst, "bsd", "sys"), exist_ok=True)
            shutil.copy2(os.path.join(args.vayu_shared, "bsd/dev/vayu_venus.c"), os.path.join(dst, "bsd/dev/vayu_venus.c"))
            shutil.copy2(os.path.join(args.vayu_shared, "bsd/sys/vayu_venus_hfi_ext.h"), os.path.join(dst, "bsd/sys/vayu_venus_hfi_ext.h"))
            run_tree(dst, True, True)
            run_tree(dst, True, True)  # explicit pass 2 on disk
        if args.xnu8796:
            dst = os.path.join(td, "xnu8796")
            os.makedirs(os.path.join(dst, "bsd", "dev"), exist_ok=True)
            os.makedirs(os.path.join(dst, "bsd", "sys"), exist_ok=True)
            shutil.copy2(os.path.join(args.xnu8796, "bsd/dev/vayu_venus.c"), os.path.join(dst, "bsd/dev/vayu_venus.c"))
            run_tree(dst, False, True)
            run_tree(dst, False, True)
        if args.userland:
            dst_u = os.path.join(td, "venus_vt_ctl.c")
            shutil.copy2(args.userland, dst_u)
            verify_and_write(dst_u, patch_userland_ctl, "userland:venus_vt_ctl.c", True)
            verify_and_write(dst_u, patch_userland_ctl, "userland:venus_vt_ctl.c", True)
            print("[userland] venus_vt_ctl.c: 2-pass self-test OK")
    print("SELF-TEST PASS")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="F46-08 SM8150 Venus VPU5 M2 HW Encode Patcher")
    ap.add_argument("--vayu-shared", help="Path to XNU-12377 vayu-shared tree")
    ap.add_argument("--xnu8796", help="Path to XNU-8796 (i16-f12 / mac-f12) tree")
    ap.add_argument("--userland", help="Optional path to venus_vt_ctl.c")
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true", help="Read-only anchor + 2-pass + delimiter check")
    mode.add_argument("--apply", action="store_true", help="Apply patches to target tree(s)")
    mode.add_argument("--self-test", action="store_true", help="Run 2-pass self-test on temp copies")
    args = ap.parse_args()

    if not (args.vayu_shared or args.xnu8796 or args.userland):
        ap.error("Specify at least one of --vayu-shared, --xnu8796, or --userland")

    if args.self_test:
        return run_self_test(args)

    if args.vayu_shared:
        run_tree(args.vayu_shared, True, args.apply)
    if args.xnu8796:
        run_tree(args.xnu8796, False, args.apply)
    if args.userland:
        logs = verify_and_write(args.userland, patch_userland_ctl, "userland:venus_vt_ctl.c", args.apply)
        print(f"[userland] {args.userland}: {len(logs)} hunks OK ({'APPLIED' if args.apply else 'CHECK_OK'})")
        for ln in logs:
            print(f"    {ln}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
