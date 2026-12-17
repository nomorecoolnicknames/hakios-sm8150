/*
 * inject_bt_mac_kc.m - HakiOS macOS 13.4 bluetoothd keychain fallback (f20)
 * Injected ONLY into bluetoothd when macos_bt_kc=1.
 * Calls real Security.framework first (direct call inside __DATA,__interpose
 * avoids RTLD_NEXT issues on dyld shared cache); on BT item failure
 * (-50 / -25291 / -34018, or -25300 if fallback item exists), persists
 * root-only 0600 /var/db/bluetooth_kc.plist (fallback /tmp/bluetooth_kc.plist).
 *
 * Build (on macbuild):
 *   clang -arch arm64 -mmacosx-version-min=13.0 -O2 -dynamiclib -fno-common -fno-objc-arc \
 *     -framework Security -framework CoreFoundation \
 *     -Wl,-install_name,/redwood/lib/libbt_mac_kc.dylib \
 *     -o libbt_mac_kc.dylib inject_bt_mac_kc_f20.m
 * Then 4 KiB-page adhoc sign via pack_ios_userland.py sign on build VM.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <fcntl.h>
#include <limits.h>
#include <os/log.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define HK_KC_PATH_PRIMARY  "/var/db/bluetooth_kc.plist"
#define HK_KC_PATH_FALLBACK "/tmp/bluetooth_kc.plist"

enum {
	hkErrParam = -50,
	hkErrItemNotFound = -25300,
	hkErrNotAvailable = -25291,
	hkErrMissingEntitlement = -34018,
	hkErrIO = -25294
};

static pthread_mutex_t g_kcLock = PTHREAD_MUTEX_INITIALIZER;
static bool g_kcLoaded;
static CFMutableArrayRef g_kcItems;
static char g_kcPath[PATH_MAX];

static void hk_log_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void hk_log_line(const char *fmt, ...) {
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	fprintf(stderr, "%s\n", buf);
	os_log(OS_LOG_DEFAULT, "%{public}s", buf);
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC);
	if (fd >= 0) {
		(void)dprintf(fd, "%s\n", buf);
		close(fd);
	}
}

static const char *hk_kc_path_locked(void) {
	if (g_kcPath[0] != '\0') return g_kcPath;
	int fd = open(HK_KC_PATH_PRIMARY, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (fd >= 0) {
		(void)fchmod(fd, 0600);
		(void)fchown(fd, 0, 0);
		close(fd);
		strlcpy(g_kcPath, HK_KC_PATH_PRIMARY, sizeof(g_kcPath));
	} else {
		strlcpy(g_kcPath, HK_KC_PATH_FALLBACK, sizeof(g_kcPath));
	}
	return g_kcPath;
}

static bool hk_key_is_control(CFStringRef key) {
	char buf[64];
	if (key == NULL || CFGetTypeID(key) != CFStringGetTypeID()) return true;
	if (!CFStringGetCString(key, buf, sizeof(buf), kCFStringEncodingUTF8)) return true;
	/* r_* (return), m_* (match), u_* (use, incl. kSecUseDataProtectionKeychain = "nleg"/"musr"/"u_*") */
	if (buf[0] != '\0' && buf[1] == '_' &&
	    (buf[0] == 'r' || buf[0] == 'm' || buf[0] == 'u')) return true;
	if (strcmp(buf, "v_Ref") == 0 || strcmp(buf, "v_PRef") == 0 ||
	    strcmp(buf, "nleg") == 0 || strcmp(buf, "musr") == 0) return true;
	if (CFEqual(key, kSecUseDataProtectionKeychain) ||
	    CFEqual(key, kSecAttrAccessControl) ||
	    CFEqual(key, kSecValueRef) ||
	    CFEqual(key, kSecValuePersistentRef)) return true;
	return false;
}

static bool hk_key_ignored_for_match(CFStringRef key) {
	if (hk_key_is_control(key)) return true;
	if (CFEqual(key, kSecValueData) ||
	    CFEqual(key, kSecAttrAccessGroup) ||
	    CFEqual(key, kSecAttrAccessible) ||
	    CFEqual(key, kSecAttrSynchronizable) ||
	    CFEqual(key, kSecAttrSyncViewHint) ||
	    CFEqual(key, kSecAttrCreationDate) ||
	    CFEqual(key, kSecAttrModificationDate)) return true;
	char buf[64];
	if (CFStringGetCString(key, buf, sizeof(buf), kCFStringEncodingUTF8)) {
		if (strcmp(buf, "tomb") == 0 || strcmp(buf, "vwht") == 0 ||
		    strcmp(buf, "nleg") == 0 || strcmp(buf, "pdmn") == 0 ||
		    strcmp(buf, "agrp") == 0 || strcmp(buf, "sync") == 0) return true;
	}
	return false;
}

static void hk_kc_load_file_locked(const char *path) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return;
	struct stat st;
	if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 4 * 1024 * 1024) {
		close(fd);
		return;
	}
	CFMutableDataRef raw = CFDataCreateMutable(kCFAllocatorDefault, 0);
	if (raw == NULL) { close(fd); return; }
	UInt8 buf[4096];
	ssize_t n;
	while ((n = read(fd, buf, sizeof(buf))) > 0)
		CFDataAppendBytes(raw, buf, (CFIndex)n);
	close(fd);

	CFErrorRef err = NULL;
	CFPropertyListRef plist = NULL;
	if (CFDataGetLength(raw) > 0)
		plist = CFPropertyListCreateWithData(kCFAllocatorDefault, (CFDataRef)raw,
		                                     kCFPropertyListImmutable, NULL, &err);
	CFRelease(raw);
	if (err != NULL) CFRelease(err);

	if (plist != NULL) {
		if (CFGetTypeID(plist) == CFArrayGetTypeID()) {
			CFArrayRef arr = (CFArrayRef)plist;
			CFIndex i, count = CFArrayGetCount(arr);
			for (i = 0; i < count; i++) {
				CFTypeRef v = CFArrayGetValueAtIndex(arr, i);
				if (v != NULL && CFGetTypeID(v) == CFDictionaryGetTypeID()) {
					CFMutableDictionaryRef m =
					    CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0,
					                                  (CFDictionaryRef)v);
					if (m != NULL) {
						CFArrayAppendValue(g_kcItems, m);
						CFRelease(m);
					}
				}
			}
		}
		CFRelease(plist);
	}
}

static void hk_kc_load_locked(void) {
	if (g_kcLoaded) return;
	g_kcLoaded = true;
	g_kcItems = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
	if (g_kcItems == NULL) return;
	const char *p = hk_kc_path_locked();
	hk_kc_load_file_locked(p);
	if (CFArrayGetCount(g_kcItems) == 0 && strcmp(p, HK_KC_PATH_FALLBACK) == 0) {
		hk_kc_load_file_locked(HK_KC_PATH_PRIMARY);
	}
}

static OSStatus hk_kc_write_atomic(const char *path, const UInt8 *p, CFIndex len) {
	char tmp[PATH_MAX];
	snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0) return hkErrIO;
	(void)fchmod(fd, 0600);
	(void)fchown(fd, 0, 0);
	CFIndex off = 0;
	int failed = 0;
	while (off < len) {
		ssize_t w = write(fd, p + off, (size_t)(len - off));
		if (w <= 0) { failed = 1; break; }
		off += w;
	}
	(void)fsync(fd);
	close(fd);
	if (failed || rename(tmp, path) != 0) {
		unlink(tmp);
		return hkErrIO;
	}
	(void)chmod(path, 0600);
	(void)chown(path, 0, 0);
	return 0;
}

static OSStatus hk_kc_save_locked(void) {
	if (g_kcItems == NULL) return hkErrIO;
	CFDataRef data = CFPropertyListCreateData(kCFAllocatorDefault, (CFPropertyListRef)g_kcItems,
	                                          kCFPropertyListXMLFormat_v1_0, 0, NULL);
	if (data == NULL) return hkErrIO;
	const UInt8 *p = CFDataGetBytePtr(data);
	CFIndex len = CFDataGetLength(data);
	const char *path = hk_kc_path_locked();
	OSStatus rc = hk_kc_write_atomic(path, p, len);
	if (rc != 0 && strcmp(path, HK_KC_PATH_FALLBACK) != 0) {
		strlcpy(g_kcPath, HK_KC_PATH_FALLBACK, sizeof(g_kcPath));
		rc = hk_kc_write_atomic(g_kcPath, p, len);
	}
	CFRelease(data);
	return rc;
}

static bool hk_is_bt_request(CFDictionaryRef a, CFDictionaryRef b) {
	/* Library is injected exclusively into bluetoothd; accept any valid query dict */
	return (a != NULL || b != NULL);
}

static bool hk_is_fallback_error(OSStatus st) {
	return st == hkErrParam || st == hkErrNotAvailable || st == hkErrMissingEntitlement;
}

static bool hk_query_bool(CFDictionaryRef q, CFStringRef key) {
	if (q == NULL) return false;
	CFTypeRef v = CFDictionaryGetValue(q, key);
	return v != NULL && CFGetTypeID(v) == CFBooleanGetTypeID() &&
	       CFBooleanGetValue((CFBooleanRef)v);
}

static bool hk_item_matches(CFDictionaryRef query, CFDictionaryRef item) {
	CFIndex i, n;
	const void **keys, **vals;
	bool ok = true;
	n = CFDictionaryGetCount(query);
	if (n <= 0) return true;
	keys = (const void **)malloc(sizeof(void *) * (size_t)n);
	vals = (const void **)malloc(sizeof(void *) * (size_t)n);
	if (keys == NULL || vals == NULL) { free(keys); free(vals); return false; }
	CFDictionaryGetKeysAndValues(query, keys, vals);
	for (i = 0; i < n; i++) {
		CFStringRef k = (CFStringRef)keys[i];
		if (hk_key_ignored_for_match(k)) continue;
		CFTypeRef iv = CFDictionaryGetValue(item, k);
		if (iv == NULL || !CFEqual(iv, vals[i])) { ok = false; break; }
	}
	free(keys); free(vals);
	return ok;
}

static bool hk_is_plist_safe(CFTypeRef v) {
	if (v == NULL) return false;
	CFTypeID tid = CFGetTypeID(v);
	return tid == CFStringGetTypeID() || tid == CFDataGetTypeID() ||
	       tid == CFNumberGetTypeID() || tid == CFBooleanGetTypeID() ||
	       tid == CFDateGetTypeID();
}

static void hk_copy_attrs(CFMutableDictionaryRef dst, CFDictionaryRef src) {
	CFIndex i, n;
	const void **keys, **vals;
	if (src == NULL) return;
	n = CFDictionaryGetCount(src);
	if (n <= 0) return;
	keys = (const void **)malloc(sizeof(void *) * (size_t)n);
	vals = (const void **)malloc(sizeof(void *) * (size_t)n);
	if (keys == NULL || vals == NULL) { free(keys); free(vals); return; }
	CFDictionaryGetKeysAndValues(src, keys, vals);
	for (i = 0; i < n; i++) {
		CFStringRef k = (CFStringRef)keys[i];
		if (hk_key_is_control(k)) continue;
		if (!hk_is_plist_safe((CFTypeRef)vals[i])) continue;
		CFDictionarySetValue(dst, k, vals[i]);
	}
	free(keys); free(vals);
}

static CFTypeRef hk_format_item(CFDictionaryRef item, CFDictionaryRef query) {
	bool retData = hk_query_bool(query, kSecReturnData);
	bool retAttrs = hk_query_bool(query, kSecReturnAttributes);
	CFTypeRef vdata = CFDictionaryGetValue(item, kSecValueData);

	if (retAttrs) {
		CFMutableDictionaryRef out =
		    CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, item);
		if (out != NULL) {
			if (!retData) CFDictionaryRemoveValue(out, kSecValueData);
			else if (vdata != NULL) CFDictionarySetValue(out, kSecValueData, vdata);
		}
		return out;
	}
	if (retData) {
		return vdata != NULL ? CFRetain(vdata) : NULL;
	}
	return NULL;
}

static OSStatus hk_kc_copy_fallback(CFDictionaryRef query, CFTypeRef *result) {
	if (result != NULL) *result = NULL;
	if (query == NULL) return hkErrParam;

	pthread_mutex_lock(&g_kcLock);
	hk_kc_load_locked();
	if (g_kcItems == NULL) { pthread_mutex_unlock(&g_kcLock); return hkErrItemNotFound; }

	CFTypeRef lim = CFDictionaryGetValue(query, kSecMatchLimit);
	bool wantAll = (lim != NULL && CFEqual(lim, kSecMatchLimitAll));
	CFMutableArrayRef matches = wantAll ?
	    CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks) : NULL;
	CFTypeRef single = NULL;
	bool found = false;

	CFIndex i, count = CFArrayGetCount(g_kcItems);
	for (i = 0; i < count; i++) {
		CFDictionaryRef item = (CFDictionaryRef)CFArrayGetValueAtIndex(g_kcItems, i);
		if (item == NULL || !hk_item_matches(query, item)) continue;
		found = true;
		CFTypeRef fmt = hk_format_item(item, query);
		if (wantAll) {
			if (matches != NULL && fmt != NULL) CFArrayAppendValue(matches, fmt);
			if (fmt != NULL) CFRelease(fmt);
		} else {
			single = fmt;
			break;
		}
	}
	pthread_mutex_unlock(&g_kcLock);

	if (!found) {
		if (matches != NULL) CFRelease(matches);
		return hkErrItemNotFound;
	}
	if (wantAll) {
		if (result != NULL) *result = matches;
		else if (matches != NULL) CFRelease(matches);
	} else {
		if (result != NULL) *result = single;
		else if (single != NULL) CFRelease(single);
	}
	return 0;
}

static OSStatus hk_kc_add_fallback(CFDictionaryRef attrs, CFTypeRef *result) {
	if (result != NULL) *result = NULL;
	if (attrs == NULL) return hkErrParam;

	pthread_mutex_lock(&g_kcLock);
	hk_kc_load_locked();
	if (g_kcItems == NULL) { pthread_mutex_unlock(&g_kcLock); return hkErrIO; }

	CFMutableDictionaryRef item = CFDictionaryCreateMutable(
	    kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (item == NULL) { pthread_mutex_unlock(&g_kcLock); return hkErrIO; }
	hk_copy_attrs(item, attrs);

	/* Upsert if matching item already exists */
	bool replaced = false;
	CFIndex i, count = CFArrayGetCount(g_kcItems);
	for (i = 0; i < count; i++) {
		CFDictionaryRef existing = (CFDictionaryRef)CFArrayGetValueAtIndex(g_kcItems, i);
		if (existing != NULL && hk_item_matches(item, existing)) {
			CFArraySetValueAtIndex(g_kcItems, i, item);
			replaced = true;
			break;
		}
	}
	if (!replaced) CFArrayAppendValue(g_kcItems, item);

	OSStatus st = hk_kc_save_locked();
	if (st == 0 && result != NULL) {
		*result = hk_format_item(item, attrs);
	}
	CFRelease(item);
	pthread_mutex_unlock(&g_kcLock);
	return st;
}

static OSStatus hk_kc_update_fallback(CFDictionaryRef query, CFDictionaryRef attrsToUpdate) {
	if (query == NULL || attrsToUpdate == NULL) return hkErrParam;
	pthread_mutex_lock(&g_kcLock);
	hk_kc_load_locked();
	if (g_kcItems == NULL) { pthread_mutex_unlock(&g_kcLock); return hkErrItemNotFound; }

	bool updated = false;
	CFIndex i, count = CFArrayGetCount(g_kcItems);
	for (i = 0; i < count; i++) {
		CFMutableDictionaryRef existing =
		    (CFMutableDictionaryRef)CFArrayGetValueAtIndex(g_kcItems, i);
		if (existing != NULL && hk_item_matches(query, existing)) {
			hk_copy_attrs(existing, attrsToUpdate);
			updated = true;
		}
	}
	OSStatus st = updated ? hk_kc_save_locked() : hkErrItemNotFound;
	pthread_mutex_unlock(&g_kcLock);
	return st;
}

static OSStatus hk_kc_delete_fallback(CFDictionaryRef query) {
	if (query == NULL) return hkErrParam;
	pthread_mutex_lock(&g_kcLock);
	hk_kc_load_locked();
	if (g_kcItems == NULL) { pthread_mutex_unlock(&g_kcLock); return hkErrItemNotFound; }

	bool removed = false;
	CFIndex i, count = CFArrayGetCount(g_kcItems);
	for (i = count - 1; i >= 0; i--) {
		CFDictionaryRef existing = (CFDictionaryRef)CFArrayGetValueAtIndex(g_kcItems, i);
		if (existing != NULL && hk_item_matches(query, existing)) {
			CFArrayRemoveValueAtIndex(g_kcItems, i);
			removed = true;
		}
	}
	OSStatus st = removed ? hk_kc_save_locked() : hkErrItemNotFound;
	pthread_mutex_unlock(&g_kcLock);
	return st;
}

__attribute__((constructor))
static void hk_bt_kc_ctor(void) {
	pthread_mutex_lock(&g_kcLock);
	const char *p = hk_kc_path_locked();
	pthread_mutex_unlock(&g_kcLock);
	hk_log_line("HakiOS bt_kc: loaded into bluetoothd pid=%d (fallback %s)", (int)getpid(), p);
}

static OSStatus hk_SecItemCopyMatching(CFDictionaryRef query, CFTypeRef *result) {
	if (result != NULL) *result = NULL;
	if (hk_is_bt_request(query, NULL)) {
		OSStatus fb = hk_kc_copy_fallback(query, result);
		if (fb == 0) {
			return 0;
		}
	}
	OSStatus st = SecItemCopyMatching(query, result);
	if (st == 0) return 0;
	if (hk_is_bt_request(query, NULL) &&
	    (hk_is_fallback_error(st) || st == hkErrItemNotFound)) {
		return hkErrItemNotFound;
	}
	return st;
}

static OSStatus hk_SecItemAdd(CFDictionaryRef attrs, CFTypeRef *result) {
	if (result != NULL) *result = NULL;
	OSStatus st = SecItemAdd(attrs, result);
	if (st == 0) return 0;
	if (!hk_is_bt_request(attrs, NULL)) return st;
	if (!hk_is_fallback_error(st)) return st;
	OSStatus fb = hk_kc_add_fallback(attrs, result);
	hk_log_line("HakiOS bt_kc: Add real=%d -> plist rc=%d", (int)st, (int)fb);
	return fb;
}

static OSStatus hk_SecItemUpdate(CFDictionaryRef query, CFDictionaryRef attrsToUpdate) {
	OSStatus st = SecItemUpdate(query, attrsToUpdate);
	if (st == 0) return 0;
	if (!hk_is_bt_request(query, attrsToUpdate)) return st;
	if (!hk_is_fallback_error(st) && st != hkErrItemNotFound) return st;
	OSStatus fb = hk_kc_update_fallback(query, attrsToUpdate);
	if (fb == 0) return 0;
	return hkErrItemNotFound;
}

static OSStatus hk_SecItemDelete(CFDictionaryRef query) {
	OSStatus st = SecItemDelete(query);
	if (st == 0) return 0;
	if (!hk_is_bt_request(query, NULL)) return st;
	if (!hk_is_fallback_error(st) && st != hkErrItemNotFound) return st;
	return hk_kc_delete_fallback(query);
}

__attribute__((used, section("__DATA,__interpose")))
static const struct {
	const void *replacement;
	const void *replacee;
} hk_sec_interpose[] = {
	{ (const void *)hk_SecItemCopyMatching, (const void *)SecItemCopyMatching },
	{ (const void *)hk_SecItemAdd,          (const void *)SecItemAdd          },
	{ (const void *)hk_SecItemUpdate,       (const void *)SecItemUpdate       },
	{ (const void *)hk_SecItemDelete,       (const void *)SecItemDelete       },
};
