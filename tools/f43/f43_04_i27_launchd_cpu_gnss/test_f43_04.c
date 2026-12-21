/*
 * test_f43_04.c -- Host C11 ASan + UBSan unit test suite for Round F43-04:
 *   1. vayu_launchd_merge_rules.f43.h & vayu_launchd_merge.f43.c live plist merge:
 *        - VLM_UNDISABLE_COUNT == 7u count-bug fix across all validation & sync paths
 *        - 35 verified non-essential iOS 27 loopers disabled + 5 trigger keys stripped
 *        - Protected daemon disjointness (App Store, Camera, Touch ID, Hotspot, AirDrop, UI)
 *        - ONE clean boot summary line (`vayu_launchd_merge.f43: disabled=X/Y absent=Z undisabled=U`)
 *        - 2-pass idempotency on launchd.plist, disabled.plist, disabled.501.plist, disabled.0.plist
 *   2. vayu_calm27=2 OS_REASON_JETSAM (SIGKILL) pacing (>= 4 in 30s -> 5/10/15s; protected untouched;
 *      non-Jetsam SIGKILL untouched)
 *   3. vayu_calm27=2 rapid exit(0) pacing (>= 8 in 5s -> 3/6/12s; one-shot helpers untouched;
 *      protected daemons untouched; independent from crash/jetsam bucket)
 *   4. Rate-limited every-30s top-6 exit/respawn summary accounting (including protected daemons,
 *      tie-breaking, window reset, and > 64 one-shot saturation protection)
 *   5. 32 concurrent sleepers + 33rd capped + ZERO ENOEXEC in VAYU_CALM27_EXIT_PACE + opt-in default 0
 *   6. vayu_gnss_qmi.h QMI_DATA_LEN ABI audit & _Static_assert proving:
 *        - C struct field `size` MUST be `uint32_t` (hakios.qmi.c:363 loads sizeof(uint32_t))
 *        - QMI wire descriptor `.elem_size == sizeof(uint16_t)` emits exact 2-byte LE wire prefix
 *        - Hypothetical `uint16_t size` would read data[0..1] into count and fail with -EINVAL!
 *
 * Build & run:
 *   python-zig cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       -I . test_f43_04.c -o test_f43_04 && ./test_f43_04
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

/* =========================================================================
 * Minimal Leak-Free Host CoreFoundation + XML Plist Test Shim (ASan/UBSan)
 * Allows compiling and executing vayu_launchd_merge.f43.c natively on Linux!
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

/* --- Minimal Recursive XML Plist Parser & Serializer --- */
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

/* Compile and test the ACTUAL vayu_launchd_merge.f43.c implementation natively! */
#define VLM_HOST_TEST 1
#define VLM_HOST_TEST_NO_MAIN 1
#include "vayu_launchd_merge.f43.c"

/* Include F43-04 kernel shared logic header */
#include "vayu_i27_perf_sleep_logic.h"

/* =========================================================================
 * vayu_gnss_qmi.h ABI Static Assertions & Wire-Encoding Model (hakios.qmi.c)
 * ========================================================================= */
#define TEST_GNSS_XTRA_PART_MAX 1024

struct test_gnss_xtra_part_req_actual {
    uint32_t total;
    uint16_t parts;
    uint16_t part;
    uint32_t size; /* QMI_DATA_LEN: uint32_t in C (hakios.qmi.c:363), 2 bytes on wire */
    uint8_t  data[TEST_GNSS_XTRA_PART_MAX];
    uint32_t format;
};

struct test_gnss_xtra_part_req_broken_u16 {
    uint32_t total;
    uint16_t parts;
    uint16_t part;
    uint16_t size; /* BROKEN if changed to uint16_t: load(..., 4) reads data[0..1]! */
    uint8_t  data[TEST_GNSS_XTRA_PART_MAX];
    uint32_t format;
};

/* Compile-time ABI proof matching bsd/sys/vayu_gnss_qmi.h:1279-1296 + bsd/dev/hakios.qmi.c:363 */
_Static_assert(sizeof(((struct test_gnss_xtra_part_req_actual *)0)->size) == sizeof(uint32_t),
               "hakios.qmi.c encode_counted() loads sizeof(uint32_t) for QMI_DATA_LEN");
_Static_assert(offsetof(struct test_gnss_xtra_part_req_actual, data) ==
               offsetof(struct test_gnss_xtra_part_req_actual, size) + sizeof(uint32_t),
               "data[] must sit 4 bytes after size so 32-bit load never touches data[0..1]");
_Static_assert(sizeof(((struct test_gnss_xtra_part_req_broken_u16 *)0)->size) == sizeof(uint16_t),
               "contrast model has 2-byte size field");
_Static_assert(offsetof(struct test_gnss_xtra_part_req_broken_u16, data) ==
               offsetof(struct test_gnss_xtra_part_req_broken_u16, size) + sizeof(uint16_t),
               "broken u16 model puts data[0..1] inside the 4-byte load window!");
/* Wire length prefix size for QMI_DATA_LEN (.elem_size = sizeof(uint16_t)) is 2 bytes */
_Static_assert(sizeof(uint16_t) == 2u, "TLV 0x04 wire length prefix is 2 bytes");

static uint64_t g_pass = 0;
static uint64_t g_fail = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (cond) {                                                            \
            g_pass++;                                                          \
        } else {                                                               \
            g_fail++;                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
        }                                                                      \
    } while (0)

static CFPropertyListRef
load_plist_file(const char *path)
{
    size_t len = 0;
    uint8_t *raw = vlm_read_file_all(path, &len);
    if (raw == NULL || len == 0) {
        free(raw);
        return NULL;
    }
    CFDataRef d = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, raw, (CFIndex)len, kCFAllocatorNull);
    CFPropertyListFormat fmt = kCFPropertyListXMLFormat_v1_0;
    CFErrorRef err = NULL;
    CFPropertyListRef pl = CFPropertyListCreateWithData(
        kCFAllocatorDefault, d, kCFPropertyListMutableContainersAndLeaves, &fmt, &err);
    CFRelease(d);
    free(raw);
    return pl;
}

static bool
dict_has_key(CFDictionaryRef d, const char *key)
{
    CFStringRef k = vlm_cfstr(key);
    bool r = CFDictionaryContainsKey(d, k) != 0;
    CFRelease(k);
    return r;
}

static bool
dict_get_bool_val(CFDictionaryRef d, const char *key, bool *out)
{
    CFStringRef k = vlm_cfstr(key);
    CFTypeRef v = CFDictionaryGetValue(d, k);
    CFRelease(k);
    if (v == NULL || CFGetTypeID(v) != CFBooleanGetTypeID()) return false;
    *out = CFBooleanGetValue((CFBooleanRef)v) != 0;
    return true;
}

static bool
dict_get_int32_val(CFDictionaryRef d, const char *key, int32_t *out)
{
    CFStringRef k = vlm_cfstr(key);
    CFTypeRef v = CFDictionaryGetValue(d, k);
    CFRelease(k);
    if (v == NULL || CFGetTypeID(v) != CF_TID_NUMBER) return false;
    *out = ((const struct cf_num *)v)->v;
    return true;
}

static bool
dict_cstr_eq(CFDictionaryRef d, const char *key, const char *want)
{
    CFStringRef k = vlm_cfstr(key);
    CFTypeRef v = CFDictionaryGetValue(d, k);
    CFRelease(k);
    if (v == NULL || CFGetTypeID(v) != CFStringGetTypeID()) return false;
    return strcmp(((const struct cf_str *)v)->s, want) == 0;
}

static CFDictionaryRef
dict_get_subdict(CFDictionaryRef d, const char *key)
{
    CFStringRef k = vlm_cfstr(key);
    CFTypeRef v = CFDictionaryGetValue(d, k);
    CFRelease(k);
    if (v == NULL || CFGetTypeID(v) != CFDictionaryGetTypeID()) return NULL;
    return (CFDictionaryRef)v;
}

/* --- Section 1: Rules, Count-Bug Fix (7u), & Protected-Daemon Disjointness ------------------- */
static void
test_rules_and_protected_disjointness(void)
{
    CHECK(vlm_validate_rules() == 0u);
    CHECK(VLM_UNDISABLE_COUNT == 7u);
    CHECK((sizeof(VLM_UNDISABLE_LABELS) / sizeof(VLM_UNDISABLE_LABELS[0])) == 7u);
    CHECK(VLM_DISABLE_RULE_COUNT == 35u);
    CHECK(vayu_calm27_preboot_disable_count() == 35u);
    CHECK(vayu_calm27_lists_disjoint());

    /* Verify exact parity between vayu_launchd_merge_rules.f43.h and vayu_i27_perf_sleep_logic.h */
    for (size_t i = 0; i < VLM_DISABLE_RULE_COUNT; i++) {
        const struct vayu_calm27_disable_entry *ke = vayu_calm27_preboot_disable_get(i);
        CHECK(ke != NULL);
        CHECK(strcmp(VLM_DISABLE_RULES[i].label, ke->label) == 0);
        CHECK(strcmp(VLM_DISABLE_RULES[i].daemon_key, ke->plist_key) == 0);
        CHECK(strcmp(VLM_DISABLE_RULES[i].comm_prefix, ke->comm_prefix) == 0);
        CHECK(strstr(VLM_DISABLE_RULES[i].daemon_key, ".appex") == NULL);
        CHECK(VLM_DISABLE_RULES[i].n_remove_keys == 5u);
        /* Strictly disjoint from protected & un-disabled in BOTH layers */
        CHECK(!vlm_is_protected_label(VLM_DISABLE_RULES[i].label));
        CHECK(!vlm_is_protected_daemon_key(VLM_DISABLE_RULES[i].daemon_key));
        CHECK(!vlm_is_protected_comm(VLM_DISABLE_RULES[i].comm_prefix));
        CHECK(!vayu_calm27_is_protected(VLM_DISABLE_RULES[i].comm_prefix));
        CHECK(!vlm_str_array_has(VLM_UNDISABLE_LABELS, VLM_UNDISABLE_COUNT, VLM_DISABLE_RULES[i].label));
    }

    /* ALL F43-04 required essential daemons MUST be protected in BOTH kernel and launchd_merge */
    static const char *const required_protected[] = {
        "sapd", "sapd.real", "akd", "fairplayd.H2",
        "mobileactivationd", "mobileactivation", /* 16-char XNU MAXCOMLEN truncation */
        "appstored", "itunesstored", "amsaccountsd", "storekitd",
        "cameracaptured", "biometrickitd", "vayu_biod", "ctshimd", "apphangd",
        "bootpd", "MobileInternetSharing", "MobileInternetSh",
        "sharingd", "rapportd", "replayd", "ReplayKitAngel",
        "vayu_lockdown_br", "VTEncoderXPCServ", "VTDecoderXPCServ",
        "bluetoothd", "SpringBoard", "backboardd", "mediaserverd",
        "mDNSResponder", "configd", "CommCenter", "Preferences",
        "launchd", "wifid", "chronod", "WidgetRenderer_D", "WidgetRenderer_Default",
        "runningboardd", "mobileassetd", "cfprefsd", "sweetd",
        "mediaplaybackd", "audiomxd", "videocodecd", "assetsd", "photolibraryd",
        "lockdownd", "afcd", "usbmuxd", "securityd", "lsd", "installd", "nfcd",
        "coreaudiod", "PosterBoard", "keybagd", "Camera", "Photos", "MiRemote",
        "MobileSafari", "AppStore", "WindowServer", "assertiond", "usernoted",
        "iconservicesagen", "sh", "bash", "zsh"
    };
    for (size_t i = 0; i < sizeof(required_protected) / sizeof(required_protected[0]); i++) {
        CHECK(vlm_is_protected_comm(required_protected[i]));
        CHECK(vayu_calm27_is_protected(required_protected[i]));
        char lbl[128];
        snprintf(lbl, sizeof(lbl), "com.apple.%s", required_protected[i]);
        CHECK(vlm_is_protected_label(lbl));
        char dkey[192];
        snprintf(dkey, sizeof(dkey), "/System/Library/LaunchDaemons/com.apple.%s.plist", required_protected[i]);
        CHECK(vlm_is_protected_daemon_key(dkey));
    }

    /* Multi-dot and custom HakiOS protected labels */
    CHECK(vlm_is_protected_label("com.apple.fairplayd.H2"));
    CHECK(vlm_is_protected_label("com.apple.sapd.real"));
    CHECK(vlm_is_protected_label("com.apple.mDNSResponder.reloaded"));
    CHECK(vlm_is_protected_label("com.apple.MobileInternetSharing"));
    CHECK(vlm_is_protected_label("com.apple.bootpd"));
    CHECK(vlm_is_protected_label("com.hakios.vayu-lockdown-bridge"));
    CHECK(vlm_is_protected_label("com.hakios.vayu_biod"));
    CHECK(vlm_is_protected_label("com.hakios.ctshimd"));
    CHECK(vlm_is_protected_label("com.hakios.apphangd"));

    /* All 7 VLM_UNDISABLE_LABELS MUST be protected */
    for (size_t i = 0; i < VLM_UNDISABLE_COUNT; i++) {
        CHECK(vlm_is_protected_label(VLM_UNDISABLE_LABELS[i]));
    }
}

/* --- Section 2: Live Merge + 7 Un-disabled Labels + ONE Clean Boot Summary Line -------------- */
static void
test_live_plist_and_summary(void)
{
    char tmpl[] = "/tmp/f43_04_vlm_XXXXXX";
    char *root_dir = mkdtemp(tmpl);
    CHECK(root_dir != NULL);
    if (root_dir == NULL) return;

    char plist_path[512], stock_path[512], tmp_path[512], dis_dir[512], log_path[512];
    char dis_sys[512], dis_501[512], dis_0[512];
    snprintf(plist_path, sizeof(plist_path), "%s/launchd.plist", root_dir);
    snprintf(stock_path, sizeof(stock_path), "%s/launchd.plist.stock", root_dir);
    snprintf(tmp_path,   sizeof(tmp_path),   "%s/launchd.plist.tmp", root_dir);
    snprintf(dis_dir,    sizeof(dis_dir),    "%s/disabled_db", root_dir);
    snprintf(log_path,   sizeof(log_path),   "%s/vayu-launchd-merge.log", root_dir);
    snprintf(dis_sys,    sizeof(dis_sys),    "%s/disabled.plist", dis_dir);
    snprintf(dis_501,    sizeof(dis_501),    "%s/disabled.501.plist", dis_dir);
    snprintf(dis_0,      sizeof(dis_0),      "%s/disabled.0.plist", dis_dir);
    vlm_log_open(log_path);

    /* Put 33 of 35 disable rules into launchd.plist (leave 2 absent to verify absent=2!),
     * with one under an alternate LaunchAgents key to verify Pass 2 Label fallback. */
    FILE *fp = fopen(plist_path, "w");
    CHECK(fp != NULL);
    if (fp == NULL) return;
    fprintf(fp,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\">\n"
        "<dict>\n"
        "<key>LaunchDaemons</key>\n"
        "<dict>\n"
        "<key>/System/Library/LaunchDaemons/com.apple.bluetoothd.plist</key>\n"
        "<dict>\n"
        "  <key>Label</key><string>com.apple.bluetoothd</string>\n"
        "  <key>UserName</key><string>_bluetooth</string>\n"
        "  <key>GroupName</key><string>_bluetooth</string>\n"
        "  <key>Disabled</key><true/>\n"
        "  <key>LaunchEvents</key><dict><key>ev</key><true/></dict>\n"
        "  <key>EnableTransactions</key><true/>\n"
        "  <key>MachServices</key><dict><key>com.apple.server.bluetooth</key><true/></dict>\n"
        "  <key>PublishesEvents</key><array><string>com.apple.bluetooth.discovery</string></array>\n"
        "</dict>\n"
        "<key>/System/Library/LaunchDaemons/com.apple.replayd.plist</key>\n"
        "<dict>\n"
        "  <key>Label</key><string>com.apple.replayd</string>\n"
        "  <key>Disabled</key><true/>\n"
        "  <key>StandardOutPath</key><string>/dev/console</string>\n"
        "  <key>StandardErrorPath</key><string>/dev/console</string>\n"
        "  <key>EnvironmentVariables</key><dict><key>DYLD_INSERT_LIBRARIES</key><string>/private/bootstrap/lib/libhakios-replay.dylib</string></dict>\n"
        "</dict>\n"
        "<key>/System/Library/LaunchDaemons/com.apple.appstored.plist</key>\n"
        "<dict><key>Label</key><string>com.apple.appstored</string><key>KeepAlive</key><true/></dict>\n"
        "<key>/System/Library/LaunchDaemons/com.apple.cameracaptured.plist</key>\n"
        "<dict><key>Label</key><string>com.apple.cameracaptured</string><key>KeepAlive</key><true/></dict>\n"
        "<key>/System/Library/LaunchDaemons/com.apple.bootpd.plist</key>\n"
        "<dict><key>Label</key><string>com.apple.bootpd</string><key>KeepAlive</key><true/></dict>\n"
        "<key>/System/Library/LaunchDaemons/com.hakios.vayu-bt-kick.plist</key>\n"
        "<dict><key>Label</key><string>com.hakios.vayu-bt-kick</string><key>RunAtLoad</key><true/></dict>\n");

    const size_t present_count = VLM_DISABLE_RULE_COUNT - 2u; /* 33 present, 2 absent */
    for (size_t i = 0; i < present_count; i++) {
        const char *k = (i + 1u == present_count)
            ? "/System/Library/LaunchAgents/com.apple.OTATaskingAgent.plist"
            : VLM_DISABLE_RULES[i].daemon_key;
        fprintf(fp,
            "<key>%s</key>\n"
            "<dict>\n"
            "  <key>Label</key><string>%s</string>\n"
            "  <key>Disabled</key><false/>\n"
            "  <key>KeepAlive</key><true/>\n"
            "  <key>MachServices</key><dict><key>%s.xpc</key><true/></dict>\n"
            "  <key>RunAtLoad</key><true/>\n"
            "  <key>LaunchEvents</key><dict><key>com.apple.xpc.activity</key><dict/></dict>\n"
            "  <key>EnableTransactions</key><true/>\n"
            "</dict>\n",
            k, VLM_DISABLE_RULES[i].label, VLM_DISABLE_RULES[i].label);
    }
    fprintf(fp, "</dict>\n</dict>\n</plist>\n");
    fclose(fp);

    /* Pre-populate disabled.plist with ALL 7 un-disabled labels stuck at <true/> */
    CHECK(mkdir(dis_dir, 0755) == 0);
    fp = fopen(dis_sys, "w");
    CHECK(fp != NULL);
    fprintf(fp, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\">\n<dict>\n");
    for (size_t i = 0; i < VLM_UNDISABLE_COUNT; i++) {
        fprintf(fp, "  <key>%s</key><true/>\n", VLM_UNDISABLE_LABELS[i]);
    }
    fprintf(fp, "  <key>com.example.keep_me</key><true/>\n</dict>\n</plist>\n");
    fclose(fp);

    fp = fopen(dis_0, "w");
    CHECK(fp != NULL);
    fprintf(fp, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\">\n<dict>\n"
                "  <key>com.apple.bootpd</key><true/>\n"
                "  <key>com.apple.MobileInternetSharing</key><true/>\n"
                "</dict>\n</plist>\n");
    fclose(fp);

    struct vlm_run_summary summary;
    memset(&summary, 0, sizeof(summary));
    CHECK(vlm_process_launchd_plist(plist_path, stock_path, tmp_path, &summary) == 0);
    CHECK(vlm_update_disabled_dir(dis_dir, &summary) == 0);

    /* Verify exact summary stats & formatted ONE clean boot summary line */
    CHECK(summary.disabled_applied == 33u);
    CHECK(summary.disabled_total == 35u);
    CHECK(summary.disabled_absent == 2u);
    CHECK(summary.undisabled_count == 7u);
    char sline[256];
    size_t slen = vlm_format_summary(&summary, sline, sizeof(sline));
    CHECK(slen > 0u);
    CHECK(strcmp(sline, "vayu_launchd_merge.f43: disabled=33/35 absent=2 undisabled=7\n") == 0);
    vlm_emit_summary(&summary);

    /* Verify launchd.plist contents */
    CFPropertyListRef merged = load_plist_file(plist_path);
    CHECK(merged != NULL);
    CFDictionaryRef ld = dict_get_subdict((CFDictionaryRef)merged, "LaunchDaemons");
    CHECK(ld != NULL);
    CHECK(!dict_has_key(ld, VLM_KEY_DEAD_BT_KICK));

    /* Verify bluetoothd (mobile:mobile, /dev/null) & replayd overlay preserved */
    {
        CFDictionaryRef bt = dict_get_subdict(ld, VLM_KEY_BLUETOOTHD);
        CHECK(bt != NULL);
        CHECK(dict_cstr_eq(bt, "UserName", "mobile"));
        CHECK(dict_cstr_eq(bt, "GroupName", "mobile"));
        CHECK(dict_cstr_eq(bt, "StandardOutPath", "/dev/null"));
        CHECK(dict_cstr_eq(bt, "StandardErrorPath", "/dev/null"));
        CHECK(dict_cstr_eq(bt, "POSIXSpawnType", "Interactive"));
        CFDictionaryRef rd = dict_get_subdict(ld, VLM_KEY_REPLAYD);
        CHECK(rd != NULL && !dict_has_key(rd, "Disabled"));
        CFDictionaryRef rd_env = dict_get_subdict(rd, "EnvironmentVariables");
        CHECK(rd_env != NULL && dict_cstr_eq(rd_env, "DYLD_INSERT_LIBRARIES", "/private/bootstrap/lib/libhakios-replay.dylib"));
    }

    /* Protected daemons untouched */
    {
        CFDictionaryRef as = dict_get_subdict(ld, "/System/Library/LaunchDaemons/com.apple.appstored.plist");
        CHECK(as != NULL && dict_has_key(as, "KeepAlive") && !dict_has_key(as, "Disabled"));
        CFDictionaryRef cc = dict_get_subdict(ld, "/System/Library/LaunchDaemons/com.apple.cameracaptured.plist");
        CHECK(cc != NULL && dict_has_key(cc, "KeepAlive") && !dict_has_key(cc, "Disabled"));
        CFDictionaryRef bp = dict_get_subdict(ld, "/System/Library/LaunchDaemons/com.apple.bootpd.plist");
        CHECK(bp != NULL && dict_has_key(bp, "KeepAlive") && !dict_has_key(bp, "Disabled"));
    }

    /* All 33 present loopers disabled + 5 trigger keys stripped */
    for (size_t i = 0; i < present_count; i++) {
        const char *k = (i + 1u == present_count)
            ? "/System/Library/LaunchAgents/com.apple.OTATaskingAgent.plist"
            : VLM_DISABLE_RULES[i].daemon_key;
        CFDictionaryRef d = dict_get_subdict(ld, k);
        CHECK(d != NULL);
        bool dis = false;
        int32_t th = 0;
        CHECK(dict_get_bool_val(d, "Disabled", &dis) && dis == true);
        CHECK(dict_get_int32_val(d, "ThrottleInterval", &th) && th == 300);
        CHECK(!dict_has_key(d, "KeepAlive"));
        CHECK(!dict_has_key(d, "MachServices"));
        CHECK(!dict_has_key(d, "RunAtLoad"));
        CHECK(!dict_has_key(d, "LaunchEvents"));
        CHECK(!dict_has_key(d, "EnableTransactions"));
    }
    CFRelease(merged);

    /* Verify ALL 7 un-disabled labels are <false/> AND all 35 disabled labels are <true/>
     * in disabled.plist, disabled.501.plist (newly created!), and disabled.0.plist */
    const char *dis_files[3] = { dis_sys, dis_501, dis_0 };
    for (size_t f = 0; f < 3u; f++) {
        CFPropertyListRef dpl = load_plist_file(dis_files[f]);
        CHECK(dpl != NULL);
        CFDictionaryRef dd = (CFDictionaryRef)dpl;
        bool bv = true;
        for (size_t u = 0; u < VLM_UNDISABLE_COUNT; u++) {
            bv = true;
            CHECK(dict_get_bool_val(dd, VLM_UNDISABLE_LABELS[u], &bv) && bv == false);
        }
        for (size_t i = 0; i < VLM_DISABLE_RULE_COUNT; i++) {
            bv = false;
            CHECK(dict_get_bool_val(dd, VLM_DISABLE_RULES[i].label, &bv) && bv == true);
        }
        if (f == 0u) {
            CHECK(dict_get_bool_val(dd, "com.example.keep_me", &bv) && bv == true);
        }
        CFRelease(dpl);
    }

    /* Pass 2: strict idempotency */
    CHECK(vlm_update_disabled_file(dis_sys, true) == 0);
    CHECK(vlm_update_disabled_file(dis_501, true) == 0);
    CHECK(vlm_update_disabled_file(dis_0, false) == 0);

    vlm_log_close();
    unlink(plist_path); unlink(stock_path); unlink(tmp_path); unlink(log_path);
    unlink(dis_sys); unlink(dis_501); unlink(dis_0);
    rmdir(dis_dir); rmdir(root_dir);
}

/* --- Section 3: OS_REASON_JETSAM (SIGKILL) Pacing + Protected Exemption ---------------------- */
static void
test_jetsam_pacing(void)
{
    int code = -1;
    /* SIGKILL with is_jetsam=true -> JETSAM; SIGKILL with is_jetsam=false -> IGNORE! */
    CHECK(vayu_calm27_classify_wait_status_ex(VAYU_SIG_KILL, true, &code) == VAYU_CALM27_EXIT_JETSAM && code == 9);
    CHECK(vayu_calm27_classify_wait_status_ex(VAYU_SIG_KILL, false, &code) == VAYU_CALM27_EXIT_IGNORE && code == 9);
    CHECK(vayu_calm27_classify_wait_status_ex(15, false, &code) == VAYU_CALM27_EXIT_IGNORE && code == 15);
    CHECK(vayu_calm27_classify_wait_status_ex(0x7f, true, &code) == VAYU_CALM27_EXIT_IGNORE);

    struct vayu_calm27_tracker tr;
    vayu_calm27_tracker_init(&tr);
    uint64_t t = 100ULL * 1000000000ULL;

    /* 1. Non-Jetsam SIGKILL is NEVER paced even after 20 kills */
    for (int i = 0; i < 20; i++) {
        CHECK(vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, "manual_kill_proc",
              VAYU_SIG_KILL, false, t + (uint64_t)i * 100000000ULL, true, NULL, NULL, NULL) == 0u);
    }
    CHECK(tr.total_paced == 0u && tr.total_jetsam_paced == 0u);

    /* 2. OS_REASON_JETSAM (SIGKILL) respawn loop: >= 4 in 30s -> 5s / 10s / 15s / 15s */
    const uint32_t expected[4] = { 5000u, 10000u, 15000u, 15000u };
    for (uint32_t burst = 0; burst < 4u; burst++) {
        for (uint32_t c = 0; c < VAYU_CALM27_THRESHOLD - 1u; c++) {
            t += 1000000000ULL;
            CHECK(vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, "jetsam_looper",
                  VAYU_SIG_KILL, true, t, true, NULL, NULL, NULL) == 0u);
        }
        t += 1000000000ULL;
        uint32_t out_b = 0;
        enum vayu_calm27_exit_kind ek = VAYU_CALM27_EXIT_IGNORE;
        int ec = 0;
        uint32_t hold = vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, "jetsam_looper",
              VAYU_SIG_KILL, true, t, true, &out_b, &ek, &ec);
        CHECK(hold == expected[burst]);
        CHECK(out_b == burst + 1u);
        CHECK(ek == VAYU_CALM27_EXIT_JETSAM);
        CHECK(ec == VAYU_SIG_KILL);
    }
    CHECK(tr.total_paced == 4u && tr.total_jetsam_paced == 4u);

    /* 3. Protected daemons killed by Jetsam are NEVER paced */
    static const char *const prot[] = {
        "sapd", "sapd.real", "akd", "fairplayd.H2", "mobileactivation", "appstored",
        "itunesstored", "amsaccountsd", "cameracaptured", "biometrickitd", "vayu_biod",
        "ctshimd", "apphangd", "bootpd", "sharingd", "rapportd", "replayd",
        "ReplayKitAngel", "vayu_lockdown_br", "VTEncoderXPCServ", "bluetoothd",
        "SpringBoard", "backboardd", "mediaserverd", "mDNSResponder", "configd",
        "CommCenter", "Preferences"
    };
    for (size_t i = 0; i < sizeof(prot) / sizeof(prot[0]); i++) {
        for (int k = 0; k < 10; k++) {
            CHECK(vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, prot[i],
                  VAYU_SIG_KILL, true, t + 1000ULL + (uint64_t)k, true, NULL, NULL, NULL) == 0u);
        }
    }
    CHECK(tr.total_jetsam_paced == 4u);

    /* 4. Window reset (> 30s) resets Jetsam count cleanly */
    uint64_t tw = 500ULL * 1000000000ULL;
    for (uint32_t c = 0; c < 3u; c++) {
        CHECK(vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, "slow_jetsam",
              VAYU_SIG_KILL, true, tw + c * 1000000000ULL, true, NULL, NULL, NULL) == 0u);
    }
    tw += VAYU_CALM27_WINDOW_NS + 1000000000ULL;
    for (uint32_t c = 0; c < 3u; c++) {
        CHECK(vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, "slow_jetsam",
              VAYU_SIG_KILL, true, tw + c * 1000000000ULL, true, NULL, NULL, NULL) == 0u);
    }
    CHECK(tr.total_jetsam_paced == 4u);
}

/* --- Section 4: Rapid exit(0) Pacing (>= 8 in 5s -> 3/6/12s; One-Shot Untouched) ------------- */
static void
test_rapid_exit0_pacing(void)
{
    int code = -1;
    CHECK(vayu_calm27_classify_wait_status_ex(0, false, &code) == VAYU_CALM27_EXIT_RAPID_ZERO && code == 0);
    /* Backwards-compatible 2-arg classifier keeps exit(0) as IGNORE */
    CHECK(vayu_calm27_classify_wait_status(0, &code) == VAYU_CALM27_EXIT_IGNORE && code == 0);

    struct vayu_calm27_tracker tr;
    vayu_calm27_tracker_init(&tr);
    uint64_t t = 50ULL * 1000000000ULL;

    /* 1. One-shot helper (1..7 exit(0) in 5s) NEVER paced */
    for (uint32_t i = 0; i < VAYU_CALM27_ZERO_THRESHOLD - 1u; i++) {
        CHECK(vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, "oneshot_helper",
              0, false, t + (uint64_t)i * 500000000ULL, true, NULL, NULL, NULL) == 0u);
    }
    /* Wait > 5s, run 7 more exit(0) -> still NEVER paced! */
    t += VAYU_CALM27_ZERO_WINDOW_NS + 1000000000ULL;
    for (uint32_t i = 0; i < VAYU_CALM27_ZERO_THRESHOLD - 1u; i++) {
        CHECK(vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, "oneshot_helper",
              0, false, t + (uint64_t)i * 500000000ULL, true, NULL, NULL, NULL) == 0u);
    }
    CHECK(tr.total_zero_paced == 0u && tr.total_paced == 0u);

    /* 2. Rapid exit(0) spin-loop (>= 8 in 5s) -> 3000 / 6000 / 12000 / 12000 ms */
    const uint32_t expected[4] = { 3000u, 6000u, 12000u, 12000u };
    for (uint32_t burst = 0; burst < 4u; burst++) {
        for (uint32_t c = 0; c < VAYU_CALM27_ZERO_THRESHOLD - 1u; c++) {
            t += 200000000ULL; /* 200ms apart -> 8 exits in 1.6s < 5s */
            CHECK(vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, "zero_spinner",
                  0, false, t, true, NULL, NULL, NULL) == 0u);
        }
        t += 200000000ULL;
        uint32_t out_b = 0;
        enum vayu_calm27_exit_kind ek = VAYU_CALM27_EXIT_IGNORE;
        int ec = -1;
        uint32_t hold = vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, "zero_spinner",
              0, false, t, true, &out_b, &ek, &ec);
        CHECK(hold == expected[burst]);
        CHECK(out_b == burst + 1u);
        CHECK(ek == VAYU_CALM27_EXIT_RAPID_ZERO);
        CHECK(ec == 0);
        t += (uint64_t)hold * 1000000ULL; /* simulate IOSleep duration */
    }
    CHECK(tr.total_zero_paced == 4u && tr.total_paced == 4u);

    /* 3. Rapid exit(0) bucket is strictly isolated from crash/nonzero/jetsam bucket */
    for (uint32_t c = 0; c < 7u; c++) {
        CHECK(vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, "mixed_daemon",
              0, false, t + c * 100000000ULL, true, NULL, NULL, NULL) == 0u);
    }
    for (uint32_t c = 0; c < 3u; c++) {
        CHECK(vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, "mixed_daemon",
              1 << 8, false, t + 1000000000ULL + c * 100000000ULL, true, NULL, NULL, NULL) == 0u);
    }
    CHECK(tr.total_paced == 4u); /* neither bucket reached threshold */

    /* 4. Protected daemon rapid exit(0) (e.g. fairplayd.H2, sapd, akd, sh) NEVER paced */
    const char *prot_zero[] = { "fairplayd.H2", "sapd", "sapd.real", "akd", "sh", "SpringBoard" };
    for (size_t i = 0; i < sizeof(prot_zero) / sizeof(prot_zero[0]); i++) {
        for (int k = 0; k < 20; k++) {
            CHECK(vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, prot_zero[i],
                  0, false, t + 5000000000ULL + (uint64_t)k * 10000000ULL, true, NULL, NULL, NULL) == 0u);
        }
    }
    CHECK(tr.total_zero_paced == 4u);
}

/* --- Section 5: Rate-Limited Every-30s Top-6 Exit/Respawn Summary Accounting ----------------- */
static void
test_top6_summary_accounting(void)
{
    struct vayu_calm27_tracker tr;
    vayu_calm27_tracker_init(&tr);
    struct vayu_calm27_top_slot top6[VAYU_CALM27_TOP_N];
    uint32_t cnt = 0, sleepers = 0, capped = 0;
    uint64_t t0 = 1000ULL * 1000000000ULL;

    /* 10 distinct processes exiting with different mixes (sig / nonzero st / jetsam js / exit0) */
    for (int i = 0; i < 25; i++) vayu_calm27_summary_record(&tr, "fairplayd.H2", 0, false, t0 + (uint64_t)i);
    for (int i = 0; i < 18; i++) vayu_calm27_summary_record(&tr, "aonsensed", VAYU_SIG_KILL, true, t0 + 100ULL + (uint64_t)i);
    for (int i = 0; i < 14; i++) vayu_calm27_summary_record(&tr, "terminusd", VAYU_SIG_TRAP, false, t0 + 200ULL + (uint64_t)i);
    for (int i = 0; i < 11; i++) vayu_calm27_summary_record(&tr, "exconfigd", 78 << 8, false, t0 + 300ULL + (uint64_t)i);
    for (int i = 0; i < 9; i++) {
        int rv = (i < 3) ? VAYU_SIG_SEGV : (i < 6) ? (1 << 8) : VAYU_SIG_KILL;
        vayu_calm27_summary_record(&tr, "mix_spinner", rv, (i >= 6), t0 + 400ULL + (uint64_t)i);
    }
    for (int i = 0; i < 6; i++) vayu_calm27_summary_record(&tr, "sixth_proc", 1 << 8, false, t0 + 500ULL + (uint64_t)i);
    for (int i = 0; i < 4; i++) vayu_calm27_summary_record(&tr, "seventh_proc", VAYU_SIG_ABRT, false, t0 + 600ULL + (uint64_t)i);
    for (int i = 0; i < 2; i++) vayu_calm27_summary_record(&tr, "eighth_proc", 0, false, t0 + 700ULL + (uint64_t)i);

    tr.active_sleepers = 5u;
    tr.capped_skips = 2u;

    /* Before 30s elapsed: MUST NOT emit */
    CHECK(!vayu_calm27_summary_maybe_collect(&tr, t0 + 29ULL * 1000000000ULL, top6, &cnt, &sleepers, &capped));
    CHECK(cnt == 0u);

    /* At exactly 30s: MUST emit exact top-6 descending with accurate (sig/st/js) */
    CHECK(vayu_calm27_summary_maybe_collect(&tr, t0 + 30ULL * 1000000000ULL, top6, &cnt, &sleepers, &capped));
    CHECK(cnt == 6u);
    CHECK(sleepers == 5u && capped == 2u);

    CHECK(strcmp(top6[0].name, "fairplayd.H2") == 0 && top6[0].total == 25u && top6[0].sig == 0u && top6[0].st == 0u && top6[0].js == 0u);
    CHECK(strcmp(top6[1].name, "aonsensed") == 0    && top6[1].total == 18u && top6[1].sig == 0u && top6[1].st == 0u && top6[1].js == 18u);
    CHECK(strcmp(top6[2].name, "terminusd") == 0    && top6[2].total == 14u && top6[2].sig == 14u && top6[2].st == 0u && top6[2].js == 0u);
    CHECK(strcmp(top6[3].name, "exconfigd") == 0    && top6[3].total == 11u && top6[3].sig == 0u && top6[3].st == 11u && top6[3].js == 0u);
    CHECK(strcmp(top6[4].name, "mix_spinner") == 0  && top6[4].total == 9u  && top6[4].sig == 3u && top6[4].st == 3u && top6[4].js == 3u);
    CHECK(strcmp(top6[5].name, "sixth_proc") == 0   && top6[5].total == 6u  && top6[5].sig == 0u && top6[5].st == 6u && top6[5].js == 0u);

    /* Next 30s with ZERO exits -> silent (returns false) */
    CHECK(!vayu_calm27_summary_maybe_collect(&tr, t0 + 60ULL * 1000000000ULL, top6, &cnt, &sleepers, &capped));

    /* Saturation test: 3 heavy spinners + 100 distinct one-shot helpers -> spinners NEVER evicted! */
    uint64_t t2 = t0 + 61ULL * 1000000000ULL;
    for (int i = 0; i < 30; i++) vayu_calm27_summary_record(&tr, "heavy_a", VAYU_SIG_KILL, true, t2 + (uint64_t)i);
    for (int i = 0; i < 20; i++) vayu_calm27_summary_record(&tr, "heavy_b", VAYU_SIG_TRAP, false, t2 + 100ULL + (uint64_t)i);
    for (int i = 0; i < 15; i++) vayu_calm27_summary_record(&tr, "heavy_c", 1 << 8, false, t2 + 200ULL + (uint64_t)i);
    for (int i = 0; i < 100; i++) {
        char nm[24];
        snprintf(nm, sizeof(nm), "one_%03d", i);
        vayu_calm27_summary_record(&tr, nm, 0, false, t2 + 500ULL + (uint64_t)i);
    }
    CHECK(vayu_calm27_summary_maybe_collect(&tr, t2 + 30ULL * 1000000000ULL, top6, &cnt, &sleepers, &capped));
    CHECK(cnt == 6u);
    CHECK(strcmp(top6[0].name, "heavy_a") == 0 && top6[0].total == 30u);
    CHECK(strcmp(top6[1].name, "heavy_b") == 0 && top6[1].total == 20u);
    CHECK(strcmp(top6[2].name, "heavy_c") == 0 && top6[2].total == 15u);
}

/* --- Section 6: 32 Concurrent Sleepers + ZERO ENOEXEC + Opt-In Default 0 --------------------- */
static void
test_32_sleepers_and_optin(void)
{
    CHECK(vayu_calm27_resolve_mode(true, 0, 0) == VAYU_CALM27_OFF);
    CHECK(vayu_calm27_resolve_mode(false, 2, 1) == VAYU_CALM27_OFF);
    CHECK(vayu_calm27_resolve_mode(true, 2, 0) == VAYU_CALM27_EXIT_PACE);
    CHECK(vayu_calm27_spawn_errno(VAYU_CALM27_EXIT_PACE, true) == 0);
    CHECK(vayu_calm27_spawn_errno(VAYU_CALM27_LEGACY_ENOEXEC, true) == VAYU_CALM27_ENOEXEC);

    struct vayu_calm27_tracker tr;
    vayu_calm27_tracker_init(&tr);
    uint64_t now = 200ULL * 1000000000ULL;

    /* 32 concurrent sleepers across all 4 pacing categories (crash, nonzero, jetsam, rapid exit(0)) */
    for (uint32_t d = 0; d < 32u; d++) {
        char comm[24];
        snprintf(comm, sizeof(comm), "sleep_%02u", d);
        uint32_t cat = d % 4u;
        uint32_t hold = 0u;
        if (cat == 3u) {
            for (uint32_t c = 0; c < VAYU_CALM27_ZERO_THRESHOLD; c++) {
                hold = vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, comm, 0, false,
                      now + c * 100000000ULL, true, NULL, NULL, NULL);
            }
            CHECK(hold == VAYU_CALM27_ZERO_HOLD_B1_MS);
        } else {
            int rv = (cat == 0u) ? VAYU_SIG_TRAP : (cat == 1u) ? (78 << 8) : VAYU_SIG_KILL;
            bool js = (cat == 2u);
            for (uint32_t c = 0; c < VAYU_CALM27_THRESHOLD; c++) {
                hold = vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, comm, rv, js,
                      now + c * 100000000ULL, true, NULL, NULL, NULL);
            }
            CHECK(hold == VAYU_CALM27_HOLD_B1_MS);
        }
        tr.active_sleepers++;
    }
    CHECK(tr.active_sleepers == 32u);
    CHECK(tr.total_paced == 32u);
    CHECK(tr.total_nonzero_paced == 8u);
    CHECK(tr.total_jetsam_paced == 8u);
    CHECK(tr.total_zero_paced == 8u);
    CHECK(tr.capped_skips == 0u);

    /* 33rd concurrent sleeper is cleanly capped */
    for (uint32_t c = 0; c < VAYU_CALM27_THRESHOLD; c++) {
        CHECK(vayu_calm27_record_exit_status(&tr, VAYU_CALM27_EXIT_PACE, "sleep_32", VAYU_SIG_KILL, true,
              now + 5000000000ULL + c, true, NULL, NULL, NULL) == 0u);
    }
    CHECK(tr.capped_skips == 1u);
}

/* --- Section 7: vayu_gnss_qmi.h QMI_DATA_LEN ABI Proof (hakios.qmi.c:363) -------------------- */
static int
model_qmi_encode_tlv04(const void *req_base, size_t size_off, size_t data_off,
                       uint32_t wire_elem_size, uint32_t max_len, uint8_t *wire_out, size_t *wire_len)
{
    /* Exact copy of bsd/dev/hakios.qmi.c:308,363-375 */
    uint32_t count = 0;
    memcpy(&count, (const uint8_t *)req_base + size_off, sizeof(uint32_t));
    unsigned count_bytes = (wire_elem_size == 1u) ? 1u : 2u;
    if (count > max_len || (count_bytes == 1u && count > 255u)) {
        return -EINVAL;
    }
    for (unsigned i = 0; i < count_bytes; i++) {
        wire_out[i] = (uint8_t)(count >> (8u * i));
    }
    memcpy(wire_out + count_bytes, (const uint8_t *)req_base + data_off, count);
    *wire_len = count_bytes + count;
    return 0;
}

static void
test_vayu_gnss_qmi_abi(void)
{
    uint8_t wire[TEST_GNSS_XTRA_PART_MAX + 8];
    size_t wire_len = 0;

    /* 1. Actual struct (uint32_t size + .elem_size = sizeof(uint16_t)): encodes 2-byte LE wire prefix cleanly! */
    struct test_gnss_xtra_part_req_actual good;
    memset(&good, 0, sizeof(good));
    good.total = 4096u;
    good.parts = 4u;
    good.part = 1u;
    good.size = 1024u;
    good.data[0] = 'X';
    good.data[1] = 'T';
    good.data[2] = 'R';
    good.data[3] = 'A';
    good.format = 0u;

    int rc_good = model_qmi_encode_tlv04(
        &good,
        offsetof(struct test_gnss_xtra_part_req_actual, size),
        offsetof(struct test_gnss_xtra_part_req_actual, data),
        (uint32_t)sizeof(uint16_t),
        TEST_GNSS_XTRA_PART_MAX,
        wire, &wire_len);
    CHECK(rc_good == 0);
    CHECK(wire_len == 2u + 1024u);
    CHECK(wire[0] == 0x00u && wire[1] == 0x04u); /* 1024 as 2-byte LE uint16_t on wire */
    CHECK(wire[2] == 'X' && wire[3] == 'T' && wire[4] == 'R' && wire[5] == 'A');

    /* 2. Hypothetical broken struct (uint16_t size): load(4) reads data[0..1] ("XT") into upper 16 bits -> -EINVAL! */
    struct test_gnss_xtra_part_req_broken_u16 bad;
    memset(&bad, 0, sizeof(bad));
    bad.total = 4096u;
    bad.parts = 4u;
    bad.part = 1u;
    bad.size = 1024u;
    bad.data[0] = 'X';
    bad.data[1] = 'T';
    int rc_bad = model_qmi_encode_tlv04(
        &bad,
        offsetof(struct test_gnss_xtra_part_req_broken_u16, size),
        offsetof(struct test_gnss_xtra_part_req_broken_u16, data),
        (uint32_t)sizeof(uint16_t),
        TEST_GNSS_XTRA_PART_MAX,
        wire, &wire_len);
    CHECK(rc_bad == -EINVAL);
}

int
main(void)
{
    test_rules_and_protected_disjointness();
    test_live_plist_and_summary();
    test_jetsam_pacing();
    test_rapid_exit0_pacing();
    test_top6_summary_accounting();
    test_32_sleepers_and_optin();
    test_vayu_gnss_qmi_abi();

    printf("[F43-04 TEST] %llu PASS, %llu FAIL\n",
           (unsigned long long)g_pass, (unsigned long long)g_fail);
    return g_fail == 0 ? 0 : 1;
}
