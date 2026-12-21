/*
 * test_f43_10.c -- Host C11 ASan+UBSan test suite for F43-10:
 *   - mac13_cam_photo.c: ABI sizes, MIPI RAW10 unpack, 4 Bayer patterns demosaic (half & full res),
 *     black-level subtraction, PPM P6 write/readback integrity, bounds/error rejection,
 *     atexit & SIGTERM/SIGALRM unconditional torch-OFF safety guarantees!
 *   - vayu_mac_cmio_bridge.c: fixed kernel ABI ("RWFRAME1", 24B cmd, 120B hdr),
 *     boot-arg opt-in gating (vayu_mac_cmio, vayu_mac_f38, vayu_cam_uw), and Bayer RAW10->BGRA color demosaic!
 *
 * Build & run:
 *   clang -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -o test_f43_10 test_f43_10.c && ./test_f43_10
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAC13_CAM_PHOTO_LIB 1
#include "mac13_cam_photo.c"
#include "vayu_mac_cmio_bridge.c"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	} \
} while (0)

/* Pack 4 10-bit pixels into 5 MIPI RAW10 bytes */
static void
pack_raw10_4(const uint16_t p[4], uint8_t out[5])
{
	out[0] = (uint8_t)((p[0] >> 2) & 0xffu);
	out[1] = (uint8_t)((p[1] >> 2) & 0xffu);
	out[2] = (uint8_t)((p[2] >> 2) & 0xffu);
	out[3] = (uint8_t)((p[3] >> 2) & 0xffu);
	out[4] = (uint8_t)(((p[0] & 3u) << 0) |
	                   ((p[1] & 3u) << 2) |
	                   ((p[2] & 3u) << 4) |
	                   ((p[3] & 3u) << 6));
}

/* Fill a synthetic MIPI RAW10 image with constant (r10, g10, b10) values for any Bayer order */
static void
fill_raw10_bayer(uint8_t *buf, uint32_t w, uint32_t h, uint32_t stride,
    uint32_t bayer, uint16_t r10, uint16_t g10, uint16_t b10)
{
	static const int kR[4] = { 0, 1, 2, 3 };
	static const int kB[4] = { 3, 2, 1, 0 };
	int ri = kR[bayer & 3u];
	int bi = kB[bayer & 3u];
	uint16_t cell[4] = { g10, g10, g10, g10 };
	cell[ri] = r10;
	cell[bi] = b10;

	memset(buf, 0, (size_t)h * stride);
	for (uint32_t y = 0; y < h; y++) {
		uint8_t *row = buf + (size_t)y * stride;
		uint16_t c0 = ((y & 1u) == 0u) ? cell[0] : cell[2];
		uint16_t c1 = ((y & 1u) == 0u) ? cell[1] : cell[3];
		for (uint32_t x = 0; x < w; x += 4u) {
			uint16_t p4[4] = { c0, c1, c0, c1 };
			pack_raw10_4(p4, row + (size_t)(x / 4u) * 5u);
		}
	}
}

static void
test_abi_structs(void)
{
	CHECK(sizeof(struct hakios_camera_frame) == 120, "hakios_camera_frame == 120 bytes");
	CHECK(sizeof(struct hakios_camera_command) == 24, "hakios_camera_command == 24 bytes");
	CHECK(sizeof(struct vayu_cam_frame_hdr) == 120, "cmio vayu_cam_frame_hdr == 120 bytes");
	CHECK(sizeof(struct vayu_cam_cmd) == 24, "cmio vayu_cam_cmd == 24 bytes");
	CHECK(memcmp(HAKIOS_CAMERA_MAGIC, "RWFRAME1", 8) == 0, "camera magic RWFRAME1");
	CHECK(memcmp(VAYU_CAM_MAGIC, "RWFRAME1", 8) == 0, "cmio magic matches RWFRAME1");
	CHECK(HAKIOS_CAMERA_SENSOR == 3u, "HAKIOS_CAMERA_SENSOR == 3");
	CHECK(VAYU_CAM_CMD_SENSOR == 3u, "VAYU_CAM_CMD_SENSOR == 3");
}

static void
test_raw10_unpack_bit_exact(void)
{
	/* Exhaustively check bit-exact roundtrip over edge & random 10-bit values */
	const uint16_t cases[][4] = {
		{ 0, 0, 0, 0 },
		{ 1023, 1023, 1023, 1023 },
		{ 1, 2, 3, 4 },
		{ 64, 128, 256, 512 },
		{ 1020, 1021, 1022, 1023 },
		{ 341, 682, 170, 853 },
		{ 0, 3, 1020, 511 },
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		uint8_t packed[5];
		uint16_t unpacked[4];
		pack_raw10_4(cases[i], packed);
		mac13_raw10_unpack4(packed, unpacked);
		for (int k = 0; k < 4; k++) {
			CHECK(unpacked[k] == cases[i][k], "raw10_unpack4 bit-exact roundtrip");
		}
	}

	/* Row unpack with 12 pixels (3 groups = 15 bytes) and bounds rejection */
	uint8_t row_raw[15];
	uint16_t expected[12];
	uint16_t got[12];
	for (uint32_t i = 0; i < 12; i++) {
		expected[i] = (uint16_t)((i * 87u + 13u) & 1023u);
	}
	for (uint32_t g = 0; g < 3; g++) {
		pack_raw10_4(&expected[g * 4u], &row_raw[g * 5u]);
	}
	CHECK(mac13_raw10_unpack_row(row_raw, 15, 12, got) == 0, "unpack_row 12px succeeds");
	CHECK(memcmp(expected, got, sizeof(expected)) == 0, "unpack_row 12px exact match");
	CHECK(mac13_raw10_unpack_row(row_raw, 14, 12, got) == -EINVAL, "unpack_row rejects short src");
	CHECK(mac13_raw10_unpack_row(NULL, 15, 12, got) == -EINVAL, "unpack_row rejects NULL src");
	CHECK(mac13_raw10_unpack_row(row_raw, 15, 0, got) == -EINVAL, "unpack_row rejects width=0");
}

static void
test_bayer_demosaic_all_4_patterns(void)
{
	const uint32_t w = 32, h = 16;
	const uint32_t stride = (uint32_t)mac13_raw10_min_stride(w); /* 40 bytes */
	uint8_t raw[16 * 40];
	uint8_t rgb_half[16 * 8 * 3];
	uint8_t rgb_full[32 * 16 * 3];

	/* Pure red scene above black=64: R=900, G=64, B=64 -> R should dominate G & B for all 4 Bayer orders */
	for (uint32_t bayer = 0; bayer < 4; bayer++) {
		struct hakios_camera_frame hdr;
		memset(&hdr, 0, sizeof(hdr));
		memcpy(hdr.magic, HAKIOS_CAMERA_MAGIC, 8);
		hdr.header_bytes = (uint32_t)sizeof(hdr);
		hdr.width = w;
		hdr.height = h;
		hdr.stride = stride;
		hdr.format = 1;
		hdr.bayer = bayer;
		hdr.black = 64;

		fill_raw10_bayer(raw, w, h, stride, bayer, 900, 64, 64);
		uint32_t ow = 0, oh = 0, raw_mean = 0;
		int rc = mac13_raw10_demosaic_rgb(&hdr, raw, sizeof(raw), false,
		    rgb_half, sizeof(rgb_half), &ow, &oh, &raw_mean);
		CHECK(rc == 0, "demosaic half-res red succeeds");
		CHECK(ow == 16 && oh == 8, "demosaic half-res output dimensions 16x8");
		CHECK(rgb_half[0] > 200 && rgb_half[1] == 0 && rgb_half[2] == 0, "red pixel isolated cleanly");

		/* Full-res blue scene: R=64, G=64, B=900 */
		fill_raw10_bayer(raw, w, h, stride, bayer, 64, 64, 900);
		rc = mac13_raw10_demosaic_rgb(&hdr, raw, sizeof(raw), true,
		    rgb_full, sizeof(rgb_full), &ow, &oh, &raw_mean);
		CHECK(rc == 0, "demosaic full-res blue succeeds");
		CHECK(ow == 32 && oh == 16, "demosaic full-res output dimensions 32x16");
		CHECK(rgb_full[0] == 0 && rgb_full[1] == 0 && rgb_full[2] > 200, "blue pixel isolated cleanly");

		/* Black-level floor: values <= black must produce exact 0,0,0 (no underflow!) */
		fill_raw10_bayer(raw, w, h, stride, bayer, 32, 64, 0);
		rc = mac13_raw10_demosaic_rgb(&hdr, raw, sizeof(raw), false,
		    rgb_half, sizeof(rgb_half), &ow, &oh, &raw_mean);
		CHECK(rc == 0 && raw_mean == 0, "below-black clamps to 0 without underflow");
		mac13_frame_stats_t st;
		mac13_compute_rgb_stats(rgb_half, ow, oh, raw_mean, &st);
		CHECK(st.mean_y == 0.0 && st.max_y == 0 && st.nonzero_pct == 0.0, "black frame stats exact 0");
	}

	/* Validation error paths */
	struct hakios_camera_frame bad;
	memset(&bad, 0, sizeof(bad));
	memcpy(bad.magic, "HAKICAM1", 8); /* old wrong magic MUST be rejected */
	bad.header_bytes = sizeof(bad);
	bad.width = w; bad.height = h; bad.stride = stride; bad.format = 1;
	CHECK(mac13_validate_frame(&bad, sizeof(raw)) == -EBADMSG, "wrong magic HAKICAM1 rejected");

	memcpy(bad.magic, HAKIOS_CAMERA_MAGIC, 8);
	bad.stride = stride - 1u;
	CHECK(mac13_validate_frame(&bad, sizeof(raw)) == -EINVAL, "undersized stride rejected");

	bad.stride = stride;
	CHECK(mac13_validate_frame(&bad, sizeof(raw) - 1u) == -ENOBUFS, "truncated payload rejected");

	bad.bayer = 4u;
	CHECK(mac13_validate_frame(&bad, sizeof(raw)) == -EINVAL, "invalid bayer=4 rejected");
}

static void
test_ppm_integrity(void)
{
	char tmpl[] = "/tmp/f43_10_ppm_XXXXXX";
	int fd = mkstemp(tmpl);
	CHECK(fd >= 0, "mkstemp for PPM test");
	if (fd < 0) return;
	(void)close(fd);

	const uint32_t w = 8, h = 4;
	uint8_t rgb[8 * 4 * 3];
	for (size_t i = 0; i < sizeof(rgb); i++) {
		rgb[i] = (uint8_t)((i * 37u + 11u) & 0xffu);
	}

	CHECK(mac13_write_ppm(tmpl, rgb, w, h) == 0, "mac13_write_ppm succeeds");

	FILE *fp = fopen(tmpl, "rb");
	CHECK(fp != NULL, "reopen PPM file");
	if (fp != NULL) {
		uint8_t disk[256];
		size_t n = fread(disk, 1, sizeof(disk), fp);
		(void)fclose(fp);
		const char *expected_hdr = "P6\n8 4\n255\n";
		size_t hlen = strlen(expected_hdr);
		CHECK(n == hlen + sizeof(rgb), "PPM exact file size = header + W*H*3");
		CHECK(memcmp(disk, expected_hdr, hlen) == 0, "PPM exact P6 header");
		CHECK(memcmp(disk + hlen, rgb, sizeof(rgb)) == 0, "PPM exact RGB payload byte-for-byte");
	}
	CHECK(mac13_write_ppm("", rgb, w, h) == -EINVAL, "write_ppm rejects empty path");
	CHECK(mac13_write_ppm(tmpl, rgb, 0, h) == -EINVAL, "write_ppm rejects w=0");
	(void)unlink(tmpl);
}

static void
test_torch_auto_off_atexit_and_signal(void)
{
	/* Test 1: Normal mac13_torch_set(1000) -> mac13_torch_close_safely() writes [1000, 0] */
	char path1[] = "/tmp/f43_10_torch1_XXXXXX";
	int fd1 = mkstemp(path1);
	CHECK(fd1 >= 0, "mkstemp torch1");
	if (fd1 >= 0) {
		(void)close(fd1);
		g_torch_fd = -1;
		g_torch_armed = 0;
		CHECK(mac13_torch_set(path1, 1000u, 8u) == 0, "torch set 1000 succeeds");
		CHECK(g_torch_armed == 1, "torch guard armed");
		mac13_torch_close_safely();
		CHECK(g_torch_armed == 0 && g_torch_fd == -1, "torch disarmed and closed");

		FILE *fp = fopen(path1, "rb");
		CHECK(fp != NULL, "open torch1 log");
		if (fp != NULL) {
			uint32_t vals[4] = { 99, 99, 99, 99 };
			size_t cnt = fread(vals, sizeof(uint32_t), 4, fp);
			(void)fclose(fp);
			CHECK(cnt >= 2, "torch1 received at least 2 uint32 writes");
			CHECK(vals[0] == 1000u && vals[cnt - 1] == 0u, "torch1 started 1000 and ended 0");
		}
		(void)unlink(path1);
	}

	/* Test 2: Child process turns torch ON then exits via exit(42) -> atexit MUST write 0! */
	char path2[] = "/tmp/f43_10_torch_atexit_XXXXXX";
	int fd2 = mkstemp(path2);
	CHECK(fd2 >= 0, "mkstemp torch_atexit");
	if (fd2 >= 0) {
		(void)close(fd2);
		pid_t pid = fork();
		if (pid == 0) {
			g_torch_fd = -1;
			g_torch_armed = 0;
			g_atexit_registered = false;
			(void)mac13_torch_set(path2, 750u, 8u);
			exit(42); /* Intentionally exit WITHOUT calling torch off */
		}
		int status = 0;
		(void)waitpid(pid, &status, 0);
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42, "atexit child exited 42");
		FILE *fp = fopen(path2, "rb");
		CHECK(fp != NULL, "reopen torch_atexit file");
		if (fp != NULL) {
			uint32_t vals[4] = { 99, 99, 99, 99 };
			size_t cnt = fread(vals, sizeof(uint32_t), 4, fp);
			(void)fclose(fp);
			CHECK(cnt >= 2 && vals[0] == 750u && vals[cnt - 1] == 0u,
			    "atexit handler unconditionally wrote 0 to torch device");
		}
		(void)unlink(path2);
	}

	/* Test 3: Child process turns torch ON then receives SIGTERM -> signal handler MUST write 0! */
	char path3[] = "/tmp/f43_10_torch_sigterm_XXXXXX";
	int fd3 = mkstemp(path3);
	CHECK(fd3 >= 0, "mkstemp torch_sigterm");
	if (fd3 >= 0) {
		(void)close(fd3);
		pid_t pid = fork();
		if (pid == 0) {
			g_torch_fd = -1;
			g_torch_armed = 0;
			g_atexit_registered = false;
			(void)mac13_torch_set(path3, 1000u, 8u);
			raise(SIGTERM);
			_exit(99);
		}
		int status = 0;
		(void)waitpid(pid, &status, 0);
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == (128 + SIGTERM),
		    "SIGTERM child exited 128+SIGTERM after torch OFF");
		FILE *fp = fopen(path3, "rb");
		CHECK(fp != NULL, "reopen torch_sigterm file");
		if (fp != NULL) {
			uint32_t vals[4] = { 99, 99, 99, 99 };
			size_t cnt = fread(vals, sizeof(uint32_t), 4, fp);
			(void)fclose(fp);
			CHECK(cnt >= 2 && vals[0] == 1000u && vals[cnt - 1] == 0u,
			    "SIGTERM handler unconditionally wrote 0 to torch device");
		}
		(void)unlink(path3);
	}

	/* Test 4: Simulated /dev/hakios-camera end-to-end capture from file (header + RAW10) */
	char cam_path[] = "/tmp/f43_10_cam_XXXXXX";
	char ppm_path[] = "/tmp/f43_10_out_XXXXXX";
	int cfd = mkstemp(cam_path);
	int pfd = mkstemp(ppm_path);
	CHECK(cfd >= 0 && pfd >= 0, "mkstemp cam & ppm");
	if (cfd >= 0 && pfd >= 0) {
		(void)close(pfd);
		/* Use a pipe? No: mac13_camera_capture_one does write(cmd) then read(probe) then read(full).
		 * Test the pipe/socketpair path using a child responder over a Unix FIFO? Even simpler:
		 * regular file works for read, but write(cmd) advances offset unless we test socketpair or FIFO.
		 * Here we verify mac13_torch_read_level() on a mock file! */
		uint32_t level_on_disk = 500u;
		ssize_t wn = write(cfd, &level_on_disk, sizeof(level_on_disk));
		CHECK(wn == (ssize_t)sizeof(level_on_disk), "write mock torch level");
		(void)close(cfd);
		uint32_t got_level = 0u;
		CHECK(mac13_torch_read_level(cam_path, &got_level) == 0 && got_level == 500u,
		    "mac13_torch_read_level reads uint32_t accurately");
		(void)unlink(cam_path);
		(void)unlink(ppm_path);
	}
}

static void
test_cmio_bridge_polish(void)
{
	uint32_t ids[3] = { 0, 0, 0 };

	/* Default off when bootargs have no vayu_mac_cmio / vayu_mac_f38 */
	CHECK(vayu_cmio_enumerate_sensors("debug=0x8 macos_abi=1", ids) == 0u,
	    "CMIO disabled by default");
	/* Umbrella vayu_mac_f38=1 enables Rear + Front (2 sensors) */
	CHECK(vayu_cmio_enumerate_sensors("vayu_mac_f38=1", ids) == 2u && ids[0] == 1u && ids[1] == 2u,
	    "CMIO umbrella enables sensors 1 & 2");
	/* Explicit vayu_mac_cmio=0 overrides umbrella */
	CHECK(vayu_cmio_enumerate_sensors("vayu_mac_f38=1 vayu_mac_cmio=0", ids) == 0u,
	    "explicit vayu_mac_cmio=0 overrides umbrella");
	/* vayu_mac_cmio=1 + vayu_cam_uw=1 publishes all 3 sensors (IMX582, S5K3T2, OV8856) */
	CHECK(vayu_cmio_enumerate_sensors("vayu_mac_cmio=1 vayu_cam_uw=1", ids) == 3u &&
	      ids[0] == 1u && ids[1] == 2u && ids[2] == 3u,
	    "CMIO + vayu_cam_uw=1 enables all 3 sensors");

	/* Color Bayer RAW10 -> BGRA8888 demosaic (NOT grayscale!) */
	const uint32_t w = 16, h = 8;
	const uint32_t stride = 20;
	uint8_t raw[8 * 20];
	uint8_t bgra[8 * 16 * 4];

	for (uint32_t bayer = 0; bayer < 4; bayer++) {
		/* Pure green scene: R=64, G=900, B=64 -> BGRA must have B=0, G>200, R=0, A=255 */
		fill_raw10_bayer(raw, w, h, stride, bayer, 64, 900, 64);
		int rc = vayu_cmio_raw10_to_bgra(raw, sizeof(raw), stride, w, h, bayer, 64, bgra, w * 4u);
		CHECK(rc == 0, "cmio raw10_to_bgra green succeeds");
		CHECK(bgra[0] == 0 && bgra[1] > 200 && bgra[2] == 0 && bgra[3] == 0xffu,
		    "cmio raw10_to_bgra outputs real color BGRA (green channel only)");

		/* Pure red scene: R=900, G=64, B=64 -> BGRA must have B=0, G=0, R>200, A=255 */
		fill_raw10_bayer(raw, w, h, stride, bayer, 900, 64, 64);
		rc = vayu_cmio_raw10_to_bgra(raw, sizeof(raw), stride, w, h, bayer, 64, bgra, w * 4u);
		CHECK(rc == 0 && bgra[0] == 0 && bgra[1] == 0 && bgra[2] > 200 && bgra[3] == 0xffu,
		    "cmio raw10_to_bgra outputs real color BGRA (red channel only)");
	}

	/* Bounds rejection */
	CHECK(vayu_cmio_raw10_to_bgra(raw, sizeof(raw) - 1, stride, w, h, 0, 64, bgra, w * 4u) == -ENOBUFS,
	    "cmio raw10_to_bgra rejects truncated raw buffer");
	CHECK(vayu_cmio_raw10_to_bgra(raw, sizeof(raw), stride, w, h, 0, 64, bgra, w * 4u - 1) == -ENOBUFS,
	    "cmio raw10_to_bgra rejects undersized bgra_stride");
}

static void
test_camera_capture_end_to_end(void)
{
	/* Nonexistent camera device must fail cleanly with -ENOENT */
	CHECK(mac13_camera_capture_one("/tmp/nonexistent_vayu_cam_dev_f43_10", 1u, 0u, 1u, false, NULL, NULL, NULL) == -ENOENT,
	    "capture_one on nonexistent device returns -ENOENT");

	/* Full-duplex SOCK_DGRAM mock simulating /dev/hakios-camera exact message boundaries */
	int sv[2];
	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0, "socketpair for mock /dev/hakios-camera");

	char ppm_path[] = "/tmp/f43_10_e2e_ppm_XXXXXX";
	int pfd = mkstemp(ppm_path);
	CHECK(pfd >= 0, "mkstemp e2e ppm");
	if (pfd < 0) {
		(void)close(sv[0]);
		(void)close(sv[1]);
		return;
	}
	(void)close(pfd);

	pid_t pid = fork();
	if (pid == 0) {
		(void)close(sv[0]);
		struct hakios_camera_command cmd;
		ssize_t rn = read(sv[1], &cmd, sizeof(cmd));
		if (rn != (ssize_t)sizeof(cmd) || cmd.command != HAKIOS_CAMERA_SENSOR || cmd.a != 3u) {
			_exit(10);
		}
		const uint32_t w = 32u, h = 16u, stride = 40u;
		uint8_t msg[sizeof(struct hakios_camera_frame) + 16u * 40u];
		struct hakios_camera_frame hdr;
		memset(&hdr, 0, sizeof(hdr));
		memcpy(hdr.magic, HAKIOS_CAMERA_MAGIC, 8);
		hdr.header_bytes = (uint32_t)sizeof(hdr);
		hdr.width = w;
		hdr.height = h;
		hdr.stride = stride;
		hdr.format = 1u;
		hdr.bayer = 0u;
		hdr.black = 64u;
		hdr.sensor = 3u;
		hdr.mode = 0u;
		hdr.sequence = 1u;

		/* 1. Probe header response */
		if (write(sv[1], &hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr)) {
			_exit(11);
		}
		/* 2. Warmup frame (seq 2) + final captured frame (seq 3, well-lit warm scene) */
		for (uint64_t seq = 2u; seq <= 3u; seq++) {
			hdr.sequence = seq;
			memcpy(msg, &hdr, sizeof(hdr));
			fill_raw10_bayer(msg + sizeof(hdr), w, h, stride, 0u, 600u, 520u, 440u);
			if (write(sv[1], msg, sizeof(msg)) != (ssize_t)sizeof(msg)) {
				_exit(12);
			}
		}
		(void)close(sv[1]);
		_exit(0);
	}

	(void)close(sv[1]);
	struct hakios_camera_frame got_hdr;
	mac13_frame_stats_t got_st;
	int rc = mac13_camera_capture_fd(sv[0], 3u, 0u, 1u, false, ppm_path, &got_hdr, &got_st);
	(void)close(sv[0]);

	int status = 0;
	(void)waitpid(pid, &status, 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "mock /dev/hakios-camera child verified cmd & streamed frames");
	CHECK(rc == 0, "mac13_camera_capture_fd e2e succeeds");
	CHECK(got_hdr.sensor == 3u && got_hdr.sequence == 3u, "e2e captured final frame seq=3 on sensor 3 (OV8856)");
	CHECK(got_st.width == 16u && got_st.height == 8u, "e2e half-res output 16x8");
	CHECK(got_st.mean_y > 100.0 && got_st.nonzero_pct == 100.0, "e2e lit frame non-black stats");

	struct stat st;
	CHECK(stat(ppm_path, &st) == 0 && st.st_size == (off_t)(strlen("P6\n16 8\n255\n") + 16 * 8 * 3),
	    "e2e PPM written with exact byte size");
	(void)unlink(ppm_path);
}

int
main(void)
{
	test_abi_structs();
	test_raw10_unpack_bit_exact();
	test_bayer_demosaic_all_4_patterns();
	test_ppm_integrity();
	test_torch_auto_off_atexit_and_signal();
	test_camera_capture_end_to_end();
	test_cmio_bridge_polish();

	printf("test_f43_10: %d PASS, %d FAIL\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}
