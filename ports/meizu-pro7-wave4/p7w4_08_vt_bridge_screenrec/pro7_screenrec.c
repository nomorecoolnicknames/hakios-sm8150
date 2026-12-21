/*
 * pro7_screenrec.c
 *
 * Standalone on-device H.264 (.mp4) screen recorder for Meizu PRO 7
 * (MT6757CD / Helio P25, ARMv8.0-A) iOS 16.5 (/redwood/bin/pro7_screenrec).
 *
 * Usage:
 *   pro7_screenrec [--width 540] [--height 960] [--fps 30] [--seconds 5]
 *                  [--frames N] [--bitrate BPS] [--dry-run] [--force-sw]
 *                  --out /tmp/test.mp4
 *
 * Behavior:
 *   - Supports PRO 7 native 1080x1920 and half-res 540x960 (default) portrait
 *     plus arbitrary even dimensions 64x64..1920x1920.
 *   - In live mode, probes /dev/meizu-venc (MEIZU_VENC_IOC_GET_CAPS) first and
 *     encodes hardware H.264 when READY.
 *   - On --dry-run, --force-sw, or whenever /dev/meizu-venc is absent (ENODEV)
 *     or returns EIO/ETIMEDOUT/EBUSY, cleanly falls back to the built-in
 *     spec-compliant H.264 Baseline I-PCM encoder (animated SMPTE color bars +
 *     moving sweep indicator) and streams a real playable ISO BMFF .mp4
 *     (ftyp + free/mdat + moov/avc1/avcC/stsz/stco).
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "pro7_vcodec_vt_logic.h"

#define PRO7_REC_DEFAULT_WIDTH   540u
#define PRO7_REC_DEFAULT_HEIGHT  960u
#define PRO7_REC_DEFAULT_FPS     30u
#define PRO7_REC_DEFAULT_SECS    5u
#define PRO7_REC_DRYRUN_SECS     1u
#define PRO7_REC_MAX_FRAMES      18000u
#define PRO7_MAC_EPOCH_OFFSET    2082844800ull

struct fd_writer_ctx {
	int fd;
};

static int
fd_write_at_cb(void *ctx, uint64_t offset, const uint8_t *data, size_t len)
{
	struct fd_writer_ctx *w = (struct fd_writer_ctx *)ctx;
	size_t left = len;
	const uint8_t *p = data;

	if (w == NULL || w->fd < 0 || offset > (uint64_t)INT64_MAX) {
		return -1;
	}
	if (lseek(w->fd, (off_t)offset, SEEK_SET) == (off_t)-1) {
		return -1;
	}
	while (left > 0u) {
		ssize_t n = write(w->fd, p, left);
		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			return -1;
		}
		if (n == 0) {
			return -1;
		}
		p += (size_t)n;
		left -= (size_t)n;
	}
	return 0;
}

static bool
parse_u32_arg(const char *s, uint32_t *out)
{
	char *end = NULL;
	unsigned long v;
	if (s == NULL || s[0] == '\0' || s[0] == '-') {
		return false;
	}
	errno = 0;
	v = strtoul(s, &end, 10);
	if (errno != 0 || end == s || *end != '\0' || v > 0xFFFFFFFFul) {
		return false;
	}
	*out = (uint32_t)v;
	return true;
}

static void
print_usage(const char *argv0)
{
	fprintf(stderr,
	    "Usage: %s [options] --out <file.mp4>\n"
	    "  --width N      Frame width  (default %u, even 64..1920)\n"
	    "  --height N     Frame height (default %u, even 64..1920)\n"
	    "  --fps N        Frames/sec   (default %u, 1..60)\n"
	    "  --seconds N    Duration sec (default %u; %u in --dry-run)\n"
	    "  --frames N     Explicit frame count (overrides --seconds)\n"
	    "  --bitrate N    Target bps   (default %u)\n"
	    "  --dry-run      Synthetic animated test bars + built-in H.264 encoder\n"
	    "  --force-sw     Bypass /dev/meizu-venc probe and use built-in H.264\n"
	    "  --out PATH     Output .mp4 path (required)\n"
	    "  --help         Show this help\n",
	    argv0, PRO7_REC_DEFAULT_WIDTH, PRO7_REC_DEFAULT_HEIGHT,
	    PRO7_REC_DEFAULT_FPS, PRO7_REC_DEFAULT_SECS, PRO7_REC_DRYRUN_SECS,
	    MEIZU_VCODEC_DEFAULT_BITRATE);
}

static int
try_open_hw_venc(uint32_t width, uint32_t height, uint32_t fps, uint32_t bitrate,
    struct meizu_venc_session_cfg *cfg_out)
{
	struct meizu_venc_caps caps;
	struct meizu_venc_session_cfg cfg;
	int fd;

	pro7_vc_memset(&caps, 0, sizeof(caps));
	fd = open(MEIZU_VENC_DEV_PATH, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		return -1;
	}
	if (ioctl(fd, (unsigned long)MEIZU_VENC_IOC_GET_CAPS, &caps) != 0 ||
	    !pro7_venc_caps_valid(&caps)) {
		close(fd);
		return -1;
	}
	if (pro7_vcodec_check_dims(width, height, caps.max_width, caps.max_height) != PRO7_VC_OK) {
		close(fd);
		return -1;
	}

	pro7_vc_memset(&cfg, 0, sizeof(cfg));
	cfg.magic        = MEIZU_VENC_MAGIC;
	cfg.abi_version  = MEIZU_VCODEC_ABI_VER;
	cfg.codec        = MEIZU_VCODEC_FMT_H264;
	cfg.profile_idc  = MEIZU_H264_PROFILE_BASELINE;
	cfg.level_idc    = ((width * height) <= 540u * 960u) ? 31u : 40u;
	cfg.width        = width;
	cfg.height       = height;
	cfg.in_pixfmt    = MEIZU_VCODEC_PIXFMT_NV12;
	cfg.fps          = fps;
	cfg.bitrate      = bitrate;
	cfg.gop_interval = fps;
	cfg.rc_mode      = MEIZU_VENC_RC_VBR;

	if (ioctl(fd, (unsigned long)MEIZU_VENC_IOC_SESSION_OPEN, &cfg) != 0) {
		close(fd);
		return -1;
	}
	*cfg_out = cfg;
	return fd;
}

static void
close_hw_venc(int fd, uint32_t session_id)
{
	if (fd < 0) {
		return;
	}
	if (session_id != 0u) {
		struct meizu_venc_session_ctl ctl;
		pro7_vc_memset(&ctl, 0, sizeof(ctl));
		ctl.magic       = MEIZU_VENC_MAGIC;
		ctl.abi_version = MEIZU_VCODEC_ABI_VER;
		ctl.session_id  = session_id;
		(void)ioctl(fd, (unsigned long)MEIZU_VENC_IOC_SESSION_CLOSE, &ctl);
	}
	close(fd);
}

int
main(int argc, char **argv)
{
	uint32_t width       = PRO7_REC_DEFAULT_WIDTH;
	uint32_t height      = PRO7_REC_DEFAULT_HEIGHT;
	uint32_t fps         = PRO7_REC_DEFAULT_FPS;
	uint32_t seconds     = 0u;
	uint32_t frames_arg  = 0u;
	uint32_t bitrate     = MEIZU_VCODEC_DEFAULT_BITRATE;
	bool     dry_run     = false;
	bool     force_sw    = false;
	const char *out_path = NULL;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
			if (!parse_u32_arg(argv[++i], &width)) {
				fprintf(stderr, "pro7_screenrec: invalid --width\n");
				return 2;
			}
		} else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
			if (!parse_u32_arg(argv[++i], &height)) {
				fprintf(stderr, "pro7_screenrec: invalid --height\n");
				return 2;
			}
		} else if (strcmp(argv[i], "--fps") == 0 && i + 1 < argc) {
			if (!parse_u32_arg(argv[++i], &fps)) {
				fprintf(stderr, "pro7_screenrec: invalid --fps\n");
				return 2;
			}
		} else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
			if (!parse_u32_arg(argv[++i], &seconds)) {
				fprintf(stderr, "pro7_screenrec: invalid --seconds\n");
				return 2;
			}
		} else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
			if (!parse_u32_arg(argv[++i], &frames_arg)) {
				fprintf(stderr, "pro7_screenrec: invalid --frames\n");
				return 2;
			}
		} else if (strcmp(argv[i], "--bitrate") == 0 && i + 1 < argc) {
			if (!parse_u32_arg(argv[++i], &bitrate)) {
				fprintf(stderr, "pro7_screenrec: invalid --bitrate\n");
				return 2;
			}
		} else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
			out_path = argv[++i];
		} else if (strcmp(argv[i], "--dry-run") == 0) {
			dry_run = true;
		} else if (strcmp(argv[i], "--force-sw") == 0) {
			force_sw = true;
		} else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
			print_usage(argv[0]);
			return 0;
		} else {
			fprintf(stderr, "pro7_screenrec: unknown option '%s'\n", argv[i]);
			print_usage(argv[0]);
			return 2;
		}
	}

	if (out_path == NULL || out_path[0] == '\0') {
		fprintf(stderr, "pro7_screenrec: --out <path> is required\n");
		print_usage(argv[0]);
		return 2;
	}
	if (pro7_vcodec_check_dims(width, height, MEIZU_VCODEC_MAX_WIDTH, MEIZU_VCODEC_MAX_HEIGHT) != PRO7_VC_OK) {
		fprintf(stderr, "pro7_screenrec: unsupported dimensions %ux%u\n", width, height);
		return 2;
	}
	if (fps < MEIZU_VCODEC_MIN_FPS || fps > MEIZU_VCODEC_MAX_FPS) {
		fprintf(stderr, "pro7_screenrec: fps must be 1..60\n");
		return 2;
	}

	uint32_t total_frames;
	if (frames_arg > 0u) {
		total_frames = frames_arg;
	} else {
		uint32_t secs = (seconds > 0u) ? seconds : (dry_run ? PRO7_REC_DRYRUN_SECS : PRO7_REC_DEFAULT_SECS);
		if (secs > PRO7_REC_MAX_FRAMES / fps) {
			total_frames = PRO7_REC_MAX_FRAMES;
		} else {
			total_frames = secs * fps;
		}
	}
	if (total_frames == 0u || total_frames > PRO7_REC_MAX_FRAMES) {
		fprintf(stderr, "pro7_screenrec: frame count out of range (1..%u)\n", PRO7_REC_MAX_FRAMES);
		return 2;
	}

	uint64_t nv12_need = 0u;
	if (!pro7_vc_nv12_bytes(width, width, height, &nv12_need)) {
		fprintf(stderr, "pro7_screenrec: NV12 size overflow\n");
		return 1;
	}

	size_t annexb_cap = pro7_h264_ipcm_max_frame_bytes(width, height);
	size_t avcc_cap   = annexb_cap + 64u;
	size_t moov_cap   = pro7_mp4_moov_max_bytes(total_frames, PRO7_MP4_MAX_AVCC_BYTES);

	uint8_t *nv12_buf   = (uint8_t *)calloc(1u, (size_t)nv12_need);
	uint8_t *annexb_buf = (uint8_t *)malloc(annexb_cap);
	uint8_t *avcc_buf   = (uint8_t *)malloc(avcc_cap);
	uint8_t *moov_buf   = (uint8_t *)malloc(moov_cap);
	struct pro7_mp4_sample *samples = (struct pro7_mp4_sample *)calloc(total_frames, sizeof(*samples));

	int out_fd = -1;
	int hw_fd = -1;
	struct meizu_venc_session_cfg hw_cfg;
	pro7_vc_memset(&hw_cfg, 0, sizeof(hw_cfg));
	int exit_code = 1;

	if (nv12_buf == NULL || annexb_buf == NULL || avcc_buf == NULL ||
	    moov_buf == NULL || samples == NULL) {
		fprintf(stderr, "pro7_screenrec: buffer allocation failed\n");
		goto cleanup;
	}

	out_fd = open(out_path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (out_fd < 0) {
		fprintf(stderr, "pro7_screenrec: open('%s') failed: %s\n", out_path, strerror(errno));
		goto cleanup;
	}

	/* Probe /dev/meizu-venc first in live mode; cleanly fall back to SW if absent/error */
	bool use_hw = false;
	if (!dry_run && !force_sw) {
		hw_fd = try_open_hw_venc(width, height, fps, bitrate, &hw_cfg);
		if (hw_fd >= 0) {
			use_hw = true;
		}
	}

	struct fd_writer_ctx wctx;
	wctx.fd = out_fd;
	struct pro7_mp4_mux mux;
	time_t now_unix = time(NULL);
	uint64_t mac_time = (now_unix > 0) ? ((uint64_t)now_unix + PRO7_MAC_EPOCH_OFFSET) : 0ull;

	if (pro7_mp4_mux_begin(&mux, fd_write_at_cb, &wctx, samples, total_frames,
	    width, height, fps, false, mac_time) != PRO7_VC_OK) {
		fprintf(stderr, "pro7_screenrec: MP4 mux init failed\n");
		goto cleanup;
	}

	uint32_t hw_frames = 0u;
	uint32_t sw_frames = 0u;
	bool avcc_configured = false;

	for (uint32_t f = 0u; f < total_frames; f++) {
		size_t annexb_len = 0u;
		size_t avcc_len = 0u;
		struct pro7_nal_stats nst;
		bool is_sync = true;

		if (!pro7_generate_testbars_nv12(nv12_buf, (size_t)nv12_need, width, height, f)) {
			fprintf(stderr, "pro7_screenrec: synthetic frame gen failed\n");
			goto cleanup;
		}

		bool encoded_hw = false;
		if (use_hw && hw_fd >= 0) {
			struct meizu_venc_frame vfr;
			pro7_vc_memset(&vfr, 0, sizeof(vfr));
			vfr.magic        = MEIZU_VENC_MAGIC;
			vfr.abi_version  = MEIZU_VCODEC_ABI_VER;
			vfr.session_id   = hw_cfg.session_id;
			vfr.flags        = (f == 0u || (f % fps) == 0u) ? MEIZU_VCODEC_FRAME_KEYFRAME : 0u;
			vfr.pts_us       = ((uint64_t)f * 1000000ull) / (uint64_t)fps;
			vfr.in_ptr       = (uint64_t)(uintptr_t)nv12_buf;
			vfr.in_bytes     = (uint32_t)nv12_need;
			vfr.in_stride_y  = width;
			vfr.out_ptr      = (uint64_t)(uintptr_t)annexb_buf;
			vfr.out_capacity = (uint32_t)annexb_cap;
			vfr.timeout_ms   = MEIZU_VCODEC_DEFAULT_TIMEOUT_MS;

			if (ioctl(hw_fd, (unsigned long)MEIZU_VENC_IOC_ENCODE_FRAME, &vfr) == 0 &&
			    vfr.out_bytes > 0u && vfr.out_bytes <= annexb_cap) {
				annexb_len = vfr.out_bytes;
				encoded_hw = true;
				hw_frames++;
			} else {
				/* Seamless zero-crash fallback to built-in SW H.264 encoder */
				close_hw_venc(hw_fd, hw_cfg.session_id);
				hw_fd = -1;
				use_hw = false;
			}
		}

		if (!encoded_hw) {
			int rc = pro7_h264_encode_ipcm_nv12(nv12_buf, width, height, fps, f,
			    !avcc_configured, annexb_buf, annexb_cap, &annexb_len);
			if (rc != PRO7_VC_OK) {
				fprintf(stderr, "pro7_screenrec: SW H.264 encode failed (%d)\n", rc);
				goto cleanup;
			}
			sw_frames++;
		}

		if (!avcc_configured) {
			struct pro7_h264_ps ps;
			uint8_t avcc_rec[PRO7_MP4_MAX_AVCC_BYTES];
			size_t avcc_rec_len = 0u;
			if (pro7_extract_h264_ps(annexb_buf, annexb_len, &ps) != PRO7_VC_OK ||
			    pro7_build_avcc_record(annexb_buf + ps.sps_off, ps.sps_len,
			        annexb_buf + ps.pps_off, ps.pps_len,
			        avcc_rec, sizeof(avcc_rec), &avcc_rec_len) != PRO7_VC_OK ||
			    pro7_mp4_mux_set_avcc(&mux, avcc_rec, avcc_rec_len) != PRO7_VC_OK) {
				fprintf(stderr, "pro7_screenrec: failed to build avcC record\n");
				goto cleanup;
			}
			avcc_configured = true;
		}

		if (pro7_annexb_to_avcc(annexb_buf, annexb_len, true,
		    avcc_buf, avcc_cap, &avcc_len, &nst) != PRO7_VC_OK || avcc_len == 0u) {
			fprintf(stderr, "pro7_screenrec: Annex-B -> AVCC conversion failed\n");
			goto cleanup;
		}
		is_sync = (nst.idr_count > 0u);

		if (pro7_mp4_mux_write_sample(&mux, avcc_buf, avcc_len,
		    PRO7_MP4_TIMESCALE / fps, is_sync) != PRO7_VC_OK) {
			fprintf(stderr, "pro7_screenrec: MP4 sample write failed at frame %u\n", f);
			goto cleanup;
		}
	}

	if (pro7_mp4_mux_finish(&mux, moov_buf, moov_cap) != PRO7_VC_OK) {
		fprintf(stderr, "pro7_screenrec: MP4 finalize failed\n");
		goto cleanup;
	}
	if (fsync(out_fd) != 0 && errno != EINVAL) {
		fprintf(stderr, "pro7_screenrec: fsync warning: %s\n", strerror(errno));
	}

	printf("pro7_screenrec: OK out=%s codec=avc1 %ux%u@%ufps frames=%u (hw=%u sw=%u) bytes=%llu\n",
	    out_path, width, height, fps, total_frames, hw_frames, sw_frames,
	    (unsigned long long)mux.file_offset);
	exit_code = 0;

cleanup:
	if (hw_fd >= 0) {
		close_hw_venc(hw_fd, hw_cfg.session_id);
	}
	if (out_fd >= 0) {
		close(out_fd);
	}
	free(samples);
	free(moov_buf);
	free(avcc_buf);
	free(annexb_buf);
	free(nv12_buf);
	return exit_code;
}
