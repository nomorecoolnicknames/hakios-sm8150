/*
 * vayu_airdrop_f47_plist_logic.h -- Pure freestanding C11 LaunchDaemon XML plist
 * MachServices conflict resolver for HakiOS AirDrop (Track F47-04).
 *
 * Root cause proven from live i16-f46 probe log (i16_f46_airdrop_live2_5140.log)
 * and full audit of all stock iOS 16.5 & ramdisk LaunchDaemons plists:
 *
 *   1. com.apple.private.alloy.nearby-idswake:
 *        Stock com.apple.rapportd.plist claims it, causing sharingd check-in EPERM
 *        unless stripped from rapportd and granted to sharingd (fixed in f38).
 *   2. com.apple.private.alloy.continuity.encryption-idswake
 *   3. com.apple.private.alloy.continuity.tethering-idswake
 *   4. com.apple.private.alloy.sharing.paireddevice-idswake:
 *        NONE of the 432 LaunchDaemons (not identityservicesd, not rapportd, not
 *        sharingd, nor stock /System/Library/xpc/launchd.plist) declare these 3
 *        MachServices. When sharingd[99] attempts listener activation via launchd,
 *        launchd rejects all 3 with EPERM (error=1: Operation not permitted).
 *
 * This header provides zero-allocation, freestanding C11 XML plist primitives and
 * deterministic ownership conflict resolution:
 *   - Rejects binary plists ("bplist00") and malformed/truncated XML cleanly.
 *   - Skips XML comments (<!-- ... -->) and tracks <dict> nesting depth strictly.
 *   - Scopes MachServices insertions/removals strictly to root <key>MachServices</key>,
 *     handling missing MachServices, empty self-closing <dict/>, and nested value dicts.
 *   - Strictly idempotent: a second pass produces zero changes and byte-identical XML.
 *
 * Compatible with both HakiOS init.c (freestanding libmini) and standard host C11.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _VAYU_AIRDROP_F47_PLIST_LOGIC_H_
#define _VAYU_AIRDROP_F47_PLIST_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#if !defined(MINI_H)
#include <string.h>
#endif

#define VAYU_F47_SHARINGD_LABEL "com.apple.sharingd"
#define VAYU_F47_RAPPORTD_LABEL "com.apple.rapportd"
#define VAYU_F47_MDNS_LABEL     "com.apple.mDNSResponder.reloaded"

#define VAYU_F47_IDSWAKE_COUNT  4U

struct vayu_f47_service_rule {
	const char *service;
	const char *owner_label;
};

struct vayu_f47_resolve_stats {
	uint32_t added;
	uint32_t removed;
	bool     changed;
	bool     rejected_binary;
	bool     error;
};

struct vayu_f47_pair_audit {
	uint32_t sharingd_owned;
	uint32_t sharingd_missing;
	uint32_t rapportd_conflicts;
	bool     clean;
};

static inline const struct vayu_f47_service_rule *
vayu_f47_default_idswake_rules(size_t *count_out)
{
	static const struct vayu_f47_service_rule k_rules[VAYU_F47_IDSWAKE_COUNT] = {
		{ "com.apple.private.alloy.nearby-idswake",                VAYU_F47_SHARINGD_LABEL },
		{ "com.apple.private.alloy.continuity.encryption-idswake", VAYU_F47_SHARINGD_LABEL },
		{ "com.apple.private.alloy.continuity.tethering-idswake",  VAYU_F47_SHARINGD_LABEL },
		{ "com.apple.private.alloy.sharing.paireddevice-idswake",  VAYU_F47_SHARINGD_LABEL },
	};
	if (count_out != NULL) {
		*count_out = VAYU_F47_IDSWAKE_COUNT;
	}
	return k_rules;
}

static inline bool
vayu_f47_is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline bool
vayu_f47_is_bplist(const char *buf, size_t len)
{
	return buf != NULL && len >= 8U && memcmp(buf, "bplist00", 8) == 0;
}

static inline bool
vayu_f47_is_xml(const char *buf, size_t len)
{
	if (buf == NULL || len < 16U || vayu_f47_is_bplist(buf, len)) {
		return false;
	}
	for (size_t i = 0U; i + 6U <= len; i++) {
		if (memcmp(buf + i, "<dict>", 6) == 0) {
			return true;
		}
	}
	return false;
}

static inline bool
vayu_f47_tag_at(const char *s, size_t len, size_t at, const char *name, size_t nlen, bool close)
{
	if (at >= len || s[at] != '<') {
		return false;
	}
	at++;
	if (close) {
		if (at >= len || s[at] != '/') {
			return false;
		}
		at++;
	}
	if (at + nlen >= len || memcmp(s + at, name, nlen) != 0) {
		return false;
	}
	at += nlen;
	return s[at] == '>' || s[at] == '/' || vayu_f47_is_space(s[at]);
}

static inline size_t
vayu_f47_skip_comment(const char *s, size_t len, size_t at)
{
	if (at + 4U > len || memcmp(s + at, "<!--", 4) != 0) {
		return 0U;
	}
	for (size_t q = at + 4U; q + 3U <= len; q++) {
		if (memcmp(s + q, "-->", 3) == 0) {
			return q + 3U;
		}
	}
	return 0U;
}

/* Return index just past the XML element starting at `at`, or 0 on malformed input. */
static inline size_t
vayu_f47_elem_end(const char *s, size_t len, size_t at)
{
	size_t nstart, nend, gt, q;

	if (at + 2U >= len || s[at] != '<' || s[at + 1U] == '/') {
		return 0U;
	}
	if (at + 4U <= len && memcmp(s + at, "<!--", 4) == 0) {
		return vayu_f47_skip_comment(s, len, at);
	}
	nstart = at + 1U;
	nend = nstart;
	while (nend < len && s[nend] != '>' && s[nend] != '/' && !vayu_f47_is_space(s[nend])) {
		nend++;
	}
	if (nend == nstart) {
		return 0U;
	}
	gt = nend;
	while (gt < len && s[gt] != '>') {
		gt++;
	}
	if (gt >= len) {
		return 0U;
	}
	if (s[gt - 1U] == '/') {
		return gt + 1U; /* self-closing: <true/>, <false/>, <dict/> */
	}
	size_t nlen = nend - nstart;
	int depth = 1;
	for (q = gt + 1U; q < len; ) {
		if (s[q] != '<') {
			q++;
			continue;
		}
		if (q + 4U <= len && memcmp(s + q, "<!--", 4) == 0) {
			size_t cend = vayu_f47_skip_comment(s, len, q);
			if (cend == 0U) {
				return 0U;
			}
			q = cend;
			continue;
		}
		if (vayu_f47_tag_at(s, len, q, s + nstart, nlen, true)) {
			if (--depth == 0) {
				while (q < len && s[q] != '>') {
					q++;
				}
				return q < len ? q + 1U : 0U;
			}
			q++;
			continue;
		}
		if (vayu_f47_tag_at(s, len, q, s + nstart, nlen, false)) {
			size_t g2 = q + 1U;
			while (g2 < len && s[g2] != '>') {
				g2++;
			}
			if (g2 >= len) {
				return 0U;
			}
			if (s[g2 - 1U] != '/') {
				depth++;
			}
			q = g2 + 1U;
			continue;
		}
		q++;
	}
	return 0U;
}

/*
 * Locate `<key>key_name</key>` strictly at direct-child depth inside a `<dict>...</dict>`
 * spanning `[dict_open, dict_end)`. `dict_open` must point at `<dict...>`.
 * Ignores XML comments and keys inside nested `<dict>` elements.
 */
static inline bool
vayu_f47_find_dict_direct_key(const char *s, size_t dict_open, size_t dict_end,
    const char *key_name, size_t *entry_from, size_t *val_from, size_t *val_to,
    size_t *close_tag_out)
{
	size_t klen = strlen(key_name);
	size_t i = dict_open;
	int dict_depth = 0;

	if (close_tag_out != NULL) {
		*close_tag_out = 0U;
	}
	if (dict_open >= dict_end) {
		return false;
	}
	while (i < dict_end) {
		if (s[i] != '<') {
			i++;
			continue;
		}
		if (i + 4U <= dict_end && memcmp(s + i, "<!--", 4) == 0) {
			size_t cend = vayu_f47_skip_comment(s, dict_end, i);
			if (cend == 0U) {
				return false;
			}
			i = cend;
			continue;
		}
		if (vayu_f47_tag_at(s, dict_end, i, "dict", 4U, false)) {
			size_t gt = i + 5U;
			while (gt < dict_end && s[gt] != '>') {
				gt++;
			}
			if (gt >= dict_end) {
				return false;
			}
			if (s[gt - 1U] != '/') {
				dict_depth++;
			} else if (dict_depth == 0) {
				/* Self-closing `<dict/>` has no direct keys */
				return false;
			}
			i = gt + 1U;
			continue;
		}
		if (vayu_f47_tag_at(s, dict_end, i, "dict", 4U, true)) {
			size_t gt = i + 6U;
			while (gt < dict_end && s[gt] != '>') {
				gt++;
			}
			if (gt >= dict_end) {
				return false;
			}
			if (dict_depth == 1) {
				if (close_tag_out != NULL) {
					*close_tag_out = i;
				}
				return false;
			}
			if (dict_depth > 1) {
				dict_depth--;
			}
			i = gt + 1U;
			continue;
		}
		if (dict_depth == 1 && vayu_f47_tag_at(s, dict_end, i, "key", 3U, false)) {
			size_t gt = i + 4U;
			while (gt < dict_end && s[gt] != '>') {
				gt++;
			}
			if (gt >= dict_end) {
				return false;
			}
			size_t text_start = gt + 1U;
			size_t close = text_start + klen;
			if (close + 6U <= dict_end &&
			    memcmp(s + text_start, key_name, klen) == 0 &&
			    memcmp(s + close, "</key>", 6) == 0) {
				size_t after = close + 6U;
				while (after < dict_end) {
					if (vayu_f47_is_space(s[after])) {
						after++;
					} else if (after + 4U <= dict_end && memcmp(s + after, "<!--", 4) == 0) {
						size_t cend = vayu_f47_skip_comment(s, dict_end, after);
						if (cend == 0U) {
							return false;
						}
						after = cend;
					} else {
						break;
					}
				}
				size_t vend = vayu_f47_elem_end(s, dict_end, after);
				if (vend == 0U || vend > dict_end) {
					return false;
				}
				size_t line_start = i;
				while (line_start > dict_open &&
				    (s[line_start - 1U] == ' ' || s[line_start - 1U] == '\t')) {
					line_start--;
				}
				size_t entry_end = vend;
				if (entry_end < dict_end && s[entry_end] == '\r') {
					entry_end++;
				}
				if (entry_end < dict_end && s[entry_end] == '\n') {
					entry_end++;
				}
				if (entry_from != NULL) *entry_from = line_start;
				if (val_from != NULL) *val_from = after;
				if (val_to != NULL) *val_to = entry_end;
				return true;
			}
			i = gt + 1U;
			continue;
		}
		i++;
	}
	return false;
}

/* Locate the root `<dict>` opening offset, ignoring XML comments. */
static inline bool
vayu_f47_find_root_dict(const char *s, size_t len, size_t *open_out, size_t *end_out)
{
	size_t i = 0U;
	while (i < len) {
		if (s[i] != '<') {
			i++;
			continue;
		}
		if (i + 4U <= len && memcmp(s + i, "<!--", 4) == 0) {
			size_t cend = vayu_f47_skip_comment(s, len, i);
			if (cend == 0U) {
				return false;
			}
			i = cend;
			continue;
		}
		if (vayu_f47_tag_at(s, len, i, "dict", 4U, false)) {
			size_t end = vayu_f47_elem_end(s, len, i);
			if (end == 0U) {
				return false;
			}
			if (open_out != NULL) *open_out = i;
			if (end_out != NULL) *end_out = end;
			return true;
		}
		i++;
	}
	return false;
}

/* Extract root `<key>Label</key><string>...</string>` into `label_out`. */
static inline bool
vayu_f47_plist_get_label(const char *in, size_t in_len, char *label_out, size_t label_cap)
{
	size_t r_open = 0U, r_end = 0U;
	size_t vfrom = 0U;

	if (!vayu_f47_is_xml(in, in_len) || label_out == NULL || label_cap < 2U) {
		return false;
	}
	if (!vayu_f47_find_root_dict(in, in_len, &r_open, &r_end)) {
		return false;
	}
	if (!vayu_f47_find_dict_direct_key(in, r_open, r_end, "Label", NULL, &vfrom, NULL, NULL)) {
		return false;
	}
	if (!vayu_f47_tag_at(in, r_end, vfrom, "string", 6U, false)) {
		return false;
	}
	size_t gt = vfrom + 7U;
	while (gt < r_end && in[gt] != '>') {
		gt++;
	}
	if (gt >= r_end || in[gt - 1U] == '/') {
		return false;
	}
	size_t vend = vayu_f47_elem_end(in, r_end, vfrom);
	if (vend == 0U || vend < gt + 1U + 9U || memcmp(in + vend - 9U, "</string>", 9) != 0) {
		return false;
	}
	size_t slen = (vend - 9U) - (gt + 1U);
	if (slen == 0U || slen >= label_cap) {
		return false;
	}
	memcpy(label_out, in + gt + 1U, slen);
	label_out[slen] = '\0';
	return true;
}

/* Set or insert a root-level `<key>key_name</key>\n\t<value_xml>`. Idempotent. */
static inline size_t
vayu_f47_plist_set_root_key(const char *in, size_t in_len, const char *key_name,
    const char *value_xml, char *out, size_t out_cap, bool *changed_out)
{
	size_t r_open = 0U, r_end = 0U;
	size_t from = 0U, vfrom = 0U, to = 0U, close_dict = 0U;
	size_t klen, vlen;

	if (changed_out != NULL) *changed_out = false;
	if (!vayu_f47_is_xml(in, in_len) || key_name == NULL || value_xml == NULL ||
	    out == NULL || in_len >= out_cap) {
		return 0U;
	}
	klen = strlen(key_name);
	vlen = strlen(value_xml);
	if (!vayu_f47_find_root_dict(in, in_len, &r_open, &r_end)) {
		return 0U;
	}
	if (vayu_f47_find_dict_direct_key(in, r_open, r_end, key_name, &from, &vfrom, &to, &close_dict)) {
		size_t vend = vayu_f47_elem_end(in, r_end, vfrom);
		if (vend == 0U) {
			return 0U;
		}
		if (vend - vfrom == vlen && memcmp(in + vfrom, value_xml, vlen) == 0) {
			memcpy(out, in, in_len);
			out[in_len] = '\0';
			return in_len;
		}
		size_t new_len = vfrom + vlen + (in_len - vend);
		if (new_len >= out_cap) {
			return 0U;
		}
		memcpy(out, in, vfrom);
		memcpy(out + vfrom, value_xml, vlen);
		memcpy(out + vfrom + vlen, in + vend, in_len - vend);
		out[new_len] = '\0';
		if (changed_out != NULL) *changed_out = true;
		return new_len;
	}
	if (close_dict == 0U) {
		return 0U;
	}
	size_t ins_len = 6U + klen + 8U + vlen + 1U;
	if (in_len + ins_len >= out_cap) {
		return 0U;
	}
	size_t pos = 0U;
	memcpy(out + pos, in, close_dict); pos += close_dict;
	memcpy(out + pos, "\t<key>", 6U); pos += 6U;
	memcpy(out + pos, key_name, klen); pos += klen;
	memcpy(out + pos, "</key>\n\t", 8U); pos += 8U;
	memcpy(out + pos, value_xml, vlen); pos += vlen;
	out[pos++] = '\n';
	memcpy(out + pos, in + close_dict, in_len - close_dict);
	pos += in_len - close_dict;
	out[pos] = '\0';
	if (changed_out != NULL) *changed_out = true;
	return pos;
}

/* Remove a root-level `<key>key_name</key>` entry. Idempotent. */
static inline size_t
vayu_f47_plist_remove_root_key(const char *in, size_t in_len, const char *key_name,
    char *out, size_t out_cap, bool *changed_out)
{
	size_t r_open = 0U, r_end = 0U;
	size_t from = 0U, vfrom = 0U, to = 0U;

	if (changed_out != NULL) *changed_out = false;
	if (!vayu_f47_is_xml(in, in_len) || key_name == NULL || out == NULL || in_len >= out_cap) {
		return 0U;
	}
	if (!vayu_f47_find_root_dict(in, in_len, &r_open, &r_end)) {
		return 0U;
	}
	if (!vayu_f47_find_dict_direct_key(in, r_open, r_end, key_name, &from, &vfrom, &to, NULL)) {
		memcpy(out, in, in_len);
		out[in_len] = '\0';
		return in_len;
	}
	size_t tail = in_len - to;
	if (from + tail >= out_cap) {
		return 0U;
	}
	memcpy(out, in, from);
	memcpy(out + from, in + to, tail);
	out[from + tail] = '\0';
	if (changed_out != NULL) *changed_out = true;
	return from + tail;
}

/* Return true iff `svc_name` is declared directly inside root `<key>MachServices</key>`. */
static inline bool
vayu_f47_plist_has_mach_service(const char *in, size_t in_len, const char *svc_name)
{
	size_t r_open = 0U, r_end = 0U;
	size_t vfrom = 0U;

	if (!vayu_f47_is_xml(in, in_len) || svc_name == NULL) {
		return false;
	}
	if (!vayu_f47_find_root_dict(in, in_len, &r_open, &r_end)) {
		return false;
	}
	if (!vayu_f47_find_dict_direct_key(in, r_open, r_end, "MachServices", NULL, &vfrom, NULL, NULL)) {
		return false;
	}
	if (!vayu_f47_tag_at(in, r_end, vfrom, "dict", 4U, false)) {
		return false;
	}
	size_t dict_end = vayu_f47_elem_end(in, r_end, vfrom);
	if (dict_end == 0U) {
		return false;
	}
	return vayu_f47_find_dict_direct_key(in, vfrom, dict_end, svc_name, NULL, NULL, NULL, NULL);
}

/*
 * Ensure `<key>svc_name</key>\n\t\t<true/>` exists directly inside root `MachServices`.
 * Handles absent `MachServices`, empty self-closing `<dict/>`, and populated `<dict>...</dict>`.
 * Strictly idempotent.
 */
static inline size_t
vayu_f47_plist_ensure_mach_service(const char *in, size_t in_len, const char *svc_name,
    char *out, size_t out_cap, bool *changed_out)
{
	size_t r_open = 0U, r_end = 0U;
	size_t vfrom = 0U;
	size_t slen;

	if (changed_out != NULL) *changed_out = false;
	if (!vayu_f47_is_xml(in, in_len) || svc_name == NULL || out == NULL || in_len >= out_cap) {
		return 0U;
	}
	slen = strlen(svc_name);
	if (slen == 0U || slen > 240U) {
		return 0U;
	}
	if (!vayu_f47_find_root_dict(in, in_len, &r_open, &r_end)) {
		return 0U;
	}
	if (!vayu_f47_find_dict_direct_key(in, r_open, r_end, "MachServices", NULL, &vfrom, NULL, NULL)) {
		char block[320];
		if (slen + 48U >= sizeof(block)) {
			return 0U;
		}
		size_t p = 0U;
		memcpy(block + p, "<dict>\n\t\t<key>", 14U); p += 14U;
		memcpy(block + p, svc_name, slen); p += slen;
		memcpy(block + p, "</key>\n\t\t<true/>\n\t</dict>", 25U); p += 25U;
		block[p] = '\0';
		return vayu_f47_plist_set_root_key(in, in_len, "MachServices", block, out, out_cap, changed_out);
	}
	if (!vayu_f47_tag_at(in, r_end, vfrom, "dict", 4U, false)) {
		return 0U;
	}
	size_t dict_end = vayu_f47_elem_end(in, r_end, vfrom);
	if (dict_end == 0U) {
		return 0U;
	}
	/* Self-closing `<dict/>`? Expand to populated dict. */
	if (dict_end >= vfrom + 2U && in[dict_end - 2U] == '/' && in[dict_end - 1U] == '>') {
		char block[320];
		if (slen + 48U >= sizeof(block)) {
			return 0U;
		}
		size_t p = 0U;
		memcpy(block + p, "<dict>\n\t\t<key>", 14U); p += 14U;
		memcpy(block + p, svc_name, slen); p += slen;
		memcpy(block + p, "</key>\n\t\t<true/>\n\t</dict>", 25U); p += 25U;
		block[p] = '\0';
		size_t new_len = vfrom + p + (in_len - dict_end);
		if (new_len >= out_cap) {
			return 0U;
		}
		memcpy(out, in, vfrom);
		memcpy(out + vfrom, block, p);
		memcpy(out + vfrom + p, in + dict_end, in_len - dict_end);
		out[new_len] = '\0';
		if (changed_out != NULL) *changed_out = true;
		return new_len;
	}
	if (dict_end < 7U || memcmp(in + dict_end - 7U, "</dict>", 7) != 0) {
		return 0U;
	}
	if (vayu_f47_find_dict_direct_key(in, vfrom, dict_end, svc_name, NULL, NULL, NULL, NULL)) {
		memcpy(out, in, in_len);
		out[in_len] = '\0';
		return in_len;
	}
	size_t ins_at = dict_end - 7U;
	size_t ins_len = 7U + slen + 17U;
	if (in_len + ins_len >= out_cap) {
		return 0U;
	}
	size_t pos = 0U;
	memcpy(out + pos, in, ins_at); pos += ins_at;
	memcpy(out + pos, "\t\t<key>", 7U); pos += 7U;
	memcpy(out + pos, svc_name, slen); pos += slen;
	memcpy(out + pos, "</key>\n\t\t<true/>\n\t", 17U); pos += 17U;
	memcpy(out + pos, in + ins_at, in_len - ins_at);
	pos += in_len - ins_at;
	out[pos] = '\0';
	if (changed_out != NULL) *changed_out = true;
	return pos;
}

/*
 * Remove `<key>svc_name</key><value>` strictly from root `MachServices`.
 * Handles `<true/>`, `<false/>`, and nested `<dict>...</dict>` values cleanly.
 * Strictly idempotent.
 */
static inline size_t
vayu_f47_plist_remove_mach_service(const char *in, size_t in_len, const char *svc_name,
    char *out, size_t out_cap, bool *changed_out)
{
	size_t r_open = 0U, r_end = 0U;
	size_t vfrom = 0U;
	size_t from = 0U, to = 0U;

	if (changed_out != NULL) *changed_out = false;
	if (!vayu_f47_is_xml(in, in_len) || svc_name == NULL || out == NULL || in_len >= out_cap) {
		return 0U;
	}
	if (!vayu_f47_find_root_dict(in, in_len, &r_open, &r_end)) {
		return 0U;
	}
	if (!vayu_f47_find_dict_direct_key(in, r_open, r_end, "MachServices", NULL, &vfrom, NULL, NULL)) {
		memcpy(out, in, in_len);
		out[in_len] = '\0';
		return in_len;
	}
	if (!vayu_f47_tag_at(in, r_end, vfrom, "dict", 4U, false)) {
		return 0U;
	}
	size_t dict_end = vayu_f47_elem_end(in, r_end, vfrom);
	if (dict_end == 0U) {
		return 0U;
	}
	if (!vayu_f47_find_dict_direct_key(in, vfrom, dict_end, svc_name, &from, NULL, &to, NULL)) {
		memcpy(out, in, in_len);
		out[in_len] = '\0';
		return in_len;
	}
	size_t tail = in_len - to;
	if (from + tail >= out_cap) {
		return 0U;
	}
	memcpy(out, in, from);
	memcpy(out + from, in + to, tail);
	out[from + tail] = '\0';
	if (changed_out != NULL) *changed_out = true;
	return from + tail;
}

/*
 * Resolve a table of `(service, owner_label)` MachServices ownership rules against
 * an arbitrary LaunchDaemon XML plist.
 *  - If plist Label == rule.owner_label -> ensures rule.service is in MachServices.
 *  - Otherwise -> removes rule.service from MachServices if present.
 * Requires a separate `scratch` buffer of size `scratch_cap` (zero heap allocations).
 * Returns output length, or 0 on binary plist / malformed XML / overflow.
 */
static inline size_t
vayu_f47_plist_resolve_rules(const char *in, size_t in_len,
    const struct vayu_f47_service_rule *rules, size_t rule_count,
    char *out, size_t out_cap, char *scratch, size_t scratch_cap,
    struct vayu_f47_resolve_stats *stats_out)
{
	struct vayu_f47_resolve_stats st = { 0, 0, false, false, false };
	char label[192];

	if (in == NULL || out == NULL || scratch == NULL || out == scratch ||
	    in_len >= out_cap || in_len >= scratch_cap) {
		st.error = true;
		if (stats_out != NULL) *stats_out = st;
		return 0U;
	}
	if (vayu_f47_is_bplist(in, in_len)) {
		st.rejected_binary = true;
		if (stats_out != NULL) *stats_out = st;
		return 0U;
	}
	if (!vayu_f47_is_xml(in, in_len) || !vayu_f47_plist_get_label(in, in_len, label, sizeof(label))) {
		st.error = true;
		if (stats_out != NULL) *stats_out = st;
		return 0U;
	}

	/* Ping-pong between `out` and `scratch` without touching `in`. */
	memcpy(out, in, in_len);
	out[in_len] = '\0';
	size_t cur_len = in_len;

	for (size_t i = 0U; i < rule_count; i++) {
		if (rules == NULL || rules[i].service == NULL || rules[i].owner_label == NULL) {
			continue;
		}
		bool is_owner = (strcmp(label, rules[i].owner_label) == 0);
		bool chg = false;
		size_t next_len;

		if (is_owner) {
			next_len = vayu_f47_plist_ensure_mach_service(out, cur_len,
			    rules[i].service, scratch, scratch_cap, &chg);
		} else {
			next_len = vayu_f47_plist_remove_mach_service(out, cur_len,
			    rules[i].service, scratch, scratch_cap, &chg);
		}
		if (next_len == 0U || next_len >= out_cap) {
			st.error = true;
			if (stats_out != NULL) *stats_out = st;
			return 0U;
		}
		if (chg) {
			memcpy(out, scratch, next_len);
			out[next_len] = '\0';
			cur_len = next_len;
			st.changed = true;
			if (is_owner) {
				st.added++;
			} else {
				st.removed++;
			}
		}
	}

	if (stats_out != NULL) {
		*stats_out = st;
	}
	return cur_len;
}

/* Convenience wrapper: sanitize com.apple.sharingd.plist or com.apple.rapportd.plist using F47 rules. */
static inline size_t
vayu_f47_plist_sanitize_airdrop_daemon(const char *in, size_t in_len,
    char *out, size_t out_cap, char *scratch, size_t scratch_cap,
    struct vayu_f47_resolve_stats *stats_out)
{
	size_t nrules = 0U;
	const struct vayu_f47_service_rule *rules = vayu_f47_default_idswake_rules(&nrules);
	return vayu_f47_plist_resolve_rules(in, in_len, rules, nrules,
	    out, out_cap, scratch, scratch_cap, stats_out);
}

/*
 * Sanitize com.apple.mDNSResponder.plist (Label com.apple.mDNSResponder.reloaded):
 *   KeepAlive = <true/>
 *   EnablePressuredExit = <false/>
 *   ThrottleInterval = <integer>2</integer>
 *   remove root EnableTransactions
 * Strictly idempotent.
 */
static inline size_t
vayu_f47_plist_sanitize_mdns(const char *in, size_t in_len,
    char *out, size_t out_cap, char *scratch, size_t scratch_cap,
    struct vayu_f47_resolve_stats *stats_out)
{
	struct vayu_f47_resolve_stats st = { 0, 0, false, false, false };

	if (in == NULL || out == NULL || scratch == NULL || out == scratch ||
	    in_len >= out_cap || in_len >= scratch_cap) {
		st.error = true;
		if (stats_out != NULL) *stats_out = st;
		return 0U;
	}
	if (vayu_f47_is_bplist(in, in_len)) {
		st.rejected_binary = true;
		if (stats_out != NULL) *stats_out = st;
		return 0U;
	}
	if (!vayu_f47_is_xml(in, in_len)) {
		st.error = true;
		if (stats_out != NULL) *stats_out = st;
		return 0U;
	}

	memcpy(out, in, in_len);
	out[in_len] = '\0';
	size_t cur_len = in_len;

	static const struct {
		const char *key;
		const char *val; /* NULL = remove */
	} k_ops[] = {
		{ "KeepAlive",           "<true/>" },
		{ "EnablePressuredExit", "<false/>" },
		{ "ThrottleInterval",    "<integer>2</integer>" },
		{ "EnableTransactions",  NULL },
	};

	for (size_t i = 0U; i < sizeof(k_ops) / sizeof(k_ops[0]); i++) {
		bool chg = false;
		size_t next_len;
		if (k_ops[i].val != NULL) {
			next_len = vayu_f47_plist_set_root_key(out, cur_len,
			    k_ops[i].key, k_ops[i].val, scratch, scratch_cap, &chg);
		} else {
			next_len = vayu_f47_plist_remove_root_key(out, cur_len,
			    k_ops[i].key, scratch, scratch_cap, &chg);
		}
		if (next_len == 0U || next_len >= out_cap) {
			st.error = true;
			if (stats_out != NULL) *stats_out = st;
			return 0U;
		}
		if (chg) {
			memcpy(out, scratch, next_len);
			out[next_len] = '\0';
			cur_len = next_len;
			st.changed = true;
			if (k_ops[i].val != NULL) st.added++;
			else st.removed++;
		}
	}

	if (stats_out != NULL) {
		*stats_out = st;
	}
	return cur_len;
}

/* Audit a (sharingd, rapportd) XML plist pair against the F47 idswake rules. */
static inline bool
vayu_f47_plist_audit_pair(const char *sh_xml, size_t sh_len,
    const char *rp_xml, size_t rp_len, struct vayu_f47_pair_audit *audit_out)
{
	struct vayu_f47_pair_audit au = { 0, 0, 0, false };
	size_t nrules = 0U;
	const struct vayu_f47_service_rule *rules = vayu_f47_default_idswake_rules(&nrules);

	if (!vayu_f47_is_xml(sh_xml, sh_len) || !vayu_f47_is_xml(rp_xml, rp_len)) {
		if (audit_out != NULL) *audit_out = au;
		return false;
	}
	for (size_t i = 0U; i < nrules; i++) {
		if (vayu_f47_plist_has_mach_service(sh_xml, sh_len, rules[i].service)) {
			au.sharingd_owned++;
		} else {
			au.sharingd_missing++;
		}
		if (vayu_f47_plist_has_mach_service(rp_xml, rp_len, rules[i].service)) {
			au.rapportd_conflicts++;
		}
	}
	au.clean = (au.sharingd_missing == 0U && au.rapportd_conflicts == 0U);
	if (audit_out != NULL) {
		*audit_out = au;
	}
	return au.clean;
}

#endif /* _VAYU_AIRDROP_F47_PLIST_LOGIC_H_ */
