/*
 * vayu_inject_containers.h -- pure-C11 helpers shared by init.c and inject.c: the kern.exec_inject
 * table (duplicate groups, one more program in a group) and the owners and modes of the shared
 * system containers.
 *
 * Self-contained (<stddef.h>, <stdint.h>, <string.h> only), so it compiles identically with
 * libmini, with the iOS SDK and on a host. Both behaviours are off by default:
 *   vayu_inject_dedup=0|1       drop a library named twice in kern.exec_inject
 *   vayu_container_dac_fix=0|1  repair /private/var/containers/Data/System & Shared DAC
 */
#ifndef VAYU_INJECT_CONTAINERS_H
#define VAYU_INJECT_CONTAINERS_H

#include <stddef.h>
#include <stdint.h>
#ifndef MINI_H
#include <string.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define VAYU_F38_BOOTARGS_BUF 8192u
#define VAYU_F38_MOBILE_UID   501u
#define VAYU_F38_MOBILE_GID   501u
#define VAYU_F38_NOBODY_U32   4294967294u /* (uid_t)-2 on Darwin */
#define VAYU_F38_NOBODY_U16   65534u

/* ---- freestanding helpers (work under both libmini and full libc) ---------------------------- */

static inline void
vayu_f38_memmove(void *dst, const void *src, size_t n)
{
	unsigned char *d = (unsigned char *)dst;
	const unsigned char *s = (const unsigned char *)src;
	size_t i;

	if (d == s || n == 0u) {
		return;
	}
	if (d < s) {
		for (i = 0u; i < n; i++) {
			d[i] = s[i];
		}
	} else {
		for (i = n; i > 0u; i--) {
			d[i - 1u] = s[i - 1u];
		}
	}
}

static inline int
vayu_f38_contains(const char *haystack, const char *needle)
{
	size_t hlen, nlen, i;

	if (haystack == NULL || needle == NULL) {
		return 0;
	}
	nlen = strlen(needle);
	if (nlen == 0u) {
		return 1;
	}
	hlen = strlen(haystack);
	if (hlen < nlen) {
		return 0;
	}
	for (i = 0u; i + nlen <= hlen; i++) {
		if (memcmp(haystack + i, needle, nlen) == 0) {
			return 1;
		}
	}
	return 0;
}

static inline int
vayu_f38_parse_dec_long(const char *s, size_t len, long *out)
{
	size_t i = 0u;
	int neg = 0;
	unsigned long acc = 0ul;

	if (s == NULL || len == 0u) {
		return 0;
	}
	if (s[0] == '-' || s[0] == '+') {
		neg = (s[0] == '-');
		i = 1u;
		if (i == len) {
			return 0;
		}
	}
	for (; i < len; i++) {
		if (s[i] < '0' || s[i] > '9') {
			return 0;
		}
		if (acc > 1000000000ul) {
			return 0;
		}
		acc = acc * 10ul + (unsigned long)(s[i] - '0');
	}
	if (out != NULL) {
		*out = neg ? -(long)acc : (long)acc;
	}
	return 1;
}

/* ---- boot-arg parsing (whole-word, last occurrence wins) ------------------------------------- */

static inline int
vayu_f38_is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

/* Parse "name=<decimal>" from kern.bootargs; returns 1 if found (last wins), 0 otherwise. */
static inline int
vayu_f38_boot_arg_long(const char *bootargs, const char *name, long *out)
{
	size_t nlen;
	const char *p;
	int found = 0;
	long value = 0;

	if (bootargs == NULL || name == NULL || name[0] == '\0') {
		return 0;
	}
	nlen = strlen(name);
	p = bootargs;
	while (*p != '\0') {
		const char *tok;
		size_t tlen;

		while (*p != '\0' && vayu_f38_is_space(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		tok = p;
		while (*p != '\0' && !vayu_f38_is_space(*p)) {
			p++;
		}
		tlen = (size_t)(p - tok);
		if (tlen <= nlen + 1u || tok[nlen] != '=') {
			continue;
		}
		if (memcmp(tok, name, nlen) != 0) {
			continue;
		}
		{
			size_t vlen = tlen - nlen - 1u;
			long parsed = 0;

			if (!vayu_f38_parse_dec_long(tok + nlen + 1u, vlen, &parsed)) {
				continue;
			}
			found = 1;
			value = parsed;
		}
	}
	if (found && out != NULL) {
		*out = value;
	}
	return found;
}

static inline int
vayu_f38_flag(const char *bootargs, const char *name, int fallback)
{
	long v = 0;

	if (!vayu_f38_boot_arg_long(bootargs, name, &v)) {
		return fallback ? 1 : 0;
	}
	return v != 0 ? 1 : 0;
}

typedef struct {
	int dedup;
	int container_dac_fix;
} vayu_f38_container_policy_t;

static inline vayu_f38_container_policy_t
vayu_f38_container_policy(const char *bootargs)
{
	vayu_f38_container_policy_t p;

	p.dedup = vayu_f38_flag(bootargs, "vayu_inject_dedup", 0);
	p.container_dac_fix = vayu_f38_flag(bootargs, "vayu_container_dac_fix", 0);
	return p;
}

/* ---- kern.exec_inject table manipulation (pure C, in-place / fixed buffer) ------------------- */

/*
 * Return 1 if CONF contains a ";"-delimited group whose library path equals LIBRARY and whose
 * space-separated target list contains PROG as a whole token. If PROG is NULL, returns 1 when
 * LIBRARY appears in any group.
 */
static inline int
vayu_inject_group_targets_prog(const char *conf, const char *library, const char *prog)
{
	size_t lib_len, prog_len;
	const char *p;

	if (conf == NULL || library == NULL || library[0] == '\0') {
		return 0;
	}
	lib_len = strlen(library);
	prog_len = prog != NULL ? strlen(prog) : 0u;
	p = conf;

	while (*p != '\0') {
		const char *gstart, *gend, *tok;

		while (*p == ';' || vayu_f38_is_space(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		gstart = p;
		while (*p != '\0' && *p != ';') {
			p++;
		}
		gend = p;

		/* First token of group is the library path */
		tok = gstart;
		while (tok < gend && !vayu_f38_is_space(*tok)) {
			tok++;
		}
		if ((size_t)(tok - gstart) != lib_len || memcmp(gstart, library, lib_len) != 0) {
			continue;
		}
		if (prog == NULL || prog_len == 0u) {
			return 1;
		}
		/* Scan remaining tokens in this group for PROG */
		while (tok < gend) {
			const char *tstart;

			while (tok < gend && vayu_f38_is_space(*tok)) {
				tok++;
			}
			tstart = tok;
			while (tok < gend && !vayu_f38_is_space(*tok)) {
				tok++;
			}
			if ((size_t)(tok - tstart) == prog_len && memcmp(tstart, prog, prog_len) == 0) {
				return 1;
			}
		}
	}
	return 0;
}

/*
 * Deduplicate ";"-delimited groups in CONF: if the same library path appears in multiple groups,
 * keep the first occurrence and drop later duplicate groups (in-place). Returns groups dropped.
 */
static inline int
vayu_inject_dedup_groups(char *conf)
{
	const char *p;
	char *out;
	int dropped = 0;

	if (conf == NULL) {
		return 0;
	}
	p = conf;
	out = conf;

	while (*p != '\0') {
		const char *gstart, *gend, *tok;
		size_t glen, lib_len;
		int dup = 0;

		while (*p == ';' || vayu_f38_is_space(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		gstart = p;
		while (*p != '\0' && *p != ';') {
			p++;
		}
		gend = p;
		while (gend > gstart && vayu_f38_is_space(gend[-1])) {
			gend--;
		}
		glen = (size_t)(gend - gstart);
		if (glen == 0u) {
			continue;
		}
		tok = gstart;
		while (tok < gend && !vayu_f38_is_space(*tok)) {
			tok++;
		}
		lib_len = (size_t)(tok - gstart);

		/* Check if any already-emitted group in [conf, out) has the same library path */
		{
			const char *q = conf;

			while (q < out) {
				const char *qs = q;
				const char *qt;

				while (q < out && *q != ';') {
					q++;
				}
				qt = qs;
				while (qt < q && !vayu_f38_is_space(*qt)) {
					qt++;
				}
				if ((size_t)(qt - qs) == lib_len && memcmp(qs, gstart, lib_len) == 0) {
					dup = 1;
					break;
				}
				if (q < out && *q == ';') {
					q++;
				}
			}
		}
		if (dup) {
			dropped++;
			continue;
		}
		if (out > conf) {
			*out++ = ';';
		}
		if (out != gstart) {
			vayu_f38_memmove(out, gstart, glen);
		}
		out += glen;
	}
	*out = '\0';
	return dropped;
}

/*
 * Ensure PROG appears in LIBRARY's group inside CONF (capacity CAP).
 * Returns 1 if added, 0 if already present or LIBRARY not found, -1 if it would not fit.
 */
static inline int
vayu_inject_ensure_prog_in_group(char *conf, size_t cap, const char *library, const char *prog)
{
	size_t lib_len, prog_len, total_len;
	char *p;

	if (conf == NULL || cap == 0u || library == NULL || prog == NULL ||
	    library[0] == '\0' || prog[0] == '\0') {
		return 0;
	}
	if (vayu_inject_group_targets_prog(conf, library, prog)) {
		return 0;
	}
	lib_len = strlen(library);
	prog_len = strlen(prog);
	total_len = strlen(conf);
	if (total_len + 1u + prog_len + 1u > cap) {
		return -1;
	}

	p = conf;
	while (*p != '\0') {
		char *gstart, *gend, *tok;

		while (*p == ';' || vayu_f38_is_space(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		gstart = p;
		while (*p != '\0' && *p != ';') {
			p++;
		}
		gend = p;
		tok = gstart;
		while (tok < gend && !vayu_f38_is_space(*tok)) {
			tok++;
		}
		if ((size_t)(tok - gstart) == lib_len && memcmp(gstart, library, lib_len) == 0) {
			size_t tail_len = strlen(gend);
			vayu_f38_memmove(gend + 1u + prog_len, gend, tail_len + 1u);
			gend[0] = ' ';
			memcpy(gend + 1u, prog, prog_len);
			return 1;
		}
	}
	return 0;
}

/* ---- System / SystemGroup container DAC classification & repair policy ----------------------- */

typedef enum {
	VAYU_CPATH_NONE = 0,
	VAYU_CPATH_PARENT,          /* /private/var/containers{,/Data,/Data/System,/Shared,/Shared/SystemGroup} */
	VAYU_CPATH_ROOT,            /* .../{Data/System,Shared/SystemGroup}/<UUID> */
	VAYU_CPATH_WRITABLE_SUBDIR, /* <ROOT>/{Library,Library/Caches,Library/Preferences,Library/Database,tmp} */
	VAYU_CPATH_CACHE_DB_FILE,   /* <ROOT>/Library/Caches/Cache.db{,-wal,-shm,-journal} */
	VAYU_CPATH_VAR_TMP          /* /private/var/tmp */
} vayu_container_path_kind_t;

static inline int
vayu_f38_str_eq(const char *a, const char *b)
{
	return a != NULL && b != NULL && strcmp(a, b) == 0;
}

static inline int
vayu_f38_is_cache_db_name(const char *name)
{
	return vayu_f38_str_eq(name, "Cache.db") ||
	       vayu_f38_str_eq(name, "Cache.db-wal") ||
	       vayu_f38_str_eq(name, "Cache.db-shm") ||
	       vayu_f38_str_eq(name, "Cache.db-journal");
}

/* Strip optional leading "/private" so both /var/containers/... and /private/var/containers/... match. */
static inline const char *
vayu_f38_strip_private(const char *path)
{
	if (path == NULL) {
		return NULL;
	}
	if (strncmp(path, "/private/var/", 13) == 0) {
		return path + 8; /* "/var/..." */
	}
	return path;
}

static inline vayu_container_path_kind_t
vayu_container_path_kind(const char *path)
{
	const char *norm = vayu_f38_strip_private(path);
	const char *rest = NULL;
	const char *slash;

	if (norm == NULL || norm[0] == '\0') {
		return VAYU_CPATH_NONE;
	}
	if (vayu_f38_str_eq(norm, "/var/tmp")) {
		return VAYU_CPATH_VAR_TMP;
	}
	if (vayu_f38_str_eq(norm, "/var/containers") ||
	    vayu_f38_str_eq(norm, "/var/containers/Data") ||
	    vayu_f38_str_eq(norm, "/var/containers/Data/System") ||
	    vayu_f38_str_eq(norm, "/var/containers/Shared") ||
	    vayu_f38_str_eq(norm, "/var/containers/Shared/SystemGroup")) {
		return VAYU_CPATH_PARENT;
	}
	if (strncmp(norm, "/var/containers/Data/System/", 28) == 0) {
		rest = norm + 28;
	} else if (strncmp(norm, "/var/containers/Shared/SystemGroup/", 35) == 0) {
		rest = norm + 35;
	} else {
		return VAYU_CPATH_NONE;
	}
	if (rest[0] == '\0' || rest[0] == '.') {
		return VAYU_CPATH_NONE;
	}
	/* Reject traversal components */
	if (vayu_f38_contains(rest, "/..")) {
		return VAYU_CPATH_NONE;
	}
	slash = strchr(rest, '/');
	if (slash == NULL) {
		return VAYU_CPATH_ROOT;
	}
	if (slash[1] == '\0') {
		return VAYU_CPATH_ROOT;
	}
	{
		const char *sub = slash + 1;

		/* Never touch Apple's 0711 icon store directory itself */
		if (vayu_f38_contains(sub, "com.apple.IconsCache")) {
			return VAYU_CPATH_NONE;
		}
		if (vayu_f38_str_eq(sub, "Library") ||
		    vayu_f38_str_eq(sub, "Library/Caches") ||
		    vayu_f38_str_eq(sub, "Library/Preferences") ||
		    vayu_f38_str_eq(sub, "Library/Database") ||
		    vayu_f38_str_eq(sub, "tmp")) {
			return VAYU_CPATH_WRITABLE_SUBDIR;
		}
		if (strncmp(sub, "Library/Caches/", 15) == 0 && vayu_f38_is_cache_db_name(sub + 15)) {
			return VAYU_CPATH_CACHE_DB_FILE;
		}
	}
	return VAYU_CPATH_NONE;
}

/*
 * True for root (0) or nobody (-2 / 65534 / 4294967294): owners left by containermanagerd_system
 * or template archives that deny uid=501 (the daemons that run as mobile) under plain
 * POSIX DAC. False for dedicated non-root system daemon UIDs (e.g. _iconservices=276, _nsurlsessiond=242).
 */
static inline int
vayu_container_is_unowned_uid(uint32_t uid)
{
	return uid == 0u || uid == VAYU_F38_NOBODY_U16 || uid == VAYU_F38_NOBODY_U32;
}

/*
 * Compute desired (uid, gid, mode) for a container path.
 * Returns 1 if a chmod/chown change is needed, 0 if already compliant (idempotent).
 * Never strips existing owner of a dedicated system daemon UID (>0, !=nobody, !=mobile).
 */
static inline int
vayu_container_desired_dac(vayu_container_path_kind_t kind, uint32_t cur_uid, uint32_t cur_gid,
    uint32_t cur_mode, uint32_t *want_uid, uint32_t *want_gid, uint32_t *want_mode)
{
	uint32_t u = cur_uid;
	uint32_t g = cur_gid;
	uint32_t m = cur_mode & 07777u;

	switch (kind) {
	case VAYU_CPATH_PARENT:
	case VAYU_CPATH_ROOT:
		/* Keep owner intact (containermanagerd bookkeeping); ensure traversable 0755 */
		m = (m | 0755u) & 07777u;
		break;
	case VAYU_CPATH_WRITABLE_SUBDIR:
		m = (m | 0755u) & 07777u;
		if (vayu_container_is_unowned_uid(cur_uid)) {
			u = VAYU_F38_MOBILE_UID;
			g = VAYU_F38_MOBILE_GID;
		}
		break;
	case VAYU_CPATH_CACHE_DB_FILE:
		m = (m | 0644u) & 06666u;
		if (vayu_container_is_unowned_uid(cur_uid)) {
			u = VAYU_F38_MOBILE_UID;
			g = VAYU_F38_MOBILE_GID;
		}
		break;
	case VAYU_CPATH_VAR_TMP:
		u = 0u;
		g = 0u;
		m = 01777u;
		break;
	case VAYU_CPATH_NONE:
	default:
		if (want_uid != NULL) *want_uid = cur_uid;
		if (want_gid != NULL) *want_gid = cur_gid;
		if (want_mode != NULL) *want_mode = cur_mode & 07777u;
		return 0;
	}

	if (want_uid != NULL) *want_uid = u;
	if (want_gid != NULL) *want_gid = g;
	if (want_mode != NULL) *want_mode = m;
	return (u != cur_uid || g != cur_gid || m != (cur_mode & 07777u)) ? 1 : 0;
}

#ifdef __cplusplus
}
#endif

#endif /* VAYU_INJECT_CONTAINERS_H */
