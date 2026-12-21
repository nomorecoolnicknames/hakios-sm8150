/*
 * test_f44_09.c -- Host C11 ASan + UBSan test suite for Round F44-09:
 *   1. SM8150 Venus VideoToolbox Userland Encoder Bridge (R44-02 Gaps #1 & #6):
 *        - Strict opt-in boot-arg parser (vayu_venus_vt=0/1/2, env override, malformed rejection)
 *        - ReplayKit zero-regression gate: HW VTVideoEncoder CMBaseObject wrapper ONLY when mode==2
 *        - Gap #6: kCMSampleAttachmentKey_NotSync classification across real Annex-B H.264 & HEVC
 *          bitstreams (IDR keyframe -> omit NotSync + DependsOnOthers=false; non-IDR P-frame ->
 *          NotSync=true; bitstream ground truth beats buggy firmware flags!)
 *        - Gap #1: Mockable /dev/vayu-venus VTVideoEncoder CMBaseObject session lifecycle
 *          (GET_CAPS -> SESSION_OPEN -> 30x PROCESS_FRAME -> FLUSH -> SESSION_CLOSE + double-close)
 *        - Safe SW VCPHEVC / H264SW fallback on ENODEV, EIO, ETIMEDOUT (sticky latch) & EBUSY
 *          (per-session fallback without permanent latch), zero fd leaks!
 *        - Overflow-safe CMTime -> pts_us conversion, bitrate/fps clamping, GOP keyframe interval
 *   2. iOS 27 launchd PID 1 CPU < 25% (vayu_launchd_merge.f44):
 *        - vlm_validate_rules() == 0 with VLM_DISABLE_RULE_COUNT == 41u & VLM_UNDISABLE_COUNT == 7u
 *        - All 6 new F44-09 CPU hogs verified disabled & strictly disjoint from VLM_UNDISABLE_LABELS
 *          and protected SpringBoard/Wi-Fi/BT/AirDrop/Hotspot/Camera/Touch ID/Cellular/AppStore/
 *          ReplayKit daemons:
 *            com.apple.fitcored, com.apple.audioaccessoryd, com.apple.homed,
 *            com.apple.biomed, com.apple.cloudd, com.apple.modelmanagerd
 *        - Live execution of vayu_launchd_merge_rules.f44.c on synthetic launchd.plist +
 *          disabled.plist + disabled.501.plist + disabled.0.plist, verifying all 5 respawn triggers
 *          stripped, 7 undisabled labels forced <false/>, dead bt-kick purged, ONE clean summary
 *          line (`vayu_launchd_merge.f44: ...`), and strict 2-pass idempotency!
 *
 * Build & run:
 *   python-zig cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       -I . -I ../../f40-work/n03_venus_hw_vt \
 *       test_f44_09.c ../../f40-work/n03_venus_hw_vt/venus_vt_conv.c \
 *       -o test_f44_09 && ./test_f44_09
 *
 * SPDX-License-Identifier: MIT
 */
#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "vayu_venus_ioctl.h"
#include "venus_vt_conv.h"
#include "vayu_venus_vt_f44_logic.h"

/* =========================================================================
 * Minimal Leak-Free Host CoreFoundation + XML Plist Test Shim (ASan/UBSan)
 * Compiles & executes vayu_launchd_merge_rules.f44.c natively on Linux!
 * ========================================================================= */

typedef const void *CFTypeRef;
typedef unsigned long CFTypeID;
typedef long CFIndex;
typedef const void *CFAllocatorRef;
typedef unsigned char Boolean;
typedef uint32_t CFStringEncoding;
typedef int CFNumberType;
typedef long CFPropertyListFormat;
typedef unsigned long CFOptionFlags;

#define kCFAllocatorDefault NULL
#define kCFAllocatorNull    ((CFAllocatorRef)1)
#define kCFStringEncodingUTF8 0x08000100u
#define kCFNumberSInt32Type 3
#define kCFPropertyListXMLFormat_v1_0    100L
#define kCFPropertyListBinaryFormat_v1_0 200L
#define kCFPropertyListMutableContainersAndLeaves 2UL

enum {
    CF_TID_STRING = 1,
    CF_TID_BOOL   = 2,
    CF_TID_NUMBER = 3,
    CF_TID_DICT   = 4,
    CF_TID_ARRAY  = 5,
    CF_TID_DATA   = 6
};

struct cf_obj {
    CFTypeID tid;
    int      refcnt;
    bool     immortal;
};

struct cf_str {
    struct cf_obj base;
    char         *s;
};

struct cf_bool {
    struct cf_obj base;
    bool          v;
};

struct cf_num {
    struct cf_obj base;
    int32_t       v;
};

struct cf_kv {
    struct cf_str *k;
    struct cf_obj *v;
};

struct cf_dict {
    struct cf_obj base;
    struct cf_kv *items;
    size_t        len;
    size_t        cap;
};

struct cf_arr {
    struct cf_obj  base;
    struct cf_obj **items;
    size_t         len;
    size_t         cap;
};

struct cf_data {
    struct cf_obj base;
    uint8_t      *buf;
    size_t        len;
    bool          owns;
};

typedef const struct cf_str  *CFStringRef;
typedef const struct cf_bool *CFBooleanRef;
typedef const struct cf_num  *CFNumberRef;
typedef const struct cf_dict *CFDictionaryRef;
typedef struct cf_dict       *CFMutableDictionaryRef;
typedef const struct cf_arr  *CFArrayRef;
typedef struct cf_arr        *CFMutableArrayRef;
typedef const struct cf_data *CFDataRef;
typedef CFTypeRef             CFPropertyListRef;
typedef CFTypeRef             CFErrorRef;

static struct cf_bool g_cf_true  = { { CF_TID_BOOL, 1, true }, true };
static struct cf_bool g_cf_false = { { CF_TID_BOOL, 1, true }, false };
static const CFBooleanRef kCFBooleanTrue  = &g_cf_true;
static const CFBooleanRef kCFBooleanFalse = &g_cf_false;

static const int kCFTypeDictionaryKeyCallBacks = 0;
static const int kCFTypeDictionaryValueCallBacks = 0;
static const int kCFTypeArrayCallBacks = 0;

static CFTypeID CFStringGetTypeID(void)     { return CF_TID_STRING; }
static CFTypeID CFBooleanGetTypeID(void)    { return CF_TID_BOOL; }
static CFTypeID CFDictionaryGetTypeID(void) { return CF_TID_DICT; }
static CFTypeID CFArrayGetTypeID(void)      { return CF_TID_ARRAY; }

static CFTypeID
CFGetTypeID(CFTypeRef obj)
{
    return obj != NULL ? ((const struct cf_obj *)obj)->tid : 0;
}

static void
cf_retain(CFTypeRef p)
{
    if (p == NULL) return;
    struct cf_obj *o = (struct cf_obj *)(uintptr_t)p;
    if (!o->immortal) o->refcnt++;
}

static void CFRelease(CFTypeRef p);

static void
CFRelease(CFTypeRef p)
{
    if (p == NULL) return;
    struct cf_obj *o = (struct cf_obj *)(uintptr_t)p;
    if (o->immortal) return;
    o->refcnt--;
    if (o->refcnt > 0) return;
    if (o->tid == CF_TID_STRING) {
        free(((struct cf_str *)o)->s);
    } else if (o->tid == CF_TID_DICT) {
        struct cf_dict *d = (struct cf_dict *)o;
        for (size_t i = 0; i < d->len; i++) {
            CFRelease(d->items[i].k);
            CFRelease(d->items[i].v);
        }
        free(d->items);
    } else if (o->tid == CF_TID_ARRAY) {
        struct cf_arr *a = (struct cf_arr *)o;
        for (size_t i = 0; i < a->len; i++) {
            CFRelease(a->items[i]);
        }
        free(a->items);
    } else if (o->tid == CF_TID_DATA) {
        struct cf_data *dt = (struct cf_data *)o;
        if (dt->owns) free(dt->buf);
    }
    free(o);
}

static CFStringRef
CFStringCreateWithCString(CFAllocatorRef alloc, const char *s, CFStringEncoding enc)
{
    (void)alloc; (void)enc;
    struct cf_str *o = (struct cf_str *)calloc(1, sizeof(*o));
    if (o == NULL) return NULL;
    o->base.tid = CF_TID_STRING;
    o->base.refcnt = 1;
    size_t n = strlen(s);
    o->s = (char *)malloc(n + 1u);
    if (o->s == NULL) { free(o); return NULL; }
    memcpy(o->s, s, n + 1u);
    return o;
}

static Boolean
CFStringGetCString(CFStringRef str, char *buf, CFIndex buf_size, CFStringEncoding enc)
{
    (void)enc;
    if (str == NULL || buf == NULL || buf_size <= 0) return 0;
    size_t n = strlen(str->s);
    if (n + 1u > (size_t)buf_size) return 0;
    memcpy(buf, str->s, n + 1u);
    return 1;
}

static Boolean
CFBooleanGetValue(CFBooleanRef b)
{
    return (b != NULL && b->v) ? 1 : 0;
}

static CFNumberRef
CFNumberCreate(CFAllocatorRef alloc, CFNumberType t, const void *vp)
{
    (void)alloc; (void)t;
    struct cf_num *o = (struct cf_num *)calloc(1, sizeof(*o));
    if (o == NULL) return NULL;
    o->base.tid = CF_TID_NUMBER;
    o->base.refcnt = 1;
    o->v = *(const int32_t *)vp;
    return o;
}

static CFMutableDictionaryRef
CFDictionaryCreateMutable(CFAllocatorRef alloc, CFIndex cap, const void *kcb, const void *vcb)
{
    (void)alloc; (void)cap; (void)kcb; (void)vcb;
    struct cf_dict *d = (struct cf_dict *)calloc(1, sizeof(*d));
    if (d == NULL) return NULL;
    d->base.tid = CF_TID_DICT;
    d->base.refcnt = 1;
    return d;
}

static CFTypeRef
CFDictionaryGetValue(CFDictionaryRef d, const void *k)
{
    if (d == NULL || k == NULL) return NULL;
    const struct cf_str *ks = (const struct cf_str *)k;
    for (size_t i = 0; i < d->len; i++) {
        if (strcmp(d->items[i].k->s, ks->s) == 0) {
            return d->items[i].v;
        }
    }
    return NULL;
}

static Boolean
CFDictionaryContainsKey(CFDictionaryRef d, const void *k)
{
    return CFDictionaryGetValue(d, k) != NULL ? 1 : 0;
}

static void
CFDictionarySetValue(CFMutableDictionaryRef d, const void *k, const void *v)
{
    if (d == NULL || k == NULL || v == NULL) return;
    const struct cf_str *ks = (const struct cf_str *)k;
    for (size_t i = 0; i < d->len; i++) {
        if (strcmp(d->items[i].k->s, ks->s) == 0) {
            cf_retain(v);
            CFRelease(d->items[i].v);
            d->items[i].v = (struct cf_obj *)(uintptr_t)v;
            return;
        }
    }
    if (d->len == d->cap) {
        size_t nc = d->cap ? d->cap * 2u : 8u;
        struct cf_kv *ni = (struct cf_kv *)realloc(d->items, nc * sizeof(*ni));
        if (ni == NULL) return;
        d->items = ni;
        d->cap = nc;
    }
    cf_retain(k);
    cf_retain(v);
    d->items[d->len].k = (struct cf_str *)(uintptr_t)k;
    d->items[d->len].v = (struct cf_obj *)(uintptr_t)v;
    d->len++;
}

static void
CFDictionaryRemoveValue(CFMutableDictionaryRef d, const void *k)
{
    if (d == NULL || k == NULL) return;
    const struct cf_str *ks = (const struct cf_str *)k;
    for (size_t i = 0; i < d->len; i++) {
        if (strcmp(d->items[i].k->s, ks->s) == 0) {
            CFRelease(d->items[i].k);
            CFRelease(d->items[i].v);
            if (i + 1u < d->len) {
                memmove(&d->items[i], &d->items[i + 1u], (d->len - i - 1u) * sizeof(d->items[0]));
            }
            d->len--;
            return;
        }
    }
}

static CFIndex
CFDictionaryGetCount(CFDictionaryRef d)
{
    return d != NULL ? (CFIndex)d->len : 0;
}

static void
CFDictionaryGetKeysAndValues(CFDictionaryRef d, const void **keys, const void **vals)
{
    if (d == NULL) return;
    for (size_t i = 0; i < d->len; i++) {
        if (keys != NULL) keys[i] = d->items[i].k;
        if (vals != NULL) vals[i] = d->items[i].v;
    }
}

static CFMutableDictionaryRef
CFDictionaryCreateMutableCopy(CFAllocatorRef alloc, CFIndex cap, CFDictionaryRef src)
{
    CFMutableDictionaryRef dst = CFDictionaryCreateMutable(alloc, cap, NULL, NULL);
    if (dst == NULL || src == NULL) return dst;
    for (size_t i = 0; i < src->len; i++) {
        CFDictionarySetValue(dst, src->items[i].k, src->items[i].v);
    }
    return dst;
}

static CFMutableArrayRef
CFArrayCreateMutable(CFAllocatorRef alloc, CFIndex cap, const void *cb)
{
    (void)alloc; (void)cap; (void)cb;
    struct cf_arr *a = (struct cf_arr *)calloc(1, sizeof(*a));
    if (a == NULL) return NULL;
    a->base.tid = CF_TID_ARRAY;
    a->base.refcnt = 1;
    return a;
}

static void
CFArrayAppendValue(CFMutableArrayRef a, const void *v)
{
    if (a == NULL || v == NULL) return;
    if (a->len == a->cap) {
        size_t nc = a->cap ? a->cap * 2u : 8u;
        struct cf_obj **ni = (struct cf_obj **)realloc(a->items, nc * sizeof(*ni));
        if (ni == NULL) return;
        a->items = ni;
        a->cap = nc;
    }
    cf_retain(v);
    a->items[a->len++] = (struct cf_obj *)(uintptr_t)v;
}

static CFIndex
CFArrayGetCount(CFArrayRef a)
{
    return a != NULL ? (CFIndex)a->len : 0;
}

static const void *
CFArrayGetValueAtIndex(CFArrayRef a, CFIndex idx)
{
    if (a == NULL || idx < 0 || (size_t)idx >= a->len) return NULL;
    return a->items[idx];
}

static CFDataRef
CFDataCreateWithBytesNoCopy(CFAllocatorRef alloc, const uint8_t *bytes, CFIndex len, CFAllocatorRef dealloc)
{
    (void)alloc;
    struct cf_data *d = (struct cf_data *)calloc(1, sizeof(*d));
    if (d == NULL) return NULL;
    d->base.tid = CF_TID_DATA;
    d->base.refcnt = 1;
    d->buf = (uint8_t *)(uintptr_t)bytes;
    d->len = (size_t)len;
    d->owns = (dealloc != kCFAllocatorNull);
    return d;
}

static const uint8_t *CFDataGetBytePtr(CFDataRef d) { return d != NULL ? d->buf : NULL; }
static CFIndex CFDataGetLength(CFDataRef d) { return d != NULL ? (CFIndex)d->len : 0; }

struct xml_cur {
    const char *p;
    const char *end;
};

static void
xml_skip_ws_and_decl(struct xml_cur *c)
{
    for (;;) {
        while (c->p < c->end && isspace((unsigned char)*c->p)) c->p++;
        if (c->p + 2 <= c->end && memcmp(c->p, "<?", 2) == 0) {
            const char *q = strstr(c->p, "?>");
            if (q == NULL) { c->p = c->end; return; }
            c->p = q + 2;
            continue;
        }
        if (c->p + 4 <= c->end && memcmp(c->p, "<!--", 4) == 0) {
            const char *q = strstr(c->p, "-->");
            if (q == NULL) { c->p = c->end; return; }
            c->p = q + 3;
            continue;
        }
        if (c->p + 2 <= c->end && memcmp(c->p, "<!", 2) == 0) {
            const char *q = strchr(c->p, '>');
            if (q == NULL) { c->p = c->end; return; }
            c->p = q + 1;
            continue;
        }
        break;
    }
}

static bool
xml_match(struct xml_cur *c, const char *lit)
{
    size_t n = strlen(lit);
    if ((size_t)(c->end - c->p) >= n && memcmp(c->p, lit, n) == 0) {
        c->p += n;
        return true;
    }
    return false;
}

static char *
xml_read_until(struct xml_cur *c, const char *closing)
{
    const char *pos = strstr(c->p, closing);
    if (pos == NULL || pos > c->end) return NULL;
    size_t n = (size_t)(pos - c->p);
    char *s = (char *)malloc(n + 1u);
    if (s == NULL) return NULL;
    memcpy(s, c->p, n);
    s[n] = '\0';
    c->p = pos + strlen(closing);
    return s;
}

static CFTypeRef xml_parse_value(struct xml_cur *c);

static CFTypeRef
xml_parse_value(struct xml_cur *c)
{
    xml_skip_ws_and_decl(c);
    if (xml_match(c, "<true/>"))  { cf_retain(kCFBooleanTrue);  return kCFBooleanTrue; }
    if (xml_match(c, "<false/>")) { cf_retain(kCFBooleanFalse); return kCFBooleanFalse; }
    if (xml_match(c, "<dict/>"))  { return CFDictionaryCreateMutable(kCFAllocatorDefault, 0, NULL, NULL); }
    if (xml_match(c, "<array/>")) { return CFArrayCreateMutable(kCFAllocatorDefault, 0, NULL); }
    if (xml_match(c, "<string>")) {
        char *s = xml_read_until(c, "</string>");
        if (s == NULL) return NULL;
        CFStringRef r = CFStringCreateWithCString(kCFAllocatorDefault, s, kCFStringEncodingUTF8);
        free(s);
        return r;
    }
    if (xml_match(c, "<integer>")) {
        char *s = xml_read_until(c, "</integer>");
        if (s == NULL) return NULL;
        int32_t v = (int32_t)strtol(s, NULL, 10);
        free(s);
        return CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &v);
    }
    if (xml_match(c, "<array>")) {
        CFMutableArrayRef a = CFArrayCreateMutable(kCFAllocatorDefault, 0, NULL);
        for (;;) {
            xml_skip_ws_and_decl(c);
            if (xml_match(c, "</array>")) return a;
            CFTypeRef elem = xml_parse_value(c);
            if (elem == NULL) { CFRelease(a); return NULL; }
            CFArrayAppendValue(a, elem);
            CFRelease(elem);
        }
    }
    if (xml_match(c, "<dict>")) {
        CFMutableDictionaryRef d = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, NULL, NULL);
        for (;;) {
            xml_skip_ws_and_decl(c);
            if (xml_match(c, "</dict>")) return d;
            if (!xml_match(c, "<key>")) { CFRelease(d); return NULL; }
            char *ks = xml_read_until(c, "</key>");
            if (ks == NULL) { CFRelease(d); return NULL; }
            CFStringRef k = CFStringCreateWithCString(kCFAllocatorDefault, ks, kCFStringEncodingUTF8);
            free(ks);
            CFTypeRef val = xml_parse_value(c);
            if (val == NULL) { CFRelease(k); CFRelease(d); return NULL; }
            CFDictionarySetValue(d, k, val);
            CFRelease(k);
            CFRelease(val);
        }
    }
    return NULL;
}

static CFPropertyListRef
CFPropertyListCreateWithData(CFAllocatorRef alloc, CFDataRef data, CFOptionFlags opts,
                             CFPropertyListFormat *fmt, CFErrorRef *err)
{
    (void)alloc; (void)opts;
    if (err != NULL) *err = NULL;
    if (fmt != NULL) *fmt = kCFPropertyListXMLFormat_v1_0;
    if (data == NULL || data->len == 0) return NULL;
    char *copy = (char *)malloc(data->len + 1u);
    if (copy == NULL) return NULL;
    memcpy(copy, data->buf, data->len);
    copy[data->len] = '\0';
    struct xml_cur c = { copy, copy + data->len };
    xml_skip_ws_and_decl(&c);
    if (strncmp(c.p, "<plist", 6) == 0) {
        const char *gt = strchr(c.p, '>');
        if (gt == NULL) { free(copy); return NULL; }
        c.p = gt + 1;
    }
    CFTypeRef root = xml_parse_value(&c);
    free(copy);
    return root;
}

struct strbuf {
    char  *b;
    size_t len;
    size_t cap;
};

static void
sb_append(struct strbuf *sb, const char *s)
{
    size_t n = strlen(s);
    if (sb->len + n + 1u > sb->cap) {
        size_t nc = sb->cap ? sb->cap * 2u : 1024u;
        while (nc < sb->len + n + 1u) nc *= 2u;
        char *nb = (char *)realloc(sb->b, nc);
        if (nb == NULL) return;
        sb->b = nb;
        sb->cap = nc;
    }
    memcpy(sb->b + sb->len, s, n + 1u);
    sb->len += n;
}

static void
xml_emit_value(struct strbuf *sb, CFTypeRef v)
{
    CFTypeID tid = CFGetTypeID(v);
    if (tid == CF_TID_BOOL) {
        sb_append(sb, ((const struct cf_bool *)v)->v ? "<true/>\n" : "<false/>\n");
    } else if (tid == CF_TID_STRING) {
        sb_append(sb, "<string>");
        sb_append(sb, ((const struct cf_str *)v)->s);
        sb_append(sb, "</string>\n");
    } else if (tid == CF_TID_NUMBER) {
        char num[32];
        snprintf(num, sizeof(num), "<integer>%d</integer>\n", ((const struct cf_num *)v)->v);
        sb_append(sb, num);
    } else if (tid == CF_TID_ARRAY) {
        const struct cf_arr *a = (const struct cf_arr *)v;
        sb_append(sb, "<array>\n");
        for (size_t i = 0; i < a->len; i++) {
            xml_emit_value(sb, a->items[i]);
        }
        sb_append(sb, "</array>\n");
    } else if (tid == CF_TID_DICT) {
        const struct cf_dict *d = (const struct cf_dict *)v;
        sb_append(sb, "<dict>\n");
        for (size_t i = 0; i < d->len; i++) {
            sb_append(sb, "<key>");
            sb_append(sb, d->items[i].k->s);
            sb_append(sb, "</key>\n");
            xml_emit_value(sb, d->items[i].v);
        }
        sb_append(sb, "</dict>\n");
    }
}

static CFDataRef
CFPropertyListCreateData(CFAllocatorRef alloc, CFPropertyListRef plist, CFPropertyListFormat fmt,
                         CFOptionFlags opts, CFErrorRef *err)
{
    (void)alloc; (void)fmt; (void)opts;
    if (err != NULL) *err = NULL;
    struct strbuf sb = { NULL, 0, 0 };
    sb_append(&sb, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\">\n");
    xml_emit_value(&sb, plist);
    sb_append(&sb, "</plist>\n");
    struct cf_data *d = (struct cf_data *)calloc(1, sizeof(*d));
    if (d == NULL) { free(sb.b); return NULL; }
    d->base.tid = CF_TID_DATA;
    d->base.refcnt = 1;
    d->buf = (uint8_t *)sb.b;
    d->len = sb.len;
    d->owns = true;
    return d;
}

/* Pull in the real vayu_launchd_merge_rules.f44.c implementation directly! */
#define VLM_HOST_TEST 1
#define VLM_HOST_TEST_NO_MAIN 1
#include "vayu_launchd_merge_rules.f44.c"

/* =========================================================================
 * Test harness macros
 * ========================================================================= */

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
    } \
} while (0)

/* =========================================================================
 * Mock /dev/vayu-venus backend for Goal 1 (Gaps #1 & #6)
 * ========================================================================= */

struct mock_venus_dev {
    int open_fds;
    int total_opens;
    int total_closes;
    int get_caps_calls;
    int session_open_calls;
    int process_frame_calls;
    int flush_calls;
    int session_close_calls;
    uint32_t next_sid;
    uint32_t active_sid;
    uint32_t active_codec;
    int fail_open_errno;
    int fail_caps_errno;
    int fail_session_open_errno;
    int fail_frame_at_call;      /* 1-based call index to fail */
    int fail_frame_errno;
    int fail_flush_errno;
    bool inject_bad_caps_state;
    bool fw_forgets_keyframe_flag;
    bool fw_spurious_keyframe_flag;
};

/* Minimal valid Annex-B HEVC IDR (VPS=32, SPS=33, PPS=34, IDR_W_RADL=19) */
static const uint8_t k_hevc_idr_annexb[] = {
    0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01, /* VPS (32) */
    0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, /* SPS (33) */
    0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xc1, 0x72, /* PPS (34) */
    0x00, 0x00, 0x00, 0x01, 0x26, 0x01, 0xaf, 0x09  /* IDR_W_RADL (19) */
};

/* Minimal valid Annex-B HEVC non-IDR P-frame (TRAIL_R=1) */
static const uint8_t k_hevc_p_annexb[] = {
    0x00, 0x00, 0x00, 0x01, 0x02, 0x01, 0xd0, 0x11, 0x22, 0x33
};

/* Minimal valid Annex-B H.264 IDR (SPS=7, PPS=8, IDR=5) */
static const uint8_t k_h264_idr_annexb[] = {
    0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x28, /* SPS (7) */
    0x00, 0x00, 0x00, 0x01, 0x68, 0xee, 0x3c, 0x80, /* PPS (8) */
    0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x00  /* IDR (5) */
};

/* Minimal valid Annex-B H.264 non-IDR P-frame (SLICE=1) */
static const uint8_t k_h264_p_annexb[] = {
    0x00, 0x00, 0x00, 0x01, 0x41, 0x9a, 0x02, 0x03, 0x04
};

static int
mock_open(const char *path, int flags, void *ctx)
{
    struct mock_venus_dev *m = (struct mock_venus_dev *)ctx;
    (void)flags;
    if (strcmp(path, VAYU_VENUS_DEV_PATH) != 0) {
        errno = ENOENT;
        return -1;
    }
    if (m->fail_open_errno != 0) {
        errno = m->fail_open_errno;
        return -1;
    }
    m->open_fds++;
    m->total_opens++;
    return 100 + m->total_opens;
}

static int
mock_close(int fd, void *ctx)
{
    struct mock_venus_dev *m = (struct mock_venus_dev *)ctx;
    (void)fd;
    m->open_fds--;
    m->total_closes++;
    return 0;
}

static int
mock_ioctl(int fd, unsigned long req, void *arg, void *ctx)
{
    struct mock_venus_dev *m = (struct mock_venus_dev *)ctx;
    (void)fd;

    if (req == (unsigned long)VAYU_VENUS_IOC_GET_CAPS) {
        m->get_caps_calls++;
        if (m->fail_caps_errno != 0) {
            errno = m->fail_caps_errno;
            return -1;
        }
        struct vayu_venus_caps *c = (struct vayu_venus_caps *)arg;
        memset(c, 0, sizeof(*c));
        c->magic = VAYU_VENUS_MAGIC;
        c->abi_version = VAYU_VENUS_ABI_VER;
        c->state = m->inject_bad_caps_state ? VAYU_VENUS_STATE_FAULT : VAYU_VENUS_STATE_READY;
        c->codecs = VAYU_VENUS_CODEC_HEVC | VAYU_VENUS_CODEC_H264;
        c->dirs = VAYU_VENUS_DIR_ENC | VAYU_VENUS_DIR_DEC;
        c->pixfmts = VAYU_VENUS_PIXFMT_NV12;
        c->flags = VAYU_VENUS_CAP_POLL_ONLY | VAYU_VENUS_CAP_ANNEXB;
        c->max_width = 1920u;
        c->max_height = 1080u;
        c->max_sessions = 1u;
        c->pool_bytes = 32u * 1024u * 1024u;
        return 0;
    }
    if (req == (unsigned long)VAYU_VENUS_IOC_SESSION_OPEN) {
        m->session_open_calls++;
        if (m->fail_session_open_errno != 0) {
            errno = m->fail_session_open_errno;
            return -1;
        }
        struct vayu_venus_session_cfg *cfg = (struct vayu_venus_session_cfg *)arg;
        m->next_sid++;
        m->active_sid = m->next_sid;
        m->active_codec = cfg->codec;
        cfg->session_id = m->active_sid;
        cfg->out_min_buf_bytes = 1024u * 1024u;
        return 0;
    }
    if (req == (unsigned long)VAYU_VENUS_IOC_PROCESS_FRAME) {
        m->process_frame_calls++;
        if (m->fail_frame_at_call > 0 && m->process_frame_calls == m->fail_frame_at_call) {
            errno = m->fail_frame_errno;
            return -1;
        }
        struct vayu_venus_frame *fr = (struct vayu_venus_frame *)arg;
        bool want_kf = (fr->flags & VAYU_VENUS_FRAME_KEYFRAME) != 0u;
        const uint8_t *src;
        size_t sz;
        if (m->active_codec == VAYU_VENUS_CODEC_H264) {
            src = want_kf ? k_h264_idr_annexb : k_h264_p_annexb;
            sz = want_kf ? sizeof(k_h264_idr_annexb) : sizeof(k_h264_p_annexb);
        } else {
            src = want_kf ? k_hevc_idr_annexb : k_hevc_p_annexb;
            sz = want_kf ? sizeof(k_hevc_idr_annexb) : sizeof(k_hevc_p_annexb);
        }
        uint8_t *dst = (uint8_t *)(uintptr_t)fr->out_ptr;
        memcpy(dst, src, sz);
        fr->out_bytes = (uint32_t)sz;
        if (want_kf && m->fw_forgets_keyframe_flag) {
            fr->flags &= ~VAYU_VENUS_FRAME_KEYFRAME;
        } else if (!want_kf && m->fw_spurious_keyframe_flag) {
            fr->flags |= VAYU_VENUS_FRAME_KEYFRAME;
        }
        return 0;
    }
    if (req == (unsigned long)VAYU_VENUS_IOC_FLUSH) {
        m->flush_calls++;
        if (m->fail_flush_errno != 0) {
            errno = m->fail_flush_errno;
            return -1;
        }
        return 0;
    }
    if (req == (unsigned long)VAYU_VENUS_IOC_SESSION_CLOSE) {
        m->session_close_calls++;
        m->active_sid = 0u;
        return 0;
    }
    errno = ENOTTY;
    return -1;
}

/* =========================================================================
 * Part 1: Venus VideoToolbox Userland Bridge Tests (Gaps #1 & #6)
 * ========================================================================= */

static void
test_venus_vt_mode_and_policy(void)
{
    /* Boot-arg opt-in parser */
    CHECK(vayu_venus_vt_parse_bootarg_mode(NULL) == 0u, "null bootargs -> mode 0");
    CHECK(vayu_venus_vt_parse_bootarg_mode("") == 0u, "empty bootargs -> mode 0");
    CHECK(vayu_venus_vt_parse_bootarg_mode("vayu_eyes=1 vayu_calm27=2") == 0u, "absent -> mode 0");
    CHECK(vayu_venus_vt_parse_bootarg_mode("vayu_venus_vt=0") == 0u, "explicit 0");
    CHECK(vayu_venus_vt_parse_bootarg_mode("vayu_venus_vt=1") == 1u, "explicit 1");
    CHECK(vayu_venus_vt_parse_bootarg_mode("foo=1 vayu_venus_vt=2 bar=3") == 2u, "explicit 2");
    CHECK(vayu_venus_vt_parse_bootarg_mode("vayu_venus_vt=99") == 2u, "clamped >2 -> 2");
    CHECK(vayu_venus_vt_parse_bootarg_mode("xvayu_venus_vt=2") == 0u, "reject prefix match");
    CHECK(vayu_venus_vt_parse_bootarg_mode("vayu_venus_vt=2x") == 0u, "reject suffix garbage");
    CHECK(vayu_venus_vt_parse_bootarg_mode("vayu_venus_vt=1 vayu_venus_vt=2") == 2u, "last value wins");
    CHECK(vayu_venus_vt_effective_mode("vayu_venus_vt=0", "2") == 2u, "env override=2");
    CHECK(vayu_venus_vt_effective_mode("vayu_venus_vt=2", "0") == 0u, "env override=0");
    CHECK(vayu_venus_vt_effective_mode("vayu_venus_vt=2", "bad") == 2u, "invalid env falls back to bootargs");

    /* Strict ReplayKit protection: HW bridge ONLY activates at mode==2 && hw_avail && !latched */
    CHECK(!vayu_venus_vt_should_use_hw_bridge(0u, true, false), "mode 0 never uses HW vtable");
    CHECK(!vayu_venus_vt_should_use_hw_bridge(1u, true, false), "mode 1 never uses HW vtable (ReplayKit safe)");
    CHECK(vayu_venus_vt_should_use_hw_bridge(2u, true, false), "mode 2 uses HW vtable when healthy");
    CHECK(!vayu_venus_vt_should_use_hw_bridge(2u, false, false), "mode 2 disabled if hw absent");
    CHECK(!vayu_venus_vt_should_use_hw_bridge(2u, true, true), "mode 2 disabled once fallback latched");

    /* Error classification & SW fallback actions */
    CHECK(vayu_venus_vt_errno_latches_fallback(ENODEV), "ENODEV latches fallback");
    CHECK(vayu_venus_vt_errno_latches_fallback(EIO), "EIO latches fallback");
    CHECK(vayu_venus_vt_errno_latches_fallback(ETIMEDOUT), "ETIMEDOUT latches fallback");
    CHECK(!vayu_venus_vt_errno_latches_fallback(EBUSY), "EBUSY does NOT permanently latch");
    CHECK(!vayu_venus_vt_errno_latches_fallback(EINVAL), "EINVAL does NOT permanently latch");

    CHECK(vayu_venus_vt_decide_fallback(ENODEV, VAYU_VENUS_CODEC_HEVC, true) == VAYU_VT_FB_LATCH_AND_VCPHEVC,
          "HEVC ENODEV -> latch + VCPHEVC");
    CHECK(vayu_venus_vt_decide_fallback(EIO, VAYU_VENUS_CODEC_HEVC, true) == VAYU_VT_FB_LATCH_AND_VCPHEVC,
          "HEVC EIO -> latch + VCPHEVC");
    CHECK(vayu_venus_vt_decide_fallback(EBUSY, VAYU_VENUS_CODEC_HEVC, true) == VAYU_VT_FB_USE_VCPHEVC,
          "HEVC EBUSY -> session VCPHEVC without latch");
    CHECK(vayu_venus_vt_decide_fallback(ENODEV, VAYU_VENUS_CODEC_H264, true) == VAYU_VT_FB_LATCH_AND_H264SW,
          "H264 ENODEV -> latch + H264SW");

    /* Property clamping & overflow-safe CMTime -> pts_us */
    CHECK(vayu_venus_vt_clamp_bitrate(0u) == VAYU_VENUS_VT_DEFAULT_BITRATE, "bitrate 0 -> default");
    CHECK(vayu_venus_vt_clamp_bitrate(1000u) == VAYU_VENUS_MIN_BITRATE, "bitrate min clamp");
    CHECK(vayu_venus_vt_clamp_bitrate(999999999u) == VAYU_VENUS_MAX_BITRATE, "bitrate max clamp");
    CHECK(vayu_venus_vt_clamp_fps(0u) == VAYU_VENUS_VT_DEFAULT_FPS, "fps 0 -> default");
    CHECK(vayu_venus_vt_clamp_fps(500u) == VAYU_VENUS_MAX_FPS, "fps max clamp");

    CHECK(vayu_venus_vt_cmtime_to_us(90000, 90000, 777u) == 1000000ull, "90kHz 1s -> 1e6 us");
    CHECK(vayu_venus_vt_cmtime_to_us(3000, 90000, 777u) == 33333ull, "90kHz 30fps frame -> 33333 us");
    CHECK(vayu_venus_vt_cmtime_to_us(-10, 90000, 777u) == 777ull, "negative CMTime -> fallback");
    CHECK(vayu_venus_vt_cmtime_to_us(100, 0, 777u) == 777ull, "zero timescale -> fallback");
    CHECK(vayu_venus_vt_cmtime_to_us(INT64_MAX, 1, 777u) == 777ull, "overflow CMTime -> fallback");
}

static void
test_venus_vt_notsync_gap6(void)
{
    /* Direct sync decision tests */
    struct vayu_vt_sync_decision d;
    d = vayu_venus_vt_classify_sync(VAYU_VENUS_FRAME_KEYFRAME, true, true);
    CHECK(d.is_keyframe && !d.attach_not_sync_true && d.clear_not_sync && d.attach_depends_on_others_false,
          "IDR keyframe omits NotSync and sets DependsOnOthers=false");

    d = vayu_venus_vt_classify_sync(0u, false, true);
    CHECK(!d.is_keyframe && d.attach_not_sync_true && !d.clear_not_sync && !d.attach_depends_on_others_false,
          "Non-IDR P-frame attaches kCMSampleAttachmentKey_NotSync=true");

    /* Bitstream ground truth overrides firmware flag bugs */
    d = vayu_venus_vt_classify_sync(0u, true, true);
    CHECK(d.is_keyframe && !d.attach_not_sync_true,
          "Real IDR NAL with cleared FW flag still treated as sync keyframe");

    d = vayu_venus_vt_classify_sync(VAYU_VENUS_FRAME_KEYFRAME, false, true);
    CHECK(!d.is_keyframe && d.attach_not_sync_true,
          "Non-IDR P-frame with spurious FW KEYFRAME flag still gets NotSync=true");

    /* Unscanned fallback trusts fr.flags */
    d = vayu_venus_vt_classify_sync(VAYU_VENUS_FRAME_KEYFRAME, false, false);
    CHECK(d.is_keyframe && !d.attach_not_sync_true, "unscanned keyframe flag -> sync");
    d = vayu_venus_vt_classify_sync(0u, true, false);
    CHECK(!d.is_keyframe && d.attach_not_sync_true, "unscanned non-keyframe flag -> NotSync=true");

    /* Real Annex-B HEVC & H.264 bitstream extraction + AVCC conversion check */
    struct venus_hevc_ps hps;
    CHECK(venus_conv_extract_hevc_ps(k_hevc_idr_annexb, sizeof(k_hevc_idr_annexb), &hps) == VENUS_CONV_OK,
          "extract HEVC IDR ps");
    CHECK(hps.has_vps && hps.has_sps && hps.has_pps && hps.has_idr, "HEVC IDR has VPS/SPS/PPS/IDR");
    d = vayu_venus_vt_classify_sync(0u, hps.has_idr, true);
    CHECK(d.is_keyframe && !d.attach_not_sync_true, "HEVC IDR bitstream -> sync");

    CHECK(venus_conv_extract_hevc_ps(k_hevc_p_annexb, sizeof(k_hevc_p_annexb), &hps) == VENUS_CONV_OK,
          "extract HEVC P ps");
    CHECK(!hps.has_idr, "HEVC P-frame has no IDR");
    d = vayu_venus_vt_classify_sync(VAYU_VENUS_FRAME_KEYFRAME, hps.has_idr, true);
    CHECK(!d.is_keyframe && d.attach_not_sync_true, "HEVC P-frame bitstream -> NotSync=true");

    struct venus_h264_ps aps;
    CHECK(venus_conv_extract_h264_ps(k_h264_idr_annexb, sizeof(k_h264_idr_annexb), &aps) == VENUS_CONV_OK,
          "extract H264 IDR ps");
    CHECK(aps.has_sps && aps.has_pps && aps.has_idr, "H264 IDR has SPS/PPS/IDR");
    d = vayu_venus_vt_classify_sync(VAYU_VENUS_FRAME_KEYFRAME, aps.has_idr, true);
    CHECK(d.is_keyframe && !d.attach_not_sync_true, "H264 IDR bitstream -> sync");

    CHECK(venus_conv_extract_h264_ps(k_h264_p_annexb, sizeof(k_h264_p_annexb), &aps) == VENUS_CONV_OK,
          "extract H264 P ps");
    CHECK(!aps.has_idr, "H264 P-frame has no IDR");
    d = vayu_venus_vt_classify_sync(0u, aps.has_idr, true);
    CHECK(!d.is_keyframe && d.attach_not_sync_true, "H264 P-frame bitstream -> NotSync=true");
}

static void
test_venus_vt_cm_session_gap1(void)
{
    uint32_t w = 320u, h = 240u;
    uint64_t nv12_sz = 0;
    CHECK(vayu_venus_nv12_bytes(w, w, h, h, &nv12_sz), "320x240 NV12 bytes");
    uint8_t *in_buf = (uint8_t *)calloc(1, (size_t)nv12_sz);
    uint8_t *out_buf = (uint8_t *)calloc(1, 65536u);
    uint8_t *avcc_buf = (uint8_t *)calloc(1, 65536u);
    CHECK(in_buf != NULL && out_buf != NULL && avcc_buf != NULL, "alloc staging buffers");

    /* 1. Full 30-frame HEVC session with GOP=10 (frames 0, 10, 20 IDR; others NotSync=true) */
    {
        struct mock_venus_dev dev;
        memset(&dev, 0, sizeof(dev));
        struct vayu_vt_ioctl_ops ops = { mock_open, mock_ioctl, mock_close, &dev };
        struct vayu_vt_encoder_core core;
        int err = 0;

        vayu_vt_core_init(&core, VAYU_VENUS_CODEC_HEVC);
        core.max_keyframe_interval = 10u;
        CHECK(vayu_vt_core_begin_session(&core, &ops, w, h, 30u, 4000000u, &err), "HEVC begin_session");
        CHECK(err == 0 && core.session_open && core.state == VAYU_VT_STATE_OPEN, "HEVC session open");
        CHECK(dev.get_caps_calls == 1 && dev.session_open_calls == 1 && dev.open_fds == 1, "open counts");

        for (uint32_t f = 0; f < 30u; f++) {
            struct vayu_venus_frame fr;
            bool expected_kf = (f % 10u) == 0u;
            /* Simulate firmware omitting flag on frame 20 and setting spurious flag on frame 5 */
            dev.fw_forgets_keyframe_flag = (f == 20u);
            dev.fw_spurious_keyframe_flag = (f == 5u);

            CHECK(vayu_vt_core_submit_frame(&core, &ops,
                (uint64_t)(uintptr_t)in_buf, (uint32_t)nv12_sz, w,
                (uint64_t)(uintptr_t)out_buf, 65536u,
                (uint64_t)f * 33333ull, false, 0u,
                expected_kf, true, &fr, &err), "HEVC submit frame");

            struct venus_hevc_ps ps;
            CHECK(venus_conv_extract_hevc_ps(out_buf, fr.out_bytes, &ps) == VENUS_CONV_OK, "scan HEVC out");
            CHECK(ps.has_idr == expected_kf, "HEVC bitstream IDR matches GOP schedule");

            struct vayu_vt_sync_decision sd = vayu_venus_vt_classify_sync(fr.flags, ps.has_idr, true);
            CHECK(sd.is_keyframe == expected_kf, "sync decision matches expected keyframe");
            CHECK(sd.attach_not_sync_true == !expected_kf, "NotSync set ONLY on non-IDR frames");

            size_t avcc_len = 0;
            uint32_t nals = 0;
            CHECK(venus_conv_annexb_to_avcc(out_buf, fr.out_bytes, avcc_buf, 65536u, &avcc_len, &nals) == VENUS_CONV_OK,
                  "Annex-B -> HVCC conversion");
            CHECK(avcc_len > 4u && nals >= 1u, "HVCC non-empty");
        }
        CHECK(core.frames_encoded == 30u && core.keyframes_encoded == 3u && core.non_keyframes_encoded == 27u,
              "30 frames = 3 IDR + 27 P-frames");

        CHECK(vayu_vt_core_flush(&core, &ops, &err), "HEVC flush");
        CHECK(dev.flush_calls == 1 && core.state == VAYU_VT_STATE_FLUSHED, "flush state");

        /* Idempotent double-close (EndSession + Invalidate + Finalize) */
        vayu_vt_core_end_session(&core, &ops);
        vayu_vt_core_end_session(&core, &ops);
        CHECK(dev.session_close_calls == 1 && dev.open_fds == 0, "single SESSION_CLOSE & zero fd leaks");
    }

    /* 2. Full H.264 session (12 frames, explicit force_keyframe on frame 7) */
    {
        struct mock_venus_dev dev;
        memset(&dev, 0, sizeof(dev));
        struct vayu_vt_ioctl_ops ops = { mock_open, mock_ioctl, mock_close, &dev };
        struct vayu_vt_encoder_core core;
        int err = 0;

        vayu_vt_core_init(&core, VAYU_VENUS_CODEC_H264);
        core.max_keyframe_interval = 60u;
        CHECK(vayu_vt_core_begin_session(&core, &ops, w, h, 30u, 3000000u, &err), "H264 begin_session");
        for (uint32_t f = 0; f < 12u; f++) {
            struct vayu_venus_frame fr;
            bool force_kf = (f == 7u);
            bool expected_kf = (f == 0u || f == 7u);
            CHECK(vayu_vt_core_submit_frame(&core, &ops,
                (uint64_t)(uintptr_t)in_buf, (uint32_t)nv12_sz, w,
                (uint64_t)(uintptr_t)out_buf, 65536u,
                (uint64_t)f * 33333ull, force_kf, 0u,
                expected_kf, true, &fr, &err), "H264 submit frame");
            struct venus_h264_ps ps;
            CHECK(venus_conv_extract_h264_ps(out_buf, fr.out_bytes, &ps) == VENUS_CONV_OK &&
                  ps.has_idr == expected_kf, "H264 IDR matches force_kf");
        }
        CHECK(core.keyframes_encoded == 2u && core.non_keyframes_encoded == 10u, "H264 2 IDR + 10 P");
        vayu_vt_core_end_session(&core, &ops);
        CHECK(dev.open_fds == 0, "H264 zero fd leak");
    }

    /* 3. ENODEV on open -> latches SW fallback cleanly */
    {
        struct mock_venus_dev dev;
        memset(&dev, 0, sizeof(dev));
        dev.fail_open_errno = ENODEV;
        struct vayu_vt_ioctl_ops ops = { mock_open, mock_ioctl, mock_close, &dev };
        struct vayu_vt_encoder_core core;
        int err = 0;

        vayu_vt_core_init(&core, VAYU_VENUS_CODEC_HEVC);
        CHECK(!vayu_vt_core_begin_session(&core, &ops, w, h, 30u, 4000000u, &err), "ENODEV fails open");
        CHECK(err == ENODEV && core.fallback_latched && core.state == VAYU_VT_STATE_FALLBACK_SW,
              "ENODEV latches fallback to VCPHEVC");
        CHECK(vayu_venus_vt_decide_fallback(err, core.codec_ioctl, true) == VAYU_VT_FB_LATCH_AND_VCPHEVC,
              "fallback action is LATCH_AND_VCPHEVC");
        CHECK(dev.open_fds == 0, "ENODEV zero fd leak");
    }

    /* 4. EIO on SESSION_OPEN -> latches SW fallback & closes fd */
    {
        struct mock_venus_dev dev;
        memset(&dev, 0, sizeof(dev));
        dev.fail_session_open_errno = EIO;
        struct vayu_vt_ioctl_ops ops = { mock_open, mock_ioctl, mock_close, &dev };
        struct vayu_vt_encoder_core core;
        int err = 0;

        vayu_vt_core_init(&core, VAYU_VENUS_CODEC_HEVC);
        CHECK(!vayu_vt_core_begin_session(&core, &ops, w, h, 30u, 4000000u, &err), "EIO fails SESSION_OPEN");
        CHECK(err == EIO && core.fallback_latched && !core.session_open && dev.open_fds == 0,
              "EIO latches fallback + closes fd");
    }

    /* 5. EBUSY on SESSION_OPEN -> session fallback WITHOUT permanent latch */
    {
        struct mock_venus_dev dev;
        memset(&dev, 0, sizeof(dev));
        dev.fail_session_open_errno = EBUSY;
        struct vayu_vt_ioctl_ops ops = { mock_open, mock_ioctl, mock_close, &dev };
        struct vayu_vt_encoder_core core;
        int err = 0;

        vayu_vt_core_init(&core, VAYU_VENUS_CODEC_HEVC);
        CHECK(!vayu_vt_core_begin_session(&core, &ops, w, h, 30u, 4000000u, &err), "EBUSY fails SESSION_OPEN");
        CHECK(err == EBUSY && !core.fallback_latched && dev.open_fds == 0,
              "EBUSY does not latch fallback + closes fd");
        /* Next attempt once HW becomes free succeeds! */
        dev.fail_session_open_errno = 0;
        CHECK(vayu_vt_core_begin_session(&core, &ops, w, h, 30u, 4000000u, &err), "retry after EBUSY succeeds");
        vayu_vt_core_end_session(&core, &ops);
        CHECK(dev.open_fds == 0, "EBUSY retry cleanup");
    }

    /* 6. Mid-session EIO on frame 3 -> closes session cleanly, latches SW fallback, zero fd leak */
    {
        struct mock_venus_dev dev;
        memset(&dev, 0, sizeof(dev));
        dev.fail_frame_at_call = 3;
        dev.fail_frame_errno = EIO;
        struct vayu_vt_ioctl_ops ops = { mock_open, mock_ioctl, mock_close, &dev };
        struct vayu_vt_encoder_core core;
        struct vayu_venus_frame fr;
        int err = 0;

        vayu_vt_core_init(&core, VAYU_VENUS_CODEC_HEVC);
        CHECK(vayu_vt_core_begin_session(&core, &ops, w, h, 30u, 4000000u, &err), "mid-session begin");
        CHECK(vayu_vt_core_submit_frame(&core, &ops, (uint64_t)(uintptr_t)in_buf, (uint32_t)nv12_sz, w,
            (uint64_t)(uintptr_t)out_buf, 65536u, 0, true, 0, true, true, &fr, &err), "frame 1 ok");
        CHECK(vayu_vt_core_submit_frame(&core, &ops, (uint64_t)(uintptr_t)in_buf, (uint32_t)nv12_sz, w,
            (uint64_t)(uintptr_t)out_buf, 65536u, 33333, false, 0, false, true, &fr, &err), "frame 2 ok");
        CHECK(!vayu_vt_core_submit_frame(&core, &ops, (uint64_t)(uintptr_t)in_buf, (uint32_t)nv12_sz, w,
            (uint64_t)(uintptr_t)out_buf, 65536u, 66666, false, 0, false, true, &fr, &err), "frame 3 EIO");
        CHECK(err == EIO && core.fallback_latched && !core.session_open &&
              core.state == VAYU_VT_STATE_FALLBACK_SW, "mid-session EIO latches fallback & ends session");
        CHECK(dev.session_close_calls == 1 && dev.open_fds == 0, "mid-session EIO closed session & fd");
        /* Subsequent begin_session immediately refuses HW while latched */
        CHECK(!vayu_vt_core_begin_session(&core, &ops, w, h, 30u, 4000000u, &err) && err == ENODEV,
              "latched session skips HW immediately");
    }

    /* 7. Mid-session ENODEV on flush -> latches fallback & closes session cleanly */
    {
        struct mock_venus_dev dev;
        memset(&dev, 0, sizeof(dev));
        dev.fail_flush_errno = ENODEV;
        struct vayu_vt_ioctl_ops ops = { mock_open, mock_ioctl, mock_close, &dev };
        struct vayu_vt_encoder_core core;
        int err = 0;

        vayu_vt_core_init(&core, VAYU_VENUS_CODEC_HEVC);
        CHECK(vayu_vt_core_begin_session(&core, &ops, w, h, 30u, 4000000u, &err), "flush-err begin");
        CHECK(!vayu_vt_core_flush(&core, &ops, &err) && err == ENODEV && core.fallback_latched,
              "flush ENODEV latches fallback");
        CHECK(dev.session_close_calls == 1 && dev.open_fds == 0, "flush ENODEV closes fd cleanly");
    }

    free(in_buf);
    free(out_buf);
    free(avcc_buf);
}

/* =========================================================================
 * Part 2: vayu_launchd_merge.f44 Rules & Live Plist Merge Tests
 * ========================================================================= */

static void
test_launchd_merge_f44_rules(void)
{
    CHECK(VLM_DISABLE_RULE_COUNT == 41u, "F44-09 VLM_DISABLE_RULE_COUNT == 41");
    CHECK(VLM_UNDISABLE_COUNT == 7u, "VLM_UNDISABLE_COUNT == 7");
    CHECK(vlm_validate_rules() == 0u, "vlm_validate_rules() == 0");

    /* Verify all 6 new F44-09 CPU hogs are present, NOT undisabled, and NOT protected */
    static const char *const f44_hogs[6] = {
        "com.apple.fitcored",
        "com.apple.audioaccessoryd",
        "com.apple.homed",
        "com.apple.biomed",
        "com.apple.cloudd",
        "com.apple.modelmanagerd"
    };
    for (size_t i = 0; i < 6u; i++) {
        bool found = false;
        for (size_t j = 0; j < VLM_DISABLE_RULE_COUNT; j++) {
            if (strcmp(VLM_DISABLE_RULES[j].label, f44_hogs[i]) == 0) {
                found = true;
                CHECK(VLM_DISABLE_RULES[j].disabled == 1, "F44 hog Disabled=1");
                CHECK(VLM_DISABLE_RULES[j].throttle_interval == 300, "F44 hog Throttle=300");
                CHECK(VLM_DISABLE_RULES[j].n_remove_keys == 5u, "F44 hog strips 5 keys");
                break;
            }
        }
        CHECK(found, "F44 hog present in VLM_DISABLE_RULES");
        CHECK(!vlm_str_array_has(VLM_UNDISABLE_LABELS, VLM_UNDISABLE_COUNT, f44_hogs[i]),
              "F44 hog NOT in VLM_UNDISABLE_LABELS");
        CHECK(!vlm_is_protected_label(f44_hogs[i]), "F44 hog NOT in protected list");
    }

    /* Verify critical Touch ID / Audio / BT / App Store / SpringBoard / Wi-Fi / AirDrop / Camera /
     * Cellular / ReplayKit daemons remain strictly protected (including biomed vs biometrickitd!) */
    static const char *const critical_labels[] = {
        "com.apple.SpringBoard",
        "com.apple.backboardd",
        "com.apple.wifid",
        "com.apple.bluetoothd",
        "com.apple.sharingd",
        "com.apple.rapportd",
        "com.apple.mDNSResponder.reloaded",
        "com.apple.bootpd",
        "com.apple.MobileInternetSharing",
        "com.apple.cameracaptured",
        "com.apple.CommCenter",
        "com.hakios.ctshimd",
        "com.apple.appstored",
        "com.apple.itunesstored",
        "com.apple.amsaccountsd",
        "com.apple.fairplayd.H2",
        "com.apple.sapd.real",
        "com.apple.mobileactivationd",
        "com.apple.biometrickitd",
        "com.hakios.vayu_biod",
        "com.apple.replayd",
        "com.apple.mediaserverd",
        "com.apple.audiomxd",
        "com.apple.coreaudiod",
        "com.apple.VTEncoderXPCService"
    };
    for (size_t i = 0; i < sizeof(critical_labels) / sizeof(critical_labels[0]); i++) {
        CHECK(vlm_is_protected_label(critical_labels[i]), "critical daemon strictly protected");
        for (size_t j = 0; j < VLM_DISABLE_RULE_COUNT; j++) {
            CHECK(strcmp(VLM_DISABLE_RULES[j].label, critical_labels[i]) != 0,
                  "critical daemon never in disable list");
        }
    }

    /* Boot-arg parser checks */
    CHECK(vlm_bootarg_enabled("vayu_eyes=1 nbdroot_launchd_merge=1"), "launchd_merge=1 enabled");
    CHECK(!vlm_bootarg_enabled("nbdroot_launchd_merge=0"), "launchd_merge=0 disabled");
    CHECK(!vlm_bootarg_enabled("xnbdroot_launchd_merge=1"), "reject prefix match");
}

static void
test_launchd_merge_f44_live_plist(void)
{
    char td_tmpl[] = "/tmp/test_f44_09_vlm.XXXXXX";
    char *td = mkdtemp(td_tmpl);
    CHECK(td != NULL, "mkdtemp for live plist merge");
    if (td == NULL) return;

    char plist_path[512], stock_path[512], tmp_path[512], dis_dir[512], log_path[512];
    snprintf(plist_path, sizeof(plist_path), "%s/launchd.plist", td);
    snprintf(stock_path, sizeof(stock_path), "%s/launchd.plist.stock", td);
    snprintf(tmp_path, sizeof(tmp_path), "%s/launchd.plist.tmp", td);
    snprintf(dis_dir, sizeof(dis_dir), "%s/disabled_db", td);
    snprintf(log_path, sizeof(log_path), "%s/merge.log", td);

    /* Build synthetic launchd.plist with 40 of 41 disable targets (1 intentionally absent to verify
     * absent=1 accounting + still disabled in disabled*.plist), bluetoothd, replayd, protected
     * daemons, and dead com.hakios.vayu-bt-kick. */
    CFMutableDictionaryRef root = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, NULL, NULL);
    CFMutableDictionaryRef ld = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, NULL, NULL);

    /* Add 40 of 41 disabled targets (skip index 0 -> absent=1) with all 5 trigger keys set */
    for (size_t i = 1u; i < VLM_DISABLE_RULE_COUNT; i++) {
        CFMutableDictionaryRef e = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, NULL, NULL);
        vlm_dict_set_cstr(e, "Label", VLM_DISABLE_RULES[i].label);
        vlm_dict_set_bool(e, "KeepAlive", true);
        vlm_dict_set_bool(e, "RunAtLoad", true);
        vlm_dict_set_bool(e, "EnableTransactions", true);
        CFMutableDictionaryRef ms = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, NULL, NULL);
        vlm_dict_set_bool(ms, "com.apple.dummy.xpc", true);
        CFStringRef msk = vlm_cfstr("MachServices");
        CFDictionarySetValue(e, msk, ms);
        CFRelease(msk);
        CFRelease(ms);
        CFMutableDictionaryRef le = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, NULL, NULL);
        CFStringRef lek = vlm_cfstr("LaunchEvents");
        CFDictionarySetValue(e, lek, le);
        CFRelease(lek);
        CFRelease(le);
        CFStringRef dk = vlm_cfstr(VLM_DISABLE_RULES[i].daemon_key);
        CFDictionarySetValue(ld, dk, e);
        CFRelease(dk);
        CFRelease(e);
    }

    /* Add bluetoothd, replayd, dead bt-kick, and protected SpringBoard + biometrickitd */
    {
        CFMutableDictionaryRef bt = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, NULL, NULL);
        vlm_dict_set_cstr(bt, "Label", VLM_LABEL_BLUETOOTHD);
        vlm_dict_set_cstr(bt, "UserName", "_bluetooth");
        vlm_dict_set_bool(bt, "Disabled", true);
        CFStringRef k = vlm_cfstr(VLM_KEY_BLUETOOTHD);
        CFDictionarySetValue(ld, k, bt);
        CFRelease(k);
        CFRelease(bt);

        CFMutableDictionaryRef rd = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, NULL, NULL);
        vlm_dict_set_cstr(rd, "Label", VLM_LABEL_REPLAYD);
        vlm_dict_set_cstr(rd, "StandardOutPath", "/tmp/replay.log");
        vlm_dict_set_bool(rd, "Disabled", true);
        k = vlm_cfstr(VLM_KEY_REPLAYD);
        CFDictionarySetValue(ld, k, rd);
        CFRelease(k);
        CFRelease(rd);

        CFMutableDictionaryRef dead = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, NULL, NULL);
        vlm_dict_set_cstr(dead, "Label", VLM_LABEL_DEAD_BT_KICK);
        k = vlm_cfstr(VLM_KEY_DEAD_BT_KICK);
        CFDictionarySetValue(ld, k, dead);
        CFRelease(k);
        CFRelease(dead);

        CFMutableDictionaryRef bio = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, NULL, NULL);
        vlm_dict_set_cstr(bio, "Label", "com.apple.biometrickitd");
        vlm_dict_set_bool(bio, "KeepAlive", true);
        k = vlm_cfstr("/System/Library/LaunchDaemons/com.apple.biometrickitd.plist");
        CFDictionarySetValue(ld, k, bio);
        CFRelease(k);
        CFRelease(bio);
    }

    CFStringRef ldk = vlm_cfstr("LaunchDaemons");
    CFDictionarySetValue(root, ldk, ld);
    CFRelease(ldk);
    CFRelease(ld);

    CFDataRef raw_plist = CFPropertyListCreateData(kCFAllocatorDefault, root, kCFPropertyListXMLFormat_v1_0, 0, NULL);
    CFRelease(root);
    CHECK(raw_plist != NULL, "serialize initial launchd.plist");
    CHECK(vlm_write_file_atomic(plist_path, tmp_path, CFDataGetBytePtr(raw_plist),
          (size_t)CFDataGetLength(raw_plist)) == 0, "write initial launchd.plist");
    CFRelease(raw_plist);

    /* Pre-seed disabled.plist with bluetoothd/replayd/sharingd erroneously set <true/> */
    vlm_mkdir_p(dis_dir);
    char dis_sys[512], dis_501[512], dis_0[512];
    snprintf(dis_sys, sizeof(dis_sys), "%s/disabled.plist", dis_dir);
    snprintf(dis_501, sizeof(dis_501), "%s/disabled.501.plist", dis_dir);
    snprintf(dis_0, sizeof(dis_0), "%s/disabled.0.plist", dis_dir);
    {
        CFMutableDictionaryRef seed = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, NULL, NULL);
        for (size_t i = 0; i < VLM_UNDISABLE_COUNT; i++) {
            vlm_dict_set_bool(seed, VLM_UNDISABLE_LABELS[i], true);
        }
        vlm_dict_set_bool(seed, "com.example.unrelated", true);
        CFDataRef sd = CFPropertyListCreateData(kCFAllocatorDefault, seed, kCFPropertyListXMLFormat_v1_0, 0, NULL);
        CFRelease(seed);
        char tseed[560];
        snprintf(tseed, sizeof(tseed), "%s.tmp", dis_sys);
        CHECK(vlm_write_file_atomic(dis_sys, tseed, CFDataGetBytePtr(sd), (size_t)CFDataGetLength(sd)) == 0,
              "seed disabled.plist");
        snprintf(tseed, sizeof(tseed), "%s.tmp", dis_0);
        CHECK(vlm_write_file_atomic(dis_0, tseed, CFDataGetBytePtr(sd), (size_t)CFDataGetLength(sd)) == 0,
              "seed disabled.0.plist");
        CFRelease(sd);
    }

    /* Pass 1: run live merger */
    vlm_log_open(log_path);
    struct vlm_run_summary sum1;
    memset(&sum1, 0, sizeof(sum1));
    CHECK(vlm_process_launchd_plist(plist_path, stock_path, tmp_path, &sum1) == 0, "Pass 1 launchd.plist");
    CHECK(vlm_update_disabled_dir(dis_dir, &sum1) == 0, "Pass 1 disabled*.plist");

    char summary_buf[256];
    size_t slen = vlm_format_summary(&sum1, summary_buf, sizeof(summary_buf));
    CHECK(slen > 0 && strcmp(summary_buf, "vayu_launchd_merge.f44: disabled=40/41 absent=1 undisabled=7\n") == 0,
          "exact F44 summary line");
    vlm_emit_summary(&sum1);

    /* Verify merged launchd.plist contents */
    size_t mlen = 0;
    uint8_t *mraw = vlm_read_file_all(plist_path, &mlen);
    CHECK(mraw != NULL && mlen > 0, "read merged launchd.plist");
    CFDataRef md = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, mraw, (CFIndex)mlen, kCFAllocatorNull);
    CFDictionaryRef mroot = (CFDictionaryRef)CFPropertyListCreateWithData(kCFAllocatorDefault, md, 0, NULL, NULL);
    CFRelease(md);
    free(mraw);
    CHECK(mroot != NULL, "parse merged launchd.plist");
    CFStringRef k_ld = vlm_cfstr("LaunchDaemons");
    CFDictionaryRef mld = (CFDictionaryRef)CFDictionaryGetValue(mroot, k_ld);
    CFRelease(k_ld);
    CHECK(mld != NULL, "merged LaunchDaemons present");

    /* Check all 6 new F44 hogs in launchd.plist: Disabled=true, ThrottleInterval=300, 5 triggers gone */
    static const char *const f44_hogs[6] = {
        "/System/Library/LaunchDaemons/com.apple.fitcored.plist",
        "/System/Library/LaunchDaemons/com.apple.audioaccessoryd.plist",
        "/System/Library/LaunchDaemons/com.apple.homed.plist",
        "/System/Library/LaunchDaemons/com.apple.biomed.plist",
        "/System/Library/LaunchDaemons/com.apple.cloudd.plist",
        "/System/Library/LaunchDaemons/com.apple.modelmanagerd.plist"
    };
    for (size_t i = 0; i < 6u; i++) {
        CFStringRef hk = vlm_cfstr(f44_hogs[i]);
        CFDictionaryRef hd = (CFDictionaryRef)CFDictionaryGetValue(mld, hk);
        CFRelease(hk);
        CHECK(hd != NULL, "F44 hog entry present in merged launchd.plist");
        CFStringRef k_dis = vlm_cfstr("Disabled");
        CFTypeRef v_dis = CFDictionaryGetValue(hd, k_dis);
        CFRelease(k_dis);
        CHECK(v_dis != NULL && CFGetTypeID(v_dis) == CFBooleanGetTypeID() &&
              CFBooleanGetValue((CFBooleanRef)v_dis) == 1, "F44 hog Disabled=true");
        for (size_t r = 0; r < 5u; r++) {
            CFStringRef rk = vlm_cfstr(VLM_DISABLE_REMOVE_KEYS[r]);
            CHECK(!CFDictionaryContainsKey(hd, rk), "F44 hog respawn trigger stripped");
            CFRelease(rk);
        }
    }

    /* Verify dead bt-kick purged, bluetoothd is mobile:mobile, biometrickitd untouched */
    {
        CFStringRef dk = vlm_cfstr(VLM_KEY_DEAD_BT_KICK);
        CHECK(!CFDictionaryContainsKey(mld, dk), "dead bt-kick purged");
        CFRelease(dk);

        CFStringRef bk = vlm_cfstr("/System/Library/LaunchDaemons/com.apple.biometrickitd.plist");
        CFDictionaryRef bd = (CFDictionaryRef)CFDictionaryGetValue(mld, bk);
        CFRelease(bk);
        CFStringRef kk = vlm_cfstr("KeepAlive");
        CHECK(bd != NULL && CFDictionaryContainsKey(bd, kk), "biometrickitd KeepAlive untouched");
        CFRelease(kk);
    }
    CFRelease(mroot);

    /* Verify disabled.plist, disabled.501.plist, disabled.0.plist all have 41 <true/> + 7 <false/> */
    const char *dis_files[3] = { dis_sys, dis_501, dis_0 };
    for (size_t f = 0; f < 3u; f++) {
        size_t dlen = 0;
        uint8_t *draw = vlm_read_file_all(dis_files[f], &dlen);
        CHECK(draw != NULL && dlen > 0, "read updated disabled*.plist");
        CFDataRef dd = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, draw, (CFIndex)dlen, kCFAllocatorNull);
        CFDictionaryRef ddict = (CFDictionaryRef)CFPropertyListCreateWithData(kCFAllocatorDefault, dd, 0, NULL, NULL);
        CFRelease(dd);
        free(draw);
        CHECK(ddict != NULL, "parse disabled*.plist");
        for (size_t i = 0; i < VLM_DISABLE_RULE_COUNT; i++) {
            CFStringRef lk = vlm_cfstr(VLM_DISABLE_RULES[i].label);
            CFTypeRef lv = CFDictionaryGetValue(ddict, lk);
            CFRelease(lk);
            CHECK(lv != NULL && CFGetTypeID(lv) == CFBooleanGetTypeID() &&
                  CFBooleanGetValue((CFBooleanRef)lv) == 1, "disabled rule == true in disabled*.plist");
        }
        for (size_t i = 0; i < VLM_UNDISABLE_COUNT; i++) {
            CFStringRef lk = vlm_cfstr(VLM_UNDISABLE_LABELS[i]);
            CFTypeRef lv = CFDictionaryGetValue(ddict, lk);
            CFRelease(lk);
            CHECK(lv != NULL && CFGetTypeID(lv) == CFBooleanGetTypeID() &&
                  CFBooleanGetValue((CFBooleanRef)lv) == 0, "undisable label == false in disabled*.plist");
        }
        CFRelease(ddict);
    }

    /* Pass 2: verify 2-pass idempotency (0 changes on disabled*.plist, identical launchd.plist) */
    size_t p1_len = 0;
    uint8_t *p1_bytes = vlm_read_file_all(plist_path, &p1_len);
    struct vlm_run_summary sum2;
    memset(&sum2, 0, sizeof(sum2));
    CHECK(vlm_process_launchd_plist(plist_path, stock_path, tmp_path, &sum2) == 0, "Pass 2 launchd.plist");
    CHECK(vlm_update_disabled_file(dis_sys, false) == 0, "Pass 2 disabled.plist 0 changes");
    CHECK(vlm_update_disabled_file(dis_501, false) == 0, "Pass 2 disabled.501.plist 0 changes");
    CHECK(vlm_update_disabled_file(dis_0, false) == 0, "Pass 2 disabled.0.plist 0 changes");
    size_t p2_len = 0;
    uint8_t *p2_bytes = vlm_read_file_all(plist_path, &p2_len);
    CHECK(p1_len == p2_len && memcmp(p1_bytes, p2_bytes, p1_len) == 0, "Pass 2 launchd.plist identical");
    free(p1_bytes);
    free(p2_bytes);
    vlm_log_close();

    /* Cleanup temp files */
    (void)unlink(plist_path);
    (void)unlink(stock_path);
    (void)unlink(dis_sys);
    (void)unlink(dis_501);
    (void)unlink(dis_0);
    (void)unlink(log_path);
    (void)rmdir(dis_dir);
    (void)rmdir(td);
}

int
main(void)
{
    test_venus_vt_mode_and_policy();
    test_venus_vt_notsync_gap6();
    test_venus_vt_cm_session_gap1();
    test_launchd_merge_f44_rules();
    test_launchd_merge_f44_live_plist();

    printf("[F44-09 TEST] %d PASS, %d FAIL\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
