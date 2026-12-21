/*
 * mtk_at_ctshim_adapter.c — Native iOS 16.5 ARMv8.0-A userland daemon
 * (/redwood/bin/mtk_at_ctshim_adapter) bridging Meizu PRO 7's /dev/mtk-at
 * <-> ctshimd (152B vayu_cell_record) & apphangd (/dev/meizu-voice)
 * + pdp_ip0 interface/DNS setup.
 *
 * Includes --dry-run self-test mode using strictly synthetic 001-01 test
 * network placeholders (ZERO real phone numbers, IMEIs, ICCIDs, or IMSIs).
 *
 * Build (iOS 16.5 ARMv8.0-A safe):
 *   xnu-clang -arch arm64 -isysroot iPhoneOS16.5.sdk -mcpu=apple-a7 \
 *             -mno-outline-atomics -O2 -Wl,-adhoc_codesign \
 *             -o mtk_at_ctshim_adapter mtk_at_ctshim_adapter.c
 */

#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1
#else
#define _DEFAULT_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <notify.h>
#endif

#include "mtk_pro7_modem_ios_bridge_logic.h"

#define DEFAULT_AT_DEV      "/dev/mtk-at"
#define DEFAULT_VOICE_DEV   "/dev/meizu-voice"
#define DEFAULT_CELL_STATE  "/var/run/meizu-cell.rec"
#define DEFAULT_DNS_CONF    "/var/run/meizu-pdp-dns.conf"
#define DEFAULT_PDP_IFACE   "pdp_ip0"
#define DEFAULT_APN         "internet"

static volatile sig_atomic_t g_stop = 0;

static void
handle_signal(int sig)
{
	(void)sig;
	g_stop = 1;
}

static uint64_t
now_monotonic_ms(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
		return 0u;
	}
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* Atomically write the 152-byte vayu_cell_record snapshot for ctshimd */
static bool
publish_cell_record(const char *path, const mtk_modem_fsm_t *fsm, uint64_t ts_ms)
{
	if (!path || !fsm) {
		return false;
	}
	mtk_vayu_cell_record_t rec;
	mtk_modem_export_cell_record(fsm, ts_ms, &rec);

	char tmp[256];
	int n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	if (n <= 0 || (size_t)n >= sizeof(tmp)) {
		return false;
	}
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		return false;
	}
	ssize_t wr = write(fd, &rec, sizeof(rec));
	int close_rc = close(fd);
	if (wr != (ssize_t)sizeof(rec) || close_rc != 0) {
		(void)unlink(tmp);
		return false;
	}
	if (rename(tmp, path) != 0) {
		(void)unlink(tmp);
		return false;
	}
#ifdef __APPLE__
	(void)notify_post("com.apple.system.config.network_change");
#endif
	return true;
}

/* Write DNS resolver file for pdp_ip0 (RFC 5737 / operator DNS) */
static bool
publish_dns_conf(const char *path, const mtk_pdp_state_t *pdp)
{
	if (!path || !pdp || !pdp->active) {
		return false;
	}
	char buf[256];
	int len = 0;
	if (pdp->dns1_str[0] != '\0') {
		len += snprintf(buf + len, sizeof(buf) - (size_t)len,
		                "nameserver %s\n", pdp->dns1_str);
	}
	if (pdp->dns2_str[0] != '\0' && (size_t)len < sizeof(buf)) {
		len += snprintf(buf + len, sizeof(buf) - (size_t)len,
		                "nameserver %s\n", pdp->dns2_str);
	}
	if (len <= 0) {
		return false;
	}
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		return false;
	}
	ssize_t wr = write(fd, buf, (size_t)len);
	int rc = close(fd);
	return wr == (ssize_t)len && rc == 0;
}

/* Configure pdp_ip0 IPv4 address, netmask, MTU 1410, and IFF_UP via BSD socket ioctls */
static bool
configure_pdp_interface(const char *ifname, const mtk_pdp_state_t *pdp, bool dry_run)
{
	if (!ifname || !pdp || !pdp->active || !pdp->has_ipv4) {
		return false;
	}
	if (dry_run) {
		printf("[dry-run] ifconfig %s %s netmask 255.255.255.0 mtu %u up (gw=%s dns1=%s dns2=%s)\n",
		       ifname, pdp->ipv4_str, MTK_PRO7_PDP_DEFAULT_MTU,
		       pdp->gw_str[0] ? pdp->gw_str : "none",
		       pdp->dns1_str[0] ? pdp->dns1_str : "none",
		       pdp->dns2_str[0] ? pdp->dns2_str : "none");
		return true;
	}

	int sock = socket(AF_INET, SOCK_DGRAM, 0);
	if (sock < 0) {
		return false;
	}

	struct ifreq ifr;
	memset(&ifr, 0, sizeof(ifr));
	strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1u);

	struct sockaddr_in sin;
	memset(&sin, 0, sizeof(sin));
	sin.sin_family      = AF_INET;
	sin.sin_addr.s_addr = htonl(pdp->ipv4_addr);
#ifdef __APPLE__
	sin.sin_len = sizeof(sin);
#endif
	memcpy(&ifr.ifr_addr, &sin, sizeof(sin));
	bool ok = (ioctl(sock, SIOCSIFADDR, &ifr) == 0);

	if (ok && pdp->ipv4_mask != 0u) {
		memset(&ifr, 0, sizeof(ifr));
		strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1u);
		sin.sin_addr.s_addr = htonl(pdp->ipv4_mask);
		memcpy(&ifr.ifr_addr, &sin, sizeof(sin));
		(void)ioctl(sock, SIOCSIFNETMASK, &ifr);
	}

	memset(&ifr, 0, sizeof(ifr));
	strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1u);
	ifr.ifr_mtu = (int)MTK_PRO7_PDP_DEFAULT_MTU;
	(void)ioctl(sock, SIOCSIFMTU, &ifr);

	memset(&ifr, 0, sizeof(ifr));
	strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1u);
	if (ioctl(sock, SIOCGIFFLAGS, &ifr) == 0) {
		ifr.ifr_flags |= IFF_UP;
		(void)ioctl(sock, SIOCSIFFLAGS, &ifr);
	}

	close(sock);
	return ok;
}

static bool
send_at_cmd(int at_fd, const char *cmd, size_t len)
{
	if (at_fd < 0 || !cmd || len == 0u) {
		return false;
	}
	ssize_t n = write(at_fd, cmd, len);
	return n == (ssize_t)len;
}

/* =========================================================================
 * Self-Contained --dry-run Mode (Strictly Synthetic 001-01 Test Network)
 * ========================================================================= */

static int
dry_run_assert(bool cond, const char *msg, int *pass_cnt, int *fail_cnt)
{
	if (cond) {
		(*pass_cnt)++;
		return 0;
	}
	(*fail_cnt)++;
	fprintf(stderr, "[dry-run FAIL] %s\n", msg);
	return 1;
}

static int
run_dry_run_self_test(void)
{
	int passed = 0;
	int failed = 0;

	mtk_uart2_stream_t uart;
	mtk_modem_fsm_t    fsm;
	mtk_ccmni_bridge_t ccmni;
	mtk_uart2_stream_init(&uart);
	mtk_modem_fsm_init(&fsm);
	mtk_ccmni_bridge_init(&ccmni, MTK_PRO7_PDP_DEFAULT_MTU, MTK_PRO7_CCMNI_RING_CAP);

	printf("=== mtk_at_ctshim_adapter --dry-run (synthetic 001-01 test PLMN) ===\n");

	/* 1. Build initialization & query AT commands */
	char cmd[128];
	size_t clen = mtk_at_build_ecpi_enable(cmd, sizeof(cmd));
	dry_run_assert(clen > 0u && mtk_uart2_write_at(&uart, cmd, clen), "queue AT+ECPI", &passed, &failed);
	clen = mtk_at_build_cpin_query(cmd, sizeof(cmd));
	dry_run_assert(clen > 0u && mtk_uart2_write_at(&uart, cmd, clen), "queue AT+CPIN?", &passed, &failed);
	clen = mtk_at_build_cereg_query(cmd, sizeof(cmd));
	dry_run_assert(clen > 0u && mtk_uart2_write_at(&uart, cmd, clen), "queue AT+CEREG?", &passed, &failed);
	clen = mtk_at_build_cops_query(cmd, sizeof(cmd));
	dry_run_assert(clen > 0u && mtk_uart2_write_at(&uart, cmd, clen), "queue AT+COPS?", &passed, &failed);
	clen = mtk_at_build_csq_query(cmd, sizeof(cmd));
	dry_run_assert(clen > 0u && mtk_uart2_write_at(&uart, cmd, clen), "queue AT+CSQ", &passed, &failed);
	clen = mtk_at_build_cgdcont(cmd, sizeof(cmd), 1u, "IP", "test.apn");
	dry_run_assert(clen > 0u && mtk_uart2_write_at(&uart, cmd, clen), "queue AT+CGDCONT", &passed, &failed);
	clen = mtk_at_build_cgact(cmd, sizeof(cmd), true, 1u);
	dry_run_assert(clen > 0u && mtk_uart2_write_at(&uart, cmd, clen), "queue AT+CGACT=1,1", &passed, &failed);
	clen = mtk_at_build_cgpaddr(cmd, sizeof(cmd), 1u);
	dry_run_assert(clen > 0u && mtk_uart2_write_at(&uart, cmd, clen), "queue AT+CGPADDR=1", &passed, &failed);

	/* 2. Feed simulated MediaTek modem responses (001-01 TestPLMN, synthetic RFC IPs) */
	static const char sim_stream[] =
		"\r\n+ESIMS: 1,0\r\n"
		"\r\n+CPIN: READY\r\nOK\r\n"
		"\r\n+CEREG: 2,1,\"0001\",\"00001A2B\",7\r\nOK\r\n"
		"\r\n+COPS: 0,2,\"00101\",7\r\nOK\r\n"
		"\r\n+COPS: 0,0,\"TestPLMN\",7\r\nOK\r\n"
		"\r\n+CSQ: 22,0\r\nOK\r\n"
		"\r\n+CGPADDR: 1,\"10.0.0.2\"\r\nOK\r\n"
		"\r\n+CGCONTRDP: 1,5,\"test.apn\",\"10.0.0.2.255.255.255.0\",\"10.0.0.1\",\"198.51.100.53\",\"198.51.100.54\"\r\nOK\r\n";

	(void)mtk_uart2_feed_rx_bytes(&uart, (const uint8_t *)sim_stream, sizeof(sim_stream) - 1u);
	mtk_at_line_t line;
	while (mtk_uart2_read_line(&uart, &line)) {
		(void)mtk_modem_parse_at_line(&fsm, line.text, line.len);
	}

	dry_run_assert(fsm.sim_state == MTK_SIM_READY, "SIM READY", &passed, &failed);
	dry_run_assert(fsm.reg_state == MTK_REG_REGISTERED, "LTE REGISTERED", &passed, &failed);
	dry_run_assert(fsm.radio == MTK_RADIO_LTE, "radio == LTE (8)", &passed, &failed);
	dry_run_assert(fsm.mcc == 1u && fsm.mnc == 1u, "synthetic PLMN 001-01", &passed, &failed);
	dry_run_assert(strcmp(fsm.operator_name, "TestPLMN") == 0, "operator TestPLMN", &passed, &failed);
	dry_run_assert(fsm.signal_dbm == -69 && fsm.signal_bars == 5u, "CSQ 22 -> -69 dBm / 5 bars", &passed, &failed);
	dry_run_assert(fsm.pdp.active && strcmp(fsm.pdp.ipv4_str, "10.0.0.2") == 0, "PDP IPv4 10.0.0.2", &passed, &failed);
	dry_run_assert(strcmp(fsm.pdp.dns1_str, "198.51.100.53") == 0, "PDP DNS1 198.51.100.53", &passed, &failed);
	dry_run_assert(configure_pdp_interface(DEFAULT_PDP_IFACE, &fsm.pdp, true), "dry-run ifconfig pdp_ip0", &passed, &failed);

	/* 3. Verify 152-byte ctshimd record export */
	mtk_vayu_cell_record_t crec;
	mtk_modem_export_cell_record(&fsm, now_monotonic_ms(), &crec);
	dry_run_assert(crec.magic == MTK_VAYU_CELL_MAGIC && crec.size == 152u, "ctshimd 152B record header", &passed, &failed);
	dry_run_assert(crec.sim_state == MTK_SIM_READY && crec.reg_state == MTK_REG_REGISTERED, "ctshimd record state", &passed, &failed);

	/* 4. Voice call + apphangd text command + +ECPI lifecycle + MTK_AFE PCM2 handoff */
	mtk_voice_cmd_t vcmd;
	dry_run_assert(mtk_voice_parse_text_cmd("dial 5550100\n", 13u, &vcmd), "parse apphangd dial 5550100", &passed, &failed);
	dry_run_assert(strcmp(vcmd.at_cmd, "ATD5550100;\r") == 0, "ATD5550100; generated", &passed, &failed);

	static const char ecpi_dial[] = "\r\n+ECPI: 1,130,0,0,0,0,\"5550100\",129\r\n";
	static const char ecpi_alert[] = "\r\n+ECPI: 1,2,1,0,0,0,\"5550100\",129\r\n";
	static const char ecpi_act[] = "\r\n+ECPI: 1,6,0,1,0,0,\"5550100\",129\r\n";
	static const char ecpi_disc[] = "\r\n+ECPI: 1,133,0,0,0,0,\"5550100\",129\r\n";

	(void)mtk_uart2_feed_rx_bytes(&uart, (const uint8_t *)ecpi_dial, sizeof(ecpi_dial) - 1u);
	while (mtk_uart2_read_line(&uart, &line)) (void)mtk_modem_parse_at_line(&fsm, line.text, line.len);
	dry_run_assert(fsm.call_count == 1u && fsm.calls[0].state == MTK_CALL_DIALING, "ECPI 130 -> DIALING", &passed, &failed);
	dry_run_assert(fsm.pcm.state == MTK_VOICE_PCM_ARMED, "PCM2 armed during dialing", &passed, &failed);

	(void)mtk_uart2_feed_rx_bytes(&uart, (const uint8_t *)ecpi_alert, sizeof(ecpi_alert) - 1u);
	while (mtk_uart2_read_line(&uart, &line)) (void)mtk_modem_parse_at_line(&fsm, line.text, line.len);
	dry_run_assert(fsm.calls[0].state == MTK_CALL_ALERTING, "ECPI 2 -> ALERTING", &passed, &failed);

	(void)mtk_uart2_feed_rx_bytes(&uart, (const uint8_t *)ecpi_act, sizeof(ecpi_act) - 1u);
	while (mtk_uart2_read_line(&uart, &line)) (void)mtk_modem_parse_at_line(&fsm, line.text, line.len);
	dry_run_assert(fsm.calls[0].state == MTK_CALL_ACTIVE, "ECPI 6 -> ACTIVE", &passed, &failed);
	dry_run_assert(fsm.pcm.state == MTK_VOICE_PCM_ACTIVE && fsm.pcm.sample_rate_hz == 16000u,
	               "PCM2 active 16kHz WB", &passed, &failed);

	mtk_vayu_voice_record_t vrec;
	mtk_modem_export_voice_record(&fsm, now_monotonic_ms(), &vrec);
	dry_run_assert(vrec.magic == MTK_VOICE_RECORD_MAGIC && vrec.active == 1u && vrec.audio == 1u,
	               "apphangd voice record ACTIVE+audio", &passed, &failed);

	dry_run_assert(mtk_voice_parse_text_cmd("end 1\n", 6u, &vcmd) && strcmp(vcmd.at_cmd, "ATH\r") == 0,
	               "apphangd end 1 -> ATH", &passed, &failed);
	(void)mtk_uart2_feed_rx_bytes(&uart, (const uint8_t *)ecpi_disc, sizeof(ecpi_disc) - 1u);
	while (mtk_uart2_read_line(&uart, &line)) (void)mtk_modem_parse_at_line(&fsm, line.text, line.len);
	dry_run_assert(fsm.call_count == 0u && fsm.pcm.state == MTK_VOICE_PCM_OFF, "ECPI 133 -> IDLE + PCM OFF", &passed, &failed);

	/* 5. SMS PDU submit & incoming +CMT decode */
	char sms_hex[MTK_SMS_PDU_HEX_MAX];
	size_t tpdu_len = 0u;
	dry_run_assert(mtk_sms_encode_submit_pdu("5550199", "Hello PRO7", sms_hex, sizeof(sms_hex), &tpdu_len),
	               "encode SMS-SUBMIT PDU", &passed, &failed);
	dry_run_assert(tpdu_len > 10u, "SMS-SUBMIT TPDU len valid", &passed, &failed);

	/* Synthetic SMS-DELIVER PDU: sender 5550199, text "Hi" (GSM-7: C8 34) */
	static const char cmt_stream[] =
		"\r\n+CMT: ,20\r\n"
		"00040781550591F900006221124120000002C834\r\n";
	(void)mtk_uart2_feed_rx_bytes(&uart, (const uint8_t *)cmt_stream, sizeof(cmt_stream) - 1u);
	while (mtk_uart2_read_line(&uart, &line)) (void)mtk_modem_parse_at_line(&fsm, line.text, line.len);
	dry_run_assert(fsm.sms_rx_ok == 1u && strcmp(fsm.sms_inbox[0].sender, "5550199") == 0 &&
	               strcmp(fsm.sms_inbox[0].text, "Hi") == 0,
	               "decode +CMT SMS-DELIVER PDU", &passed, &failed);

	/* 6. CCMNI1 IPv4 loopback check */
	ccmni.pdp_up = true;
	uint8_t ip4[28];
	memset(ip4, 0, sizeof(ip4));
	ip4[0] = 0x45u;
	ip4[2] = 0x00u;
	ip4[3] = 28u;
	uint8_t frame[MTK_PRO7_CCMNI_MAX_FRAME];
	size_t flen = 0u;
	dry_run_assert(mtk_ccmni_tx_encap(&ccmni, ip4, sizeof(ip4), frame, sizeof(frame), &flen) == MTK_IP_OK,
	               "CCMNI1 TX IPv4 encap", &passed, &failed);
	/* Flip channel to RX (20) to simulate modem downlink */
	mtk_ccci_le16_put(frame + 8, CCCI_CCMNI1_RX);
	const uint8_t *out_ip = NULL;
	size_t out_len = 0u;
	uint8_t ver = 0u;
	dry_run_assert(mtk_ccmni_rx_decap(&ccmni, frame, flen, &out_ip, &out_len, &ver) == MTK_IP_OK &&
	               ver == 4u && out_len == sizeof(ip4),
	               "CCMNI1 RX IPv4 decap", &passed, &failed);

	printf("[dry-run] summary: %d passed, %d failed\n", passed, failed);
	return (failed == 0) ? 0 : 1;
}

int
main(int argc, char **argv)
{
	const char *at_dev     = DEFAULT_AT_DEV;
	const char *voice_dev  = DEFAULT_VOICE_DEV;
	const char *cell_state = DEFAULT_CELL_STATE;
	const char *dns_conf   = DEFAULT_DNS_CONF;
	const char *pdp_iface  = DEFAULT_PDP_IFACE;
	const char *apn        = DEFAULT_APN;
	bool dry_run           = false;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--dry-run") == 0) {
			dry_run = true;
		} else if (strcmp(argv[i], "--at-dev") == 0 && i + 1 < argc) {
			at_dev = argv[++i];
		} else if (strcmp(argv[i], "--voice-dev") == 0 && i + 1 < argc) {
			voice_dev = argv[++i];
		} else if (strcmp(argv[i], "--cell-out") == 0 && i + 1 < argc) {
			cell_state = argv[++i];
		} else if (strcmp(argv[i], "--dns-out") == 0 && i + 1 < argc) {
			dns_conf = argv[++i];
		} else if (strcmp(argv[i], "--pdp-if") == 0 && i + 1 < argc) {
			pdp_iface = argv[++i];
		} else if (strcmp(argv[i], "--apn") == 0 && i + 1 < argc) {
			apn = argv[++i];
		} else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
			printf("Usage: %s [--dry-run] [--at-dev PATH] [--voice-dev PATH] [--cell-out PATH] [--dns-out PATH] [--pdp-if NAME] [--apn APN]\n",
			       argv[0]);
			return 0;
		}
	}

	if (dry_run) {
		return run_dry_run_self_test();
	}

	signal(SIGINT, handle_signal);
	signal(SIGTERM, handle_signal);

	int at_fd = open(at_dev, O_RDWR | O_NONBLOCK);
	if (at_fd < 0) {
		fprintf(stderr, "mtk_at_ctshim_adapter: open %s failed: %s\n", at_dev, strerror(errno));
		return 1;
	}
	int voice_fd = open(voice_dev, O_RDWR | O_NONBLOCK);

	mtk_uart2_stream_t uart;
	mtk_modem_fsm_t    fsm;
	mtk_uart2_stream_init(&uart);
	mtk_modem_fsm_init(&fsm);

	/* Initial modem bootstrap commands */
	char cmd[128];
	size_t n;
	if ((n = mtk_at_build_ecpi_enable(cmd, sizeof(cmd))) > 0u) (void)send_at_cmd(at_fd, cmd, n);
	if ((n = mtk_at_build_cmgf_pdu(cmd, sizeof(cmd))) > 0u)    (void)send_at_cmd(at_fd, cmd, n);
	if ((n = mtk_at_build_cpin_query(cmd, sizeof(cmd))) > 0u)  (void)send_at_cmd(at_fd, cmd, n);
	if ((n = mtk_at_build_cereg_query(cmd, sizeof(cmd))) > 0u) (void)send_at_cmd(at_fd, cmd, n);
	if ((n = mtk_at_build_cops_query(cmd, sizeof(cmd))) > 0u)  (void)send_at_cmd(at_fd, cmd, n);
	if ((n = mtk_at_build_csq_query(cmd, sizeof(cmd))) > 0u)   (void)send_at_cmd(at_fd, cmd, n);

	uint64_t last_poll_ms = 0u;
	uint32_t last_cell_seq = 0u;
	bool pdp_requested = false;
	bool pdp_configured = false;

	while (!g_stop) {
		struct pollfd pfds[2];
		nfds_t nfds = 1u;
		pfds[0].fd = at_fd;
		pfds[0].events = POLLIN;
		pfds[0].revents = 0;
		if (voice_fd >= 0) {
			pfds[1].fd = voice_fd;
			pfds[1].events = POLLIN;
			pfds[1].revents = 0;
			nfds = 2u;
		}

		int prc = poll(pfds, nfds, 1000);
		if (prc > 0 && (pfds[0].revents & POLLIN)) {
			uint8_t rbuf[512];
			ssize_t rd = read(at_fd, rbuf, sizeof(rbuf));
			if (rd > 0) {
				(void)mtk_uart2_feed_rx_bytes(&uart, rbuf, (size_t)rd);
				mtk_at_line_t line;
				while (mtk_uart2_read_line(&uart, &line)) {
					(void)mtk_modem_parse_at_line(&fsm, line.text, line.len);
				}
			}
		}

		if (voice_fd >= 0 && prc > 0 && (pfds[1].revents & POLLIN)) {
			char vbuf[160];
			ssize_t vrd = read(voice_fd, vbuf, sizeof(vbuf) - 1u);
			if (vrd > 0) {
				vbuf[vrd] = '\0';
				mtk_voice_cmd_t vcmd;
				if (mtk_voice_parse_text_cmd(vbuf, (size_t)vrd, &vcmd) && vcmd.at_len > 0u) {
					(void)send_at_cmd(at_fd, vcmd.at_cmd, vcmd.at_len);
				}
			}
		}

		uint64_t now_ms = now_monotonic_ms();
		if (fsm.cell_seq != last_cell_seq) {
			(void)publish_cell_record(cell_state, &fsm, now_ms);
			last_cell_seq = fsm.cell_seq;
		}

		if (fsm.reg_state == MTK_REG_REGISTERED && !pdp_requested) {
			if ((n = mtk_at_build_cgdcont(cmd, sizeof(cmd), 1u, "IP", apn)) > 0u)
				(void)send_at_cmd(at_fd, cmd, n);
			if ((n = mtk_at_build_cgact(cmd, sizeof(cmd), true, 1u)) > 0u)
				(void)send_at_cmd(at_fd, cmd, n);
			if ((n = mtk_at_build_cgpaddr(cmd, sizeof(cmd), 1u)) > 0u)
				(void)send_at_cmd(at_fd, cmd, n);
			if ((n = mtk_at_build_cgcontrdp(cmd, sizeof(cmd), 1u)) > 0u)
				(void)send_at_cmd(at_fd, cmd, n);
			pdp_requested = true;
		}

		if (fsm.pdp.active && fsm.pdp.has_ipv4 && !pdp_configured) {
			if (configure_pdp_interface(pdp_iface, &fsm.pdp, false)) {
				(void)publish_dns_conf(dns_conf, &fsm.pdp);
				pdp_configured = true;
			}
		} else if (!fsm.pdp.active) {
			pdp_configured = false;
		}

		if (now_ms - last_poll_ms >= 5000u) {
			if ((n = mtk_at_build_csq_query(cmd, sizeof(cmd))) > 0u)
				(void)send_at_cmd(at_fd, cmd, n);
			if ((n = mtk_at_build_cereg_query(cmd, sizeof(cmd))) > 0u)
				(void)send_at_cmd(at_fd, cmd, n);
			last_poll_ms = now_ms;
		}
	}

	if (voice_fd >= 0) close(voice_fd);
	close(at_fd);
	return 0;
}
