/*
 * vayu_mac_cmio_bridge.c -- Polished Native macOS 13.4 CoreMediaIO DAL Plugin (`HakiosCamera.plugin`)
 * for HakiOS on POCO X3 Pro (vayu, SM8150) -- Round f43 (F43-10).
 *
 * Fixes over f38 (`n10_mac13_full/vayu_mac_cmio_bridge.c`):
 *   1. Fixed kernel ABI magic mismatch: "HAKICAM1" -> "RWFRAME1" (bsd/sys/hakios.camera.h).
 *   2. Fixed sensor switch command enum & struct size: cmd 2 (KEEP, 16 B) -> cmd 3
 *      (HAKIOS_CAMERA_SENSOR, 24 B `struct hakios_camera_command`).
 *   3. Fixed `struct hakios_camera_frame` layout (added `uint32_t reserved[4]`, exact 120 B ABI).
 *   4. Replaced grayscale-only RAW10 fallback with bounds-checked 2x2 Bayer RAW10 -> 32BGRA color
 *      demosaic with black-level subtraction (`vayu_cmio_raw10_to_bgra()`).
 *   5. Wired complete `CMIOHardwarePlugInInterface` COM vtable (`QueryInterface`, `AddRef`, `Release`,
 *      `Initialize`, `InitializeWithObjectID`, `Teardown`, property queries, `DeviceStartStream`,
 *      `DeviceStopStream`, `StreamCopyBufferQueue`) and per-stream thread context + clean teardown.
 *
 * Strictly opt-in behind kern.bootargs `vayu_mac_cmio=1` (or `vayu_mac_f38=1` without `vayu_mac_cmio=0`).
 * When off, InitializeWithObjectID() publishes 0 devices and returns kCMIOHardwareNoError immediately.
 *
 * Install path on macOS 13.4:
 *   /Library/CoreMediaIO/Plug-Ins/DAL/HakiosCamera.plugin
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifdef __APPLE__
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#endif

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* ---- Exact kernel ABI from bsd/sys/hakios.camera.h -------------------------------------------- */

#define VAYU_CAM_DEV_PATH        "/dev/hakios-camera"
#define VAYU_CAM_MAGIC           "RWFRAME1"
#define VAYU_CAM_CMD_EXPOSURE    1u
#define VAYU_CAM_CMD_KEEP        2u
#define VAYU_CAM_CMD_SENSOR      3u
#define VAYU_CAM_CMD_FOCUS       4u
#define VAYU_CAM_MAX_DIM         8192u

struct vayu_cam_cmd {
	uint32_t command;
	uint32_t bytes;
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
};

struct vayu_cam_frame_hdr {
	char     magic[8];
	uint32_t header_bytes;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t format;
	uint32_t bayer;
	uint32_t black;
	uint64_t sequence;
	uint64_t time;
	uint32_t exposure_lines;
	uint32_t line_ns;
	uint32_t gain;
	uint32_t gain_unity;
	uint32_t gain_max;
	uint32_t frame_lines;
	uint32_t frame_lines_min;
	uint32_t frame_lines_max;
	uint32_t margin;
	uint32_t sensor;
	uint32_t mode;
	uint32_t focus;
	uint32_t reserved[4];
};

_Static_assert(sizeof(struct vayu_cam_cmd) == 24,
    "vayu_cam_cmd must match 24-byte hakios_camera_command");
_Static_assert(sizeof(struct vayu_cam_frame_hdr) == 120,
    "vayu_cam_frame_hdr must match 120-byte hakios_camera_frame");

typedef struct {
	uint32_t    sensor_id;
	const char *name;
	const char *uid;
	uint32_t    width;
	uint32_t    height;
	uint32_t    fps;
	bool        requires_uw_arg;
} vayu_cmio_sensor_desc_t;

static const vayu_cmio_sensor_desc_t kVayuSensors[] = {
	{ 1u, "vayu Rear Wide (IMX582)",  "com.hakios.vayu.cam.rear.imx582",  1920u, 1080u, 30u, false },
	{ 2u, "vayu Front (S5K3T2)",      "com.hakios.vayu.cam.front.s5k3t2", 1280u,  720u, 30u, false },
	{ 3u, "vayu Ultrawide (OV8856)",  "com.hakios.vayu.cam.uw.ov8856",    1632u, 1224u, 30u, true  },
};

/* ---- Self-contained boot-arg parser (matches vayu_mac_f38_logic.h, last-occurrence wins) ------ */

static inline bool
vayu_cmio_parse_u32(const char *bootargs, const char *name, uint32_t *out)
{
	if (bootargs == NULL || name == NULL || name[0] == '\0') {
		return false;
	}
	size_t nlen = strlen(name);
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
		if (memcmp(tok, name, nlen) != 0) {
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

static inline bool
vayu_cmio_is_enabled(const char *bootargs)
{
	uint32_t v = 0u;
	bool enabled = false;

	if (vayu_cmio_parse_u32(bootargs, "vayu_mac_f38", &v) && v != 0u) {
		enabled = true;
	}
	if (vayu_cmio_parse_u32(bootargs, "vayu_mac_cmio", &v)) {
		enabled = (v != 0u);
	}
	return enabled;
}

/* Pure-C sensor table enumeration helper (unit-testable on non-Apple hosts too) */
static inline uint32_t
vayu_cmio_enumerate_sensors(const char *bootargs, uint32_t out_ids[3])
{
	uint32_t uw = 0u, n = 0u;

	if (!vayu_cmio_is_enabled(bootargs)) {
		return 0u;
	}
	(void)vayu_cmio_parse_u32(bootargs, "vayu_cam_uw", &uw);
	for (uint32_t i = 0u; i < (uint32_t)(sizeof(kVayuSensors) / sizeof(kVayuSensors[0])); i++) {
		if (kVayuSensors[i].requires_uw_arg && uw == 0u) {
			continue;
		}
		if (out_ids != NULL) {
			out_ids[n] = kVayuSensors[i].sensor_id;
		}
		n++;
	}
	return n;
}

/* Pure-C bounds-checked 2x2 Bayer MIPI RAW10 -> 32BGRA color demosaic (unit-testable on host) */
static inline int
vayu_cmio_raw10_to_bgra(const uint8_t *raw, size_t raw_bytes, uint32_t stride,
    uint32_t w, uint32_t h, uint32_t bayer, uint32_t black,
    uint8_t *bgra, uint32_t bgra_stride)
{
	if (raw == NULL || bgra == NULL) {
		return -EINVAL;
	}
	if (w < 4u || h < 2u || (w & 1u) != 0u || (h & 1u) != 0u ||
	    w > VAYU_CAM_MAX_DIM || h > VAYU_CAM_MAX_DIM) {
		return -EINVAL;
	}
	if (bayer > 3u || black >= 1023u) {
		return -EINVAL;
	}
	size_t min_stride = ((size_t)w * 5u + 3u) / 4u;
	if (stride < min_stride || raw_bytes / stride < h) {
		return -ENOBUFS;
	}
	if (bgra_stride < w * 4u) {
		return -ENOBUFS;
	}

	static const int kR[4]  = { 0, 1, 2, 3 };
	static const int kB[4]  = { 3, 2, 1, 0 };
	static const int kG0[4] = { 1, 0, 0, 1 };
	static const int kG1[4] = { 2, 3, 3, 2 };
	int ri = kR[bayer & 3u];
	int bi = kB[bayer & 3u];
	int g0i = kG0[bayer & 3u];
	int g1i = kG1[bayer & 3u];
	uint32_t range = 1023u - black;

	for (uint32_t y = 0u; y < h; y += 2u) {
		const uint8_t *sr0 = raw + (size_t)y * stride;
		const uint8_t *sr1 = raw + (size_t)(y + 1u) * stride;
		uint8_t *dr0 = bgra + (size_t)y * bgra_stride;
		uint8_t *dr1 = bgra + (size_t)(y + 1u) * bgra_stride;

		for (uint32_t x = 0u; x < w; x += 2u) {
			size_t grp = (size_t)(x >> 2) * 5u;
			unsigned o = (x & 2u);
			uint32_t p[4];

			p[0] = ((uint32_t)sr0[grp + o]      << 2) | ((sr0[grp + 4u] >> (o * 2u))      & 3u);
			p[1] = ((uint32_t)sr0[grp + o + 1u] << 2) | ((sr0[grp + 4u] >> (o * 2u + 2u)) & 3u);
			p[2] = ((uint32_t)sr1[grp + o]      << 2) | ((sr1[grp + 4u] >> (o * 2u))      & 3u);
			p[3] = ((uint32_t)sr1[grp + o + 1u] << 2) | ((sr1[grp + 4u] >> (o * 2u + 2u)) & 3u);

			for (int k = 0; k < 4; k++) {
				p[k] = (p[k] > black) ? (p[k] - black) : 0u;
			}

			uint8_t r8 = (uint8_t)((p[ri] * 255u) / range);
			uint8_t g8 = (uint8_t)((((p[g0i] + p[g1i]) / 2u) * 255u) / range);
			uint8_t b8 = (uint8_t)((p[bi] * 255u) / range);

			uint8_t *q00 = dr0 + (size_t)x * 4u;
			uint8_t *q01 = q00 + 4u;
			uint8_t *q10 = dr1 + (size_t)x * 4u;
			uint8_t *q11 = q10 + 4u;

			q00[0] = b8; q00[1] = g8; q00[2] = r8; q00[3] = 0xffu;
			q01[0] = b8; q01[1] = g8; q01[2] = r8; q01[3] = 0xffu;
			q10[0] = b8; q10[1] = g8; q10[2] = r8; q10[3] = 0xffu;
			q11[0] = b8; q11[1] = g8; q11[2] = r8; q11[3] = 0xffu;
		}
	}
	return 0;
}

#ifdef __APPLE__

#include <sys/sysctl.h>
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>

#ifdef VAYU_CMIO_STUB_SDK
/*
 * Minimal macOS 13.4 CoreMediaIO DAL ABI definitions for Linux cross-compilation when
 * CoreMediaIO.framework headers are not present in the cross-compile sysroot.
 * Exact binary ABI matches macOS 13.4 CoreMediaIO/CMIOHardwarePlugIn.h.
 */
#include <CoreFoundation/CFPlugInCOM.h>

typedef uint32_t CMIOObjectID;
typedef uint32_t CMIOClassID;
typedef uint32_t CMIOObjectPropertySelector;
typedef uint32_t CMIOObjectPropertyScope;
typedef uint32_t CMIOObjectPropertyElement;
typedef CMIOObjectID CMIODeviceID;
typedef CMIOObjectID CMIOStreamID;
typedef void (*CMIODeviceStreamQueueAlteredProc)(CMIOStreamID streamID, void *token, void *refCon);

typedef struct CMIOObjectPropertyAddress {
	CMIOObjectPropertySelector mSelector;
	CMIOObjectPropertyScope    mScope;
	CMIOObjectPropertyElement  mElement;
} CMIOObjectPropertyAddress;

#define VAYU_FOURCC(a, b, c, d) \
	(((uint32_t)(uint8_t)(a) << 24) | ((uint32_t)(uint8_t)(b) << 16) | \
	 ((uint32_t)(uint8_t)(c) << 8)  | ((uint32_t)(uint8_t)(d)))

enum {
	kCMIOHardwareNoError                  = 0,
	kCMIOHardwareUnspecifiedError         = VAYU_FOURCC('w', 'h', 'a', 't'),
	kCMIOHardwareUnknownPropertyError     = VAYU_FOURCC('w', 'h', 'o', '?'),
	kCMIOHardwareBadPropertySizeError     = VAYU_FOURCC('!', 's', 'i', 'z'),
	kCMIOHardwareIllegalOperationError    = VAYU_FOURCC('n', 'o', 'p', 'e'),
	kCMIOHardwareBadObjectError           = VAYU_FOURCC('!', 'o', 'b', 'j'),
	kCMIOObjectSystemObject               = 1,
	kCMIODeviceClassID                    = VAYU_FOURCC('a', 'd', 'e', 'v'),
	kCMIOStreamClassID                    = VAYU_FOURCC('a', 's', 't', 'r'),
	kCMIOObjectPropertyName               = VAYU_FOURCC('l', 'n', 'a', 'm'),
	kCMIODevicePropertyDeviceUID          = VAYU_FOURCC('u', 'i', 'd', ' '),
	kCMIODevicePropertyStreams            = VAYU_FOURCC('s', 't', 'm', '#'),
	kCMIODevicePropertyDeviceIsRunning    = VAYU_FOURCC('g', 'o', 'i', 'n'),
	kCMIOStreamPropertyDirection          = VAYU_FOURCC('s', 'd', 'i', 'r'),
};

struct CMIOHardwarePlugInInterface;
typedef struct CMIOHardwarePlugInInterface **CMIOHardwarePlugInRef;

typedef struct CMIOHardwarePlugInInterface {
	IUNKNOWN_C_GUTS;
	OSStatus (*Initialize)(CMIOHardwarePlugInRef self);
	OSStatus (*InitializeWithObjectID)(CMIOHardwarePlugInRef self, CMIOObjectID objectID);
	OSStatus (*Teardown)(CMIOHardwarePlugInRef self);
	void     (*ObjectShow)(CMIOHardwarePlugInRef self, CMIOObjectID objectID);
	Boolean  (*ObjectHasProperty)(CMIOHardwarePlugInRef self, CMIOObjectID objectID,
	             const CMIOObjectPropertyAddress *address);
	OSStatus (*ObjectIsPropertySettable)(CMIOHardwarePlugInRef self, CMIOObjectID objectID,
	             const CMIOObjectPropertyAddress *address, Boolean *isSettable);
	OSStatus (*ObjectGetPropertyDataSize)(CMIOHardwarePlugInRef self, CMIOObjectID objectID,
	             const CMIOObjectPropertyAddress *address, UInt32 qualifierDataSize,
	             const void *qualifierData, UInt32 *dataSize);
	OSStatus (*ObjectGetPropertyData)(CMIOHardwarePlugInRef self, CMIOObjectID objectID,
	             const CMIOObjectPropertyAddress *address, UInt32 qualifierDataSize,
	             const void *qualifierData, UInt32 dataSize, UInt32 *dataUsed, void *data);
	OSStatus (*ObjectSetPropertyData)(CMIOHardwarePlugInRef self, CMIOObjectID objectID,
	             const CMIOObjectPropertyAddress *address, UInt32 qualifierDataSize,
	             const void *qualifierData, UInt32 dataSize, const void *data);
	OSStatus (*DeviceSuspend)(CMIOHardwarePlugInRef self, CMIODeviceID device);
	OSStatus (*DeviceResume)(CMIOHardwarePlugInRef self, CMIODeviceID device);
	OSStatus (*DeviceStartStream)(CMIOHardwarePlugInRef self, CMIODeviceID device, CMIOStreamID stream);
	OSStatus (*DeviceStopStream)(CMIOHardwarePlugInRef self, CMIODeviceID device, CMIOStreamID stream);
	OSStatus (*DeviceProcessAVCCommand)(CMIOHardwarePlugInRef self, CMIODeviceID device, void *ioAVCCommand);
	OSStatus (*DeviceProcessRS422Command)(CMIOHardwarePlugInRef self, CMIODeviceID device, void *ioRS422Command);
	OSStatus (*StreamCopyBufferQueue)(CMIOHardwarePlugInRef self, CMIOStreamID stream,
	             CMIODeviceStreamQueueAlteredProc queueAlteredProc, void *queueAlteredRefCon,
	             CMSimpleQueueRef *queue);
	OSStatus (*StreamDeckPlay)(CMIOHardwarePlugInRef self, CMIOStreamID stream);
	OSStatus (*StreamDeckStop)(CMIOHardwarePlugInRef self, CMIOStreamID stream);
	OSStatus (*StreamDeckJog)(CMIOHardwarePlugInRef self, CMIOStreamID stream, SInt32 speed);
	OSStatus (*StreamDeckCueTo)(CMIOHardwarePlugInRef self, CMIOStreamID stream, Float64 frameNumber, Boolean playOnCue);
} CMIOHardwarePlugInInterface;

extern OSStatus CMIOObjectCreate(CMIOHardwarePlugInRef owningPlugIn, CMIOObjectID owningObjectID,
    CMIOClassID classID, CMIOObjectID *objectID);
extern OSStatus CMIOObjectsPublishedAndDied(CMIOHardwarePlugInRef owningPlugIn, CMIOObjectID owningObjectID,
    UInt32 numberOfPublishedObjects, const CMIOObjectID *publishedObjects,
    UInt32 numberOfDeadObjects, const CMIOObjectID *deadObjects);

#define kCMIOHardwarePlugInTypeID \
	CFUUIDGetConstantUUIDWithBytes(NULL, \
	    0x30, 0x01, 0x0C, 0x1C, 0x93, 0xBF, 0x11, 0xD8, \
	    0x8B, 0x5B, 0x00, 0x0A, 0x95, 0xAF, 0x9C, 0x6A)
#define kCMIOHardwarePlugInInterfaceID \
	CFUUIDGetConstantUUIDWithBytes(NULL, \
	    0x45, 0x4E, 0x8F, 0x9C, 0xE7, 0x1C, 0x4E, 0x8F, \
	    0x98, 0xB8, 0x1B, 0x8C, 0xD0, 0x9E, 0x4A, 0x10)
#else
#include <CoreMediaIO/CMIOHardwarePlugIn.h>
#endif /* VAYU_CMIO_STUB_SDK */

typedef struct vayu_cmio_plugin vayu_cmio_plugin_t;

typedef struct {
	vayu_cmio_plugin_t *plug;
	uint32_t            idx;
} vayu_cmio_stream_ctx_t;

struct vayu_cmio_plugin {
	CMIOHardwarePlugInInterface      *vtable;
	ULONG                             refcount;
	CMIOObjectID                      plugin_id;
	CMIOObjectID                      dev_ids[3];
	CMIOObjectID                      stream_ids[3];
	uint32_t                          sensor_ids[3];
	uint32_t                          sensor_count;
	CMSimpleQueueRef                  queue[3];
	CMIODeviceStreamQueueAlteredProc  altered_proc[3];
	void                             *altered_refcon[3];
	pthread_t                         reader_thr[3];
	bool                              thr_active[3];
	volatile bool                     streaming[3];
	vayu_cmio_stream_ctx_t            stream_ctx[3];
	int                               cam_fd;
	pthread_mutex_t                   lock;
};

static int
vayu_cmio_find_by_dev(const vayu_cmio_plugin_t *plug, CMIOObjectID dev_id)
{
	for (uint32_t i = 0u; i < plug->sensor_count; i++) {
		if (plug->dev_ids[i] == dev_id) {
			return (int)i;
		}
	}
	return -1;
}

static int
vayu_cmio_find_by_stream(const vayu_cmio_plugin_t *plug, CMIOObjectID stream_id)
{
	for (uint32_t i = 0u; i < plug->sensor_count; i++) {
		if (plug->stream_ids[i] == stream_id) {
			return (int)i;
		}
	}
	return -1;
}

static void *
vayu_cmio_stream_thread(void *arg)
{
	vayu_cmio_stream_ctx_t *ctx = (vayu_cmio_stream_ctx_t *)arg;
	vayu_cmio_plugin_t *plug = ctx->plug;
	uint32_t idx = ctx->idx;
	const vayu_cmio_sensor_desc_t *desc = &kVayuSensors[plug->sensor_ids[idx] - 1u];

	size_t raw_stride = ((size_t)desc->width * 5u + 3u) / 4u;
	size_t buf_sz = sizeof(struct vayu_cam_frame_hdr) + raw_stride * desc->height;
	uint8_t *buf = (uint8_t *)malloc(buf_sz);
	if (buf == NULL) {
		return NULL;
	}

	pthread_mutex_lock(&plug->lock);
	if (plug->cam_fd < 0) {
		plug->cam_fd = open(VAYU_CAM_DEV_PATH, O_RDWR);
	}
	int fd = plug->cam_fd;
	if (fd >= 0) {
		struct vayu_cam_cmd cmd;
		memset(&cmd, 0, sizeof(cmd));
		cmd.command = VAYU_CAM_CMD_SENSOR;
		cmd.bytes = 0u;
		cmd.a = desc->sensor_id;
		cmd.b = 0u;
		ssize_t wn = write(fd, &cmd, sizeof(cmd));
		(void)wn;
	}
	pthread_mutex_unlock(&plug->lock);

	struct timespec ts_retry = { 0, 10000000L }; /* 10 ms */

	while (fd >= 0 && plug->streaming[idx]) {
		ssize_t n = read(fd, buf, buf_sz);
		if (n < (ssize_t)sizeof(struct vayu_cam_frame_hdr)) {
			(void)nanosleep(&ts_retry, NULL);
			continue;
		}
		struct vayu_cam_frame_hdr hdr;
		memcpy(&hdr, buf, sizeof(hdr));
		if (memcmp(hdr.magic, VAYU_CAM_MAGIC, 8) != 0 ||
		    hdr.header_bytes < sizeof(hdr) ||
		    (size_t)n < hdr.header_bytes) {
			continue;
		}
		size_t payload_bytes = (size_t)n - (size_t)hdr.header_bytes;
		if (hdr.width == 0u || hdr.height == 0u ||
		    hdr.width > VAYU_CAM_MAX_DIM || hdr.height > VAYU_CAM_MAX_DIM) {
			continue;
		}

		CVPixelBufferRef pb = NULL;
		if (CVPixelBufferCreate(kCFAllocatorDefault, hdr.width, hdr.height,
		    kCVPixelFormatType_32BGRA, NULL, &pb) != kCVReturnSuccess || pb == NULL) {
			continue;
		}
		CVPixelBufferLockBaseAddress(pb, 0);
		uint8_t *dst = (uint8_t *)CVPixelBufferGetBaseAddress(pb);
		uint32_t dst_stride = (uint32_t)CVPixelBufferGetBytesPerRow(pb);
		int drc = vayu_cmio_raw10_to_bgra(buf + hdr.header_bytes, payload_bytes,
		    hdr.stride, hdr.width, hdr.height, hdr.bayer, hdr.black, dst, dst_stride);
		CVPixelBufferUnlockBaseAddress(pb, 0);

		if (drc == 0) {
			CMVideoFormatDescriptionRef fmt = NULL;
			if (CMVideoFormatDescriptionCreateForImageBuffer(kCFAllocatorDefault, pb, &fmt) == noErr &&
			    fmt != NULL) {
				CMSampleTimingInfo timing;
				timing.duration = CMTimeMake(1, (int32_t)desc->fps);
				timing.presentationTimeStamp = CMTimeMake((int64_t)hdr.sequence, (int32_t)desc->fps);
				timing.decodeTimeStamp = kCMTimeInvalid;

				CMSampleBufferRef sb = NULL;
				if (CMSampleBufferCreateForImageBuffer(kCFAllocatorDefault, pb, true, NULL, NULL,
				    fmt, &timing, &sb) == noErr && sb != NULL) {
					if (plug->queue[idx] != NULL &&
					    CMSimpleQueueEnqueue(plug->queue[idx], sb) == noErr) {
						if (plug->altered_proc[idx] != NULL) {
							plug->altered_proc[idx](plug->stream_ids[idx], sb,
							    plug->altered_refcon[idx]);
						}
					} else {
						CFRelease(sb);
					}
				}
				CFRelease(fmt);
			}
		}
		CVPixelBufferRelease(pb);
	}
	free(buf);
	return NULL;
}

static HRESULT
vayu_cmio_query_interface(void *self, REFIID uuid, LPVOID *iface)
{
	vayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)self;
	if (iface == NULL) {
		return E_POINTER;
	}
	CFUUIDRef req = CFUUIDCreateFromUUIDBytes(NULL, uuid);
	bool match = (req != NULL) &&
	    (CFEqual(req, IUnknownUUID) || CFEqual(req, kCMIOHardwarePlugInInterfaceID));
	if (req != NULL) {
		CFRelease(req);
	}
	if (match) {
		plug->refcount++;
		*iface = self;
		return S_OK;
	}
	*iface = NULL;
	return E_NOINTERFACE;
}

static ULONG
vayu_cmio_add_ref(void *self)
{
	vayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)self;
	return ++plug->refcount;
}

static ULONG
vayu_cmio_release(void *self)
{
	vayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)self;
	if (plug->refcount > 0u) {
		plug->refcount--;
	}
	ULONG rc = plug->refcount;
	if (rc == 0u) {
		pthread_mutex_destroy(&plug->lock);
		free(plug);
	}
	return rc;
}

static OSStatus
vayu_cmio_init_with_id(CMIOHardwarePlugInRef self, CMIOObjectID objectID)
{
	vayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)self;
	char bootargs[4096];
	size_t blen = sizeof(bootargs) - 1u;

	memset(bootargs, 0, sizeof(bootargs));
	(void)sysctlbyname("kern.bootargs", bootargs, &blen, NULL, 0);
	plug->plugin_id = objectID;
	plug->sensor_count = vayu_cmio_enumerate_sensors(bootargs, plug->sensor_ids);
	if (plug->sensor_count == 0u) {
		return kCMIOHardwareNoError; /* Opt-in gate off: publish 0 devices */
	}
	for (uint32_t i = 0u; i < plug->sensor_count; i++) {
		plug->stream_ctx[i].plug = plug;
		plug->stream_ctx[i].idx = i;
		if (CMIOObjectCreate(self, kCMIOObjectSystemObject, kCMIODeviceClassID,
		    &plug->dev_ids[i]) == noErr) {
			(void)CMIOObjectCreate(self, plug->dev_ids[i], kCMIOStreamClassID,
			    &plug->stream_ids[i]);
			(void)CMSimpleQueueCreate(kCFAllocatorDefault, 4, &plug->queue[i]);
		}
	}
	(void)CMIOObjectsPublishedAndDied(self, kCMIOObjectSystemObject,
	    plug->sensor_count, plug->dev_ids, 0u, NULL);
	return kCMIOHardwareNoError;
}

static OSStatus
vayu_cmio_initialize(CMIOHardwarePlugInRef self)
{
	return vayu_cmio_init_with_id(self, 0u);
}

static OSStatus
vayu_cmio_teardown(CMIOHardwarePlugInRef self)
{
	vayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)self;
	for (uint32_t i = 0u; i < plug->sensor_count; i++) {
		plug->streaming[i] = false;
		if (plug->thr_active[i]) {
			(void)pthread_join(plug->reader_thr[i], NULL);
			plug->thr_active[i] = false;
		}
		if (plug->queue[i] != NULL) {
			CFRelease(plug->queue[i]);
			plug->queue[i] = NULL;
		}
	}
	pthread_mutex_lock(&plug->lock);
	if (plug->cam_fd >= 0) {
		(void)close(plug->cam_fd);
		plug->cam_fd = -1;
	}
	pthread_mutex_unlock(&plug->lock);
	return kCMIOHardwareNoError;
}

static void
vayu_cmio_object_show(CMIOHardwarePlugInRef self, CMIOObjectID objectID)
{
	(void)self;
	(void)objectID;
}

static Boolean
vayu_cmio_object_has_property(CMIOHardwarePlugInRef self, CMIOObjectID objectID,
    const CMIOObjectPropertyAddress *address)
{
	vayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)self;
	if (address == NULL) {
		return false;
	}
	if (vayu_cmio_find_by_dev(plug, objectID) >= 0) {
		switch (address->mSelector) {
		case kCMIOObjectPropertyName:
		case kCMIODevicePropertyDeviceUID:
		case kCMIODevicePropertyStreams:
		case kCMIODevicePropertyDeviceIsRunning:
			return true;
		default:
			return false;
		}
	}
	if (vayu_cmio_find_by_stream(plug, objectID) >= 0) {
		return address->mSelector == kCMIOStreamPropertyDirection;
	}
	return false;
}

static OSStatus
vayu_cmio_object_is_settable(CMIOHardwarePlugInRef self, CMIOObjectID objectID,
    const CMIOObjectPropertyAddress *address, Boolean *isSettable)
{
	(void)self;
	(void)objectID;
	(void)address;
	if (isSettable != NULL) {
		*isSettable = false;
	}
	return kCMIOHardwareNoError;
}

static OSStatus
vayu_cmio_object_get_size(CMIOHardwarePlugInRef self, CMIOObjectID objectID,
    const CMIOObjectPropertyAddress *address, UInt32 qualifierDataSize,
    const void *qualifierData, UInt32 *dataSize)
{
	(void)qualifierDataSize;
	(void)qualifierData;
	vayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)self;
	if (address == NULL || dataSize == NULL) {
		return kCMIOHardwareBadPropertySizeError;
	}
	if (vayu_cmio_find_by_dev(plug, objectID) >= 0) {
		switch (address->mSelector) {
		case kCMIOObjectPropertyName:
		case kCMIODevicePropertyDeviceUID:
			*dataSize = (UInt32)sizeof(CFStringRef);
			return kCMIOHardwareNoError;
		case kCMIODevicePropertyStreams:
			*dataSize = (UInt32)sizeof(CMIOStreamID);
			return kCMIOHardwareNoError;
		case kCMIODevicePropertyDeviceIsRunning:
			*dataSize = (UInt32)sizeof(UInt32);
			return kCMIOHardwareNoError;
		default:
			return kCMIOHardwareUnknownPropertyError;
		}
	}
	if (vayu_cmio_find_by_stream(plug, objectID) >= 0 &&
	    address->mSelector == kCMIOStreamPropertyDirection) {
		*dataSize = (UInt32)sizeof(UInt32);
		return kCMIOHardwareNoError;
	}
	return kCMIOHardwareUnknownPropertyError;
}

static OSStatus
vayu_cmio_object_get_data(CMIOHardwarePlugInRef self, CMIOObjectID objectID,
    const CMIOObjectPropertyAddress *address, UInt32 qualifierDataSize,
    const void *qualifierData, UInt32 dataSize, UInt32 *dataUsed, void *data)
{
	(void)qualifierDataSize;
	(void)qualifierData;
	vayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)self;
	if (address == NULL || data == NULL || dataUsed == NULL) {
		return kCMIOHardwareBadPropertySizeError;
	}
	int di = vayu_cmio_find_by_dev(plug, objectID);
	if (di >= 0) {
		const vayu_cmio_sensor_desc_t *desc = &kVayuSensors[plug->sensor_ids[di] - 1u];
		switch (address->mSelector) {
		case kCMIOObjectPropertyName:
			if (dataSize < sizeof(CFStringRef)) return kCMIOHardwareBadPropertySizeError;
			*(CFStringRef *)data = CFStringCreateWithCString(kCFAllocatorDefault, desc->name, kCFStringEncodingUTF8);
			*dataUsed = (UInt32)sizeof(CFStringRef);
			return kCMIOHardwareNoError;
		case kCMIODevicePropertyDeviceUID:
			if (dataSize < sizeof(CFStringRef)) return kCMIOHardwareBadPropertySizeError;
			*(CFStringRef *)data = CFStringCreateWithCString(kCFAllocatorDefault, desc->uid, kCFStringEncodingUTF8);
			*dataUsed = (UInt32)sizeof(CFStringRef);
			return kCMIOHardwareNoError;
		case kCMIODevicePropertyStreams:
			if (dataSize < sizeof(CMIOStreamID)) return kCMIOHardwareBadPropertySizeError;
			*(CMIOStreamID *)data = plug->stream_ids[di];
			*dataUsed = (UInt32)sizeof(CMIOStreamID);
			return kCMIOHardwareNoError;
		case kCMIODevicePropertyDeviceIsRunning:
			if (dataSize < sizeof(UInt32)) return kCMIOHardwareBadPropertySizeError;
			*(UInt32 *)data = plug->streaming[di] ? 1u : 0u;
			*dataUsed = (UInt32)sizeof(UInt32);
			return kCMIOHardwareNoError;
		default:
			return kCMIOHardwareUnknownPropertyError;
		}
	}
	if (vayu_cmio_find_by_stream(plug, objectID) >= 0 &&
	    address->mSelector == kCMIOStreamPropertyDirection) {
		if (dataSize < sizeof(UInt32)) return kCMIOHardwareBadPropertySizeError;
		*(UInt32 *)data = 1u; /* 1 = input / capture source */
		*dataUsed = (UInt32)sizeof(UInt32);
		return kCMIOHardwareNoError;
	}
	return kCMIOHardwareUnknownPropertyError;
}

static OSStatus
vayu_cmio_object_set_data(CMIOHardwarePlugInRef self, CMIOObjectID objectID,
    const CMIOObjectPropertyAddress *address, UInt32 qualifierDataSize,
    const void *qualifierData, UInt32 dataSize, const void *data)
{
	(void)self; (void)objectID; (void)address; (void)qualifierDataSize;
	(void)qualifierData; (void)dataSize; (void)data;
	return kCMIOHardwareIllegalOperationError;
}

static OSStatus
vayu_cmio_device_suspend(CMIOHardwarePlugInRef self, CMIODeviceID device)
{
	(void)self; (void)device;
	return kCMIOHardwareNoError;
}

static OSStatus
vayu_cmio_device_resume(CMIOHardwarePlugInRef self, CMIODeviceID device)
{
	(void)self; (void)device;
	return kCMIOHardwareNoError;
}

static OSStatus
vayu_cmio_device_start_stream(CMIOHardwarePlugInRef self, CMIODeviceID device, CMIOStreamID stream)
{
	(void)device;
	vayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)self;
	int idx = vayu_cmio_find_by_stream(plug, stream);
	if (idx < 0) {
		return kCMIOHardwareBadObjectError;
	}
	if (plug->thr_active[idx]) {
		return kCMIOHardwareNoError;
	}
	plug->streaming[idx] = true;
	if (pthread_create(&plug->reader_thr[idx], NULL, vayu_cmio_stream_thread,
	    &plug->stream_ctx[idx]) != 0) {
		plug->streaming[idx] = false;
		return kCMIOHardwareUnspecifiedError;
	}
	plug->thr_active[idx] = true;
	return kCMIOHardwareNoError;
}

static OSStatus
vayu_cmio_device_stop_stream(CMIOHardwarePlugInRef self, CMIODeviceID device, CMIOStreamID stream)
{
	(void)device;
	vayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)self;
	int idx = vayu_cmio_find_by_stream(plug, stream);
	if (idx < 0) {
		return kCMIOHardwareBadObjectError;
	}
	plug->streaming[idx] = false;
	if (plug->thr_active[idx]) {
		(void)pthread_join(plug->reader_thr[idx], NULL);
		plug->thr_active[idx] = false;
	}
	return kCMIOHardwareNoError;
}

static OSStatus
vayu_cmio_unsupported_cmd(CMIOHardwarePlugInRef self, CMIODeviceID device, void *cmd)
{
	(void)self; (void)device; (void)cmd;
	return kCMIOHardwareIllegalOperationError;
}

static OSStatus
vayu_cmio_stream_copy_queue(CMIOHardwarePlugInRef self, CMIOStreamID stream,
    CMIODeviceStreamQueueAlteredProc alteredProc, void *alteredRefCon, CMSimpleQueueRef *queue)
{
	vayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)self;
	int idx = vayu_cmio_find_by_stream(plug, stream);
	if (idx < 0 || queue == NULL) {
		return kCMIOHardwareBadObjectError;
	}
	plug->altered_proc[idx] = alteredProc;
	plug->altered_refcon[idx] = alteredRefCon;
	if (plug->queue[idx] != NULL) {
		CFRetain(plug->queue[idx]);
	}
	*queue = plug->queue[idx];
	return kCMIOHardwareNoError;
}

static OSStatus vayu_cmio_deck_noop(CMIOHardwarePlugInRef s, CMIOStreamID st)
{ (void)s; (void)st; return kCMIOHardwareIllegalOperationError; }
static OSStatus vayu_cmio_deck_jog(CMIOHardwarePlugInRef s, CMIOStreamID st, SInt32 sp)
{ (void)s; (void)st; (void)sp; return kCMIOHardwareIllegalOperationError; }
static OSStatus vayu_cmio_deck_cue(CMIOHardwarePlugInRef s, CMIOStreamID st, Float64 fn, Boolean p)
{ (void)s; (void)st; (void)fn; (void)p; return kCMIOHardwareIllegalOperationError; }

static CMIOHardwarePlugInInterface gVayuCMIOVTable = {
	._reserved                 = NULL,
	.QueryInterface            = vayu_cmio_query_interface,
	.AddRef                    = vayu_cmio_add_ref,
	.Release                   = vayu_cmio_release,
	.Initialize                = vayu_cmio_initialize,
	.InitializeWithObjectID    = vayu_cmio_init_with_id,
	.Teardown                  = vayu_cmio_teardown,
	.ObjectShow                = vayu_cmio_object_show,
	.ObjectHasProperty         = vayu_cmio_object_has_property,
	.ObjectIsPropertySettable  = vayu_cmio_object_is_settable,
	.ObjectGetPropertyDataSize = vayu_cmio_object_get_size,
	.ObjectGetPropertyData     = vayu_cmio_object_get_data,
	.ObjectSetPropertyData     = vayu_cmio_object_set_data,
	.DeviceSuspend             = vayu_cmio_device_suspend,
	.DeviceResume              = vayu_cmio_device_resume,
	.DeviceStartStream         = vayu_cmio_device_start_stream,
	.DeviceStopStream          = vayu_cmio_device_stop_stream,
	.DeviceProcessAVCCommand   = vayu_cmio_unsupported_cmd,
	.DeviceProcessRS422Command = vayu_cmio_unsupported_cmd,
	.StreamCopyBufferQueue     = vayu_cmio_stream_copy_queue,
	.StreamDeckPlay            = vayu_cmio_deck_noop,
	.StreamDeckStop            = vayu_cmio_deck_noop,
	.StreamDeckJog             = vayu_cmio_deck_jog,
	.StreamDeckCueTo           = vayu_cmio_deck_cue,
};

/* Symbol entry point referenced by Info.plist CFPlugInFactories */
void *HakiosCameraCMIOFactory(CFAllocatorRef allocator, CFUUIDRef typeUUID);
void *
HakiosCameraCMIOFactory(CFAllocatorRef allocator, CFUUIDRef typeUUID)
{
	(void)allocator;
	if (typeUUID == NULL || !CFEqual(typeUUID, kCMIOHardwarePlugInTypeID)) {
		return NULL;
	}
	vayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)calloc(1u, sizeof(*plug));
	if (plug == NULL) {
		return NULL;
	}
	plug->vtable = &gVayuCMIOVTable;
	plug->cam_fd = -1;
	plug->refcount = 1u;
	pthread_mutex_init(&plug->lock, NULL);
	return plug;
}
#endif /* __APPLE__ */
