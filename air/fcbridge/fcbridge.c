// fcbridge: the air unit's link to a flight controller over one UART (see docs/fc-link.md).
//
//   fcbridge -m msp  -d /dev/ttyS3 [-b 115200]      mode A: companion (MSP + MSP Override)
//   fcbridge -m crsf -d /dev/ttyS3 [-b 420000]      mode B: the air unit is the FC's receiver
//            [-o /dev/ttyS4]        mode B: second UART carrying MSP DisplayPort (OSD)
//            [-u 5620]              UDP port for pilot RC packets (from the wfb-ng uplink)
//            [-a 127.0.0.1:5621]    UDP address for AI RC packets
//            [-t 127.0.0.1:5623]    telemetry + OSD destination (the wfb-ng downlink input)
//            [-T 127.0.0.1:5624]    telemetry copy for AI programs (optional)
//            [-s CH] [-k CH,CH,..] [-A CH]   AI switch channel, AI channels, arm channel (1-based)
//            [-S fc|pilot]          mode A: AI switch read from the FC's receiver (default) or the pilot
//            [-H]                   mode B: AI keeps flying when the pilot link drops (opt-in)
//            [-r HZ]                RC frame rate to the FC (default 50 for MSP, 100 for CRSF)
//
// Packet formats: fc_wire.h.
#include <arpa/inet.h>
#include <errno.h>
#include <getopt.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "crsf.h"
#include "fc_wire.h"
#include "msp.h"
#include "mux.h"
#include "uart.h"

static volatile sig_atomic_t quit;
static void on_signal(int s) { (void)s; quit = 1; }

static uint64_t now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

static void logf_(const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	fputs("fcbridge: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

static int parse_addr(const char *s, struct sockaddr_in *a) {
	char host[64];
	const char *colon = strrchr(s, ':');
	memset(a, 0, sizeof(*a));
	a->sin_family = AF_INET;
	if (!colon) {                              // bare port: 127.0.0.1
		a->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		a->sin_port = htons((uint16_t)atoi(s));
		return 0;
	}
	size_t n = (size_t)(colon - s);
	if (n >= sizeof(host)) return -1;
	memcpy(host, s, n);
	host[n] = 0;
	a->sin_port = htons((uint16_t)atoi(colon + 1));
	return inet_aton(host, &a->sin_addr) ? 0 : -1;
}

static int udp_bind(const struct sockaddr_in *a) {
	int fd = socket(AF_INET, SOCK_DGRAM, 0), one = 1;
	if (fd < 0) return -1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (bind(fd, (const struct sockaddr *)a, sizeof(*a))) { close(fd); return -1; }
	return fd;
}

// "1,2,4" -> bit mask of 0-based channels
static uint16_t parse_mask(const char *s) {
	uint16_t m = 0;
	for (const char *p = s; *p;) {
		int ch = atoi(p);
		if (ch >= 1 && ch <= FC_CHANNELS) m |= (uint16_t)(1u << (ch - 1));
		while (*p && *p != ',') p++;
		if (*p == ',') p++;
	}
	return m;
}

static void write_all(int fd, const uint8_t *b, size_t n, unsigned *drops) {
	ssize_t w = write(fd, b, n);
	if (w != (ssize_t)n) (*drops)++;           // non-blocking UART: never stall the loop
}

/* ---------------- state ---------------- */

static struct {
	enum mux_mode mode;
	const char *dev, *osd_dev;
	int baud, rate_hz;
	struct sockaddr_in pilot_addr, ai_addr, down_addr, ai_tm_addr;
	bool have_ai_tm;
} opt;

static struct mux mux;
static struct fc_telem tm;
static int uart_fd = -1, osd_fd = -1, pilot_fd = -1, ai_fd = -1, out_fd = -1;
static struct msp_parser mspp, osdp;
static struct crsf_parser crsfp;

static struct {
	unsigned pilot_rx, ai_rx, bad_rx, rc_tx, uart_drops, telem_frames, osd_frames, osd_pkts;
	unsigned pilot_win;                        // pilot packets in the current second (CRSF LQ)
} st;

static uint8_t osd_buf[1200];
static size_t osd_len;
static uint64_t osd_first;

static void osd_flush(void) {
	if (osd_len <= 3) return;
	sendto(out_fd, osd_buf, osd_len, 0, (struct sockaddr *)&opt.down_addr, sizeof(opt.down_addr));
	st.osd_pkts++;
	osd_len = 0;
}

static void osd_add(const uint8_t *raw, size_t n, uint64_t now) {
	if (osd_len + n > sizeof(osd_buf)) osd_flush();
	if (osd_len == 0) { memcpy(osd_buf, "OSD", 3); osd_len = 3; osd_first = now; }
	if (osd_len + n <= sizeof(osd_buf)) { memcpy(osd_buf + osd_len, raw, n); osd_len += n; }
	st.osd_frames++;
}

static const char *base_name(enum mux_base b) {
	return b == MUX_PILOT ? "pilot" : b == MUX_FC_RC ? "fc" : b == MUX_HOLD ? "hold" : "none";
}

static void send_telemetry(const struct mux_out *o) {
	char line[600];
	int n = snprintf(line, sizeof(line), "tm mode=%s src=%s ai=%d send=%d",
	                 opt.mode == MUX_COMPANION ? "msp" : "crsf", base_name(o->base), o->ai_active, o->send);
	if (tm.have_status) n += snprintf(line + n, sizeof(line) - n, " armed=%d flags=0x%x", tm.armed, tm.mode_flags);
	if (tm.have_mode) n += snprintf(line + n, sizeof(line) - n, " fm=%s", tm.mode);
	if (tm.have_battery) n += snprintf(line + n, sizeof(line) - n, " vbat=%.2f cur=%.2f mah=%u",
	                                   tm.vbat, tm.current, tm.mah);
	if (tm.have_attitude) n += snprintf(line + n, sizeof(line) - n, " roll=%.1f pitch=%.1f yaw=%.1f",
	                                    tm.roll, tm.pitch, tm.yaw);
	if (tm.have_alt) n += snprintf(line + n, sizeof(line) - n, " alt=%.2f vario=%.2f", tm.alt_m, tm.vario);
	if (tm.have_gps) n += snprintf(line + n, sizeof(line) - n, " lat=%d lon=%d galt=%.0f gspd=%.1f sats=%u",
	                               tm.lat, tm.lon, tm.gps_alt_m, tm.speed_ms, tm.sats);
	if (tm.have_rc && tm.rc_count) {
		n += snprintf(line + n, sizeof(line) - n, " rc=");
		for (int i = 0; i < tm.rc_count && n < (int)sizeof(line) - 8; i++)
			n += snprintf(line + n, sizeof(line) - n, "%s%u", i ? "," : "", tm.rc.us[i]);
	}
	if (n > (int)sizeof(line) - 2) n = sizeof(line) - 2;
	line[n++] = '\n';
	sendto(out_fd, line, n, 0, (struct sockaddr *)&opt.down_addr, sizeof(opt.down_addr));
	if (opt.have_ai_tm) sendto(out_fd, line, n, 0, (struct sockaddr *)&opt.ai_tm_addr, sizeof(opt.ai_tm_addr));
}

/* ---------------- mode A: MSP ---------------- */

static struct { uint8_t cmd; int period_ms; uint64_t next; } polls[] = {
	{MSP_RC, 40, 0}, {MSP_STATUS, 200, 0}, {MSP_ATTITUDE, 100, 0}, {MSP_ANALOG, 200, 0},
	{MSP_ALTITUDE, 200, 0}, {MSP_RAW_GPS, 500, 0},
};

static void msp_poll(uint64_t now) {
	// one request per call (called every 10 ms): keeps the UART (115200 = 11.5 B/ms) far from full
	int best = -1;
	for (int i = 0; i < (int)(sizeof(polls) / sizeof(polls[0])); i++)
		if (now >= polls[i].next && (best < 0 || polls[i].next < polls[best].next)) best = i;
	if (best < 0) return;
	uint8_t f[8];
	size_t n = msp_build_v1(f, polls[best].cmd, NULL, 0);
	write_all(uart_fd, f, n, &st.uart_drops);
	polls[best].next = now + (uint64_t)polls[best].period_ms;
}

static void msp_msg(struct msp_parser *p, uint64_t now, bool osd_only) {
	if (p->m.cmd == MSP_DISPLAYPORT && p->m.dir == '>') {
		osd_add(p->m.raw, p->m.raw_len, now);
		return;
	}
	if (osd_only) return;
	if (msp_decode(&p->m, &tm)) {
		st.telem_frames++;
		if (p->m.cmd == MSP_RC && tm.rc_count) mux_fc_rc(&mux, &tm.rc, now);
	}
}

/* ---------------- mode B: CRSF ---------------- */

static void crsf_send_rc(const struct fc_rc *rc) {
	uint8_t f[CRSF_MAX_FRAME];
	size_t n = crsf_build_rc(f, rc);
	write_all(uart_fd, f, n, &st.uart_drops);
}

static void crsf_send_link_stats(unsigned lq) {
	struct crsf_link_stats ls = {
		.up_rssi1 = 50, .up_rssi2 = 50, .up_lq = (uint8_t)(lq > 100 ? 100 : lq), .up_snr = 10,
		.rf_mode = 7, .up_tx_power = 1, .down_rssi = 50, .down_lq = 100, .down_snr = 10,
	};
	uint8_t f[CRSF_MAX_FRAME];
	size_t n = crsf_build_link_stats(f, &ls);
	write_all(uart_fd, f, n, &st.uart_drops);
}

/* ---------------- main ---------------- */

static void usage(void) {
	fputs("fcbridge -m msp|crsf -d UART [-b baud] [-o OSD_UART] [-u port] [-a host:port] [-t host:port]\n"
	      "         [-T host:port] [-s ch] [-k ch,ch] [-A ch] [-S fc|pilot] [-H] [-r hz]\n", stderr);
	exit(2);
}

int main(int argc, char **argv) {
	struct mux_cfg mc;
	const char *mode = NULL, *mask = NULL, *swsrc = NULL;
	int sw_ch = 0, arm_ch = 5, c;
	bool hold = false;

	parse_addr("5620", &opt.pilot_addr);
	opt.pilot_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	parse_addr("127.0.0.1:5621", &opt.ai_addr);
	parse_addr("127.0.0.1:5623", &opt.down_addr);
	while ((c = getopt(argc, argv, "m:d:b:o:u:a:t:T:s:k:A:S:Hr:")) != -1) {
		switch (c) {
		case 'm': mode = optarg; break;
		case 'd': opt.dev = optarg; break;
		case 'b': opt.baud = atoi(optarg); break;
		case 'o': opt.osd_dev = optarg; break;
		case 'u': if (parse_addr(optarg, &opt.pilot_addr)) usage(); break;
		case 'a': if (parse_addr(optarg, &opt.ai_addr)) usage(); break;
		case 't': if (parse_addr(optarg, &opt.down_addr)) usage(); break;
		case 'T': if (parse_addr(optarg, &opt.ai_tm_addr)) usage(); opt.have_ai_tm = true; break;
		case 's': sw_ch = atoi(optarg); break;
		case 'k': mask = optarg; break;
		case 'A': arm_ch = atoi(optarg); break;
		case 'S': swsrc = optarg; break;
		case 'H': hold = true; break;
		case 'r': opt.rate_hz = atoi(optarg); break;
		default: usage();
		}
	}
	if (!mode || !opt.dev) usage();
	if (!strcmp(mode, "msp")) opt.mode = MUX_COMPANION;
	else if (!strcmp(mode, "crsf")) opt.mode = MUX_RECEIVER;
	else usage();
	if (!opt.baud) opt.baud = opt.mode == MUX_COMPANION ? 115200 : 420000;
	if (!opt.rate_hz) opt.rate_hz = opt.mode == MUX_COMPANION ? 50 : 100;
	if (opt.rate_hz < 10 || opt.rate_hz > 500) usage();

	mux_default_cfg(&mc, opt.mode);
	mc.ai_switch_ch = sw_ch >= 1 && sw_ch <= FC_CHANNELS ? sw_ch - 1 : -1;
	mc.arm_ch = arm_ch >= 1 && arm_ch <= FC_CHANNELS ? arm_ch - 1 : -1;
	if (mask) mc.ai_mask = parse_mask(mask);
	if (swsrc) mc.ai_switch_src = !strcmp(swsrc, "pilot") ? MUX_SWITCH_PILOT : MUX_SWITCH_FC;
	mc.ai_without_pilot = hold;
	mux_init(&mux, &mc);

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGPIPE, SIG_IGN);

	uart_fd = uart_open(opt.dev, opt.baud);
	if (uart_fd < 0) { logf_("cannot open %s: %s", opt.dev, strerror(errno)); return 1; }
	int actual = uart_actual_baud(uart_fd);
	if (opt.osd_dev) {
		osd_fd = uart_open(opt.osd_dev, 115200);
		if (osd_fd < 0) { logf_("cannot open OSD UART %s: %s", opt.osd_dev, strerror(errno)); return 1; }
	}
	pilot_fd = udp_bind(&opt.pilot_addr);
	ai_fd = udp_bind(&opt.ai_addr);
	out_fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (pilot_fd < 0 || ai_fd < 0 || out_fd < 0) { logf_("cannot open UDP sockets: %s", strerror(errno)); return 1; }

	logf_("mode %s on %s @ %d baud (driver: %d), RC %d Hz, AI switch ch%d mask 0x%04x arm ch%d%s",
	      mode, opt.dev, opt.baud, actual, opt.rate_hz, sw_ch, mux.cfg.ai_mask, arm_ch,
	      hold ? ", AI hold on pilot loss" : "");
	logf_("pilot udp :%d, AI udp %s:%d, telemetry -> %s:%d%s", ntohs(opt.pilot_addr.sin_port),
	      inet_ntoa(opt.ai_addr.sin_addr), ntohs(opt.ai_addr.sin_port), inet_ntoa(opt.down_addr.sin_addr),
	      ntohs(opt.down_addr.sin_port), opt.osd_dev ? ", OSD UART" : "");

	uint64_t t = now_ms();
	uint64_t next_rc = t, next_poll = t, next_tm = t, next_ls = t, next_log = t + 5000, win_t = t;
	unsigned lq = 0;
	struct mux_out o = mux_step(&mux, t);
	uint8_t buf[512];

	while (!quit) {
		struct pollfd pf[4] = {
			{.fd = uart_fd, .events = POLLIN}, {.fd = pilot_fd, .events = POLLIN},
			{.fd = ai_fd, .events = POLLIN}, {.fd = osd_fd, .events = POLLIN},
		};
		poll(pf, osd_fd >= 0 ? 4 : 3, 2);
		t = now_ms();

		if (pf[0].revents & POLLIN) {
			ssize_t n = read(uart_fd, buf, sizeof(buf));
			for (ssize_t i = 0; i < n; i++) {
				if (opt.mode == MUX_COMPANION) {
					if (msp_parse_byte(&mspp, buf[i])) msp_msg(&mspp, t, false);
				} else {
					size_t fl = crsf_parse_byte(&crsfp, buf[i]);
					if (fl && crsf_decode(crsfp.buf, fl, &tm, NULL)) st.telem_frames++;
				}
			}
		}
		if (osd_fd >= 0 && (pf[3].revents & POLLIN)) {
			ssize_t n = read(osd_fd, buf, sizeof(buf));
			for (ssize_t i = 0; i < n; i++)
				if (msp_parse_byte(&osdp, buf[i])) msp_msg(&osdp, t, true);
		}
		for (int k = 1; k <= 2; k++) {
			if (!(pf[k].revents & POLLIN)) continue;
			ssize_t n;
			while ((n = recv(pf[k].fd, buf, sizeof(buf), MSG_DONTWAIT)) > 0) {
				struct fc_rc rc;
				if (fc_rc_unpack(buf, (int)n, &rc, NULL)) { st.bad_rx++; continue; }
				if (k == 1) { mux_pilot(&mux, &rc, t); st.pilot_rx++; st.pilot_win++; }
				else { mux_ai(&mux, &rc, t); st.ai_rx++; }
			}
		}

		if (t >= next_rc) {
			o = mux_step(&mux, t);
			if (o.send) {
				if (opt.mode == MUX_COMPANION) {
					uint8_t f[64];
					write_all(uart_fd, f, msp_build_set_raw_rc(f, &o.rc), &st.uart_drops);
				} else {
					crsf_send_rc(&o.rc);
				}
				st.rc_tx++;
			}
			next_rc += 1000 / (uint64_t)opt.rate_hz;
			if (next_rc < t) next_rc = t + 1000 / (uint64_t)opt.rate_hz;   // after a stall: don't burst
		}
		if (opt.mode == MUX_COMPANION && t >= next_poll) {
			msp_poll(t);
			next_poll = t + 10;
		}
		if (opt.mode == MUX_RECEIVER && t >= next_ls) {
			if (o.send) crsf_send_link_stats(lq);
			next_ls = t + 200;
		}
		if (t - win_t >= 1000) {                  // CRSF uplink LQ: pilot packets vs 50/s expected
			lq = o.base == MUX_HOLD ? 50 : st.pilot_win * 2;
			st.pilot_win = 0;
			win_t = t;
		}
		if (t >= next_tm) {
			send_telemetry(&o);
			next_tm = t + 200;
		}
		if (osd_len && t - osd_first >= 20) osd_flush();
		if (t >= next_log) {
			logf_("src %s ai %d send %d | rx pilot %u ai %u bad %u | rc tx %u, uart drops %u | "
			      "telem %u, osd %u frames / %u pkts | parse errs msp %u crsf %u",
			      base_name(o.base), o.ai_active, o.send, st.pilot_rx, st.ai_rx, st.bad_rx, st.rc_tx,
			      st.uart_drops, st.telem_frames, st.osd_frames, st.osd_pkts,
			      mspp.bad_ck + osdp.bad_ck, crsfp.bad_crc);
			next_log = t + 5000;
		}
	}
	logf_("exit");
	return 0;
}
