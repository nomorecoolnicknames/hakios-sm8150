/*
 * vayu_mac13_cmio_init_f45_logic.h -- Pure C11 shared opt-in logic for macOS 13.4
 * CoreMediaIO DAL plugin visibility in init (`src/macos_root.h`) and HakiosCamera.plugin.
 *
 * Strictly opt-in behind boot-args (default 0 = zero mounts, zero devices):
 *   - `vayu_mac_cmio=1` (or `vayu_mac_f38=1` without `vayu_mac_cmio=0`) enables
 *     HakiosCamera.plugin overlay into `/Library/CoreMediaIO/Plug-Ins/DAL/` and
 *     `com.apple.cmio.registerassistantservice` LaunchDaemon overlay.
 *   - If `macos_cam_enable=1` is ALSO set (which runs `vayucamd` + `VayuCamDAL.plugin`),
 *     HakiosCamera.plugin cleanly yields (publishes 0 devices) unless `vayu_mac_cmio=2`
 *     explicitly forces both, preventing duplicate cameras or `/dev/hakios-camera` contention.
 */
#ifndef VAYU_MAC13_CMIO_INIT_F45_LOGIC_H
#define VAYU_MAC13_CMIO_INIT_F45_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline size_t
vayu_f45_strlen(const char *s)
{
	size_t n = 0u;
	while (s[n] != '\0') {
		n++;
	}
	return n;
}

static inline bool
vayu_f45_memeq(const char *a, const char *b, size_t n)
{
	for (size_t i = 0u; i < n; i++) {
		if (a[i] != b[i]) {
			return false;
		}
	}
	return true;
}

static inline bool
vayu_f45_bootarg_u32(const char *bootargs, const char *name, uint32_t *out)
{
	if (bootargs == NULL || name == NULL || name[0] == '\0') {
		return false;
	}
	size_t nlen = vayu_f45_strlen(name);
	const char *p = bootargs;
	bool found = false;
	uint32_t val = 0u;

	while (*p != '\0') {
		while (*p == ' ' || *p == '\t' || *p == '\n') {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		const char *tok = p;
		while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n') {
			p++;
		}
		size_t tlen = (size_t)(p - tok);
		if (tlen <= nlen + 1u || tok[nlen] != '=') {
			continue;
		}
		if (!vayu_f45_memeq(tok, name, nlen)) {
			continue;
		}
		const char *vp = tok + nlen + 1u;
		size_t vlen = tlen - nlen - 1u;
		if (vlen == 0u || vlen > 10u) {
			continue;
		}
		uint64_t acc = 0u;
		bool ok = true;
		for (size_t i = 0u; i < vlen; i++) {
			if (vp[i] < '0' || vp[i] > '9') {
				ok = false;
				break;
			}
			acc = acc * 10u + (uint64_t)(vp[i] - '0');
			if (acc > UINT32_MAX) {
				ok = false;
				break;
			}
		}
		if (ok) {
			val = (uint32_t)acc;
			found = true;
		}
	}
	if (found && out != NULL) {
		*out = val;
	}
	return found;
}

/*
 * Returns true if init (`macos_root.h`) should expose HakiosCamera.plugin at
 * `/Library/CoreMediaIO/Plug-Ins/DAL/HakiosCamera.plugin`.
 */
static inline bool
vayu_f45_cmio_dal_mount_enabled(const char *bootargs)
{
	uint32_t v = 0u;
	bool enabled = false;

	if (vayu_f45_bootarg_u32(bootargs, "vayu_mac_f38", &v) && v != 0u) {
		enabled = true;
	}
	if (vayu_f45_bootarg_u32(bootargs, "vayu_mac_cmio", &v)) {
		enabled = (v != 0u);
	}
	return enabled;
}

/*
 * Returns true if HakiosCamera.plugin itself should publish its CMIO devices.
 * Yields cleanly when `macos_cam_enable=1` (vayucamd + VayuCamDAL.plugin) is active
 * unless `vayu_mac_cmio >= 2` explicitly requests override.
 */
static inline bool
vayu_f45_cmio_plugin_should_publish(const char *bootargs)
{
	if (!vayu_f45_cmio_dal_mount_enabled(bootargs)) {
		return false;
	}
	uint32_t cmio = 0u, cam_en = 0u;
	bool has_cmio = vayu_f45_bootarg_u32(bootargs, "vayu_mac_cmio", &cmio);
	if (vayu_f45_bootarg_u32(bootargs, "macos_cam_enable", &cam_en) && cam_en != 0u) {
		if (!has_cmio || cmio < 2u) {
			return false; /* Yield to vayucamd + VayuCamDAL.plugin */
		}
	}
	return true;
}

/*
 * Returns true if init should also union-mount `com.apple.cmio.registerassistantservice.plist`
 * independently (when `vayu_mac_cmio=1` is on and `macos_cam_enable` is off).
 */
static inline bool
vayu_f45_cmio_needs_assistant_job(const char *bootargs)
{
	if (!vayu_f45_cmio_dal_mount_enabled(bootargs)) {
		return false;
	}
	uint32_t cam_en = 0u;
	if (vayu_f45_bootarg_u32(bootargs, "macos_cam_enable", &cam_en) && cam_en != 0u) {
		return false; /* macos_subsystem_jobs("cam") already mounts it */
	}
	return true;
}

#endif /* VAYU_MAC13_CMIO_INIT_F45_LOGIC_H */
