// robotlink: text-line bridge between wfb-ng and a robot base controller on a UART.
//
//   robotlink -d /dev/ttyS3 [-b 115200] [-u pilot_addr] [-a ai_addr] [-t tm_addr] [-T ai_tm_addr]
//             [-H] [-R]
//
// The base controller speaks lines (see docs/robot.md and air/robot/sim/fakebase.py):
//   in:  "V <v m/s> <w rad/s>\n" at 20-50 Hz, "STOP\n" (also clears a latched fault)
//   out: "T ms ticksL ticksR speedL speedR pwmL pwmR fault\n" at ~20 Hz
// It stops by itself after 250 ms without a command, which is the link-loss failsafe.
//
// Inputs (UDP, one or more lines per datagram):
//   pilot (-u, from the PC over wfb-ng): base commands, plus bridge commands starting with '#':
//       "#ai 1" / "#ai 0"  allow / forbid AI control (also a heartbeat while the pilot is idle)
//   AI (-a, local programs on the board): base commands only.
// Arbitration: the pilot drives whenever it sent a base command in the last 300 ms. Otherwise AI
// lines are forwarded if the pilot allowed AI and its heartbeat is fresh (500 ms; -H: AI keeps
// driving when the pilot link drops). STOP from the pilot is always forwarded; STOP from AI always
// becomes "V 0 0" (stops the base without clearing a latched fault).
// Only "V ..." and "STOP" lines are passed unless -R (any printable line up to 47 chars).
//
// Outputs: every line from the base goes to -t (to the PC over wfb-ng) and -T (AI), unchanged;
// once a second a status line "rl src=... ai=... up=... aiin=... fwd=... bad=... base=... drops=..."
// goes to the same places.
#include <arpa/inet.h>
#include <errno.h>
#include <getopt.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "../fcbridge/uart.h"

#define MAX_LINE         47          // the base controller's line buffer is 48 bytes
#define PILOT_DRIVE_MS   300
#define PILOT_HB_MS      500

static volatile sig_atomic_t quit;
static void on_signal(int s) { (void)s; quit = 1; }

static uint64_t now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

static int parse_addr(const char *s, struct sockaddr_in *a) {
	char host[64];
	const char *colon = strrchr(s, ':');
	memset(a, 0, sizeof(*a));
	a->sin_family = AF_INET;
	if (!colon) {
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

struct st {
	int uart, tx;
	struct sockaddr_in tm, ai_tm;
	bool have_tm, have_ai_tm, hold, raw;
	bool ai_allowed;
	uint64_t pilot_cmd_at, pilot_hb_at;
	unsigned up, aiin, fwd, bad, base, drops;
	char src[8];
};

static bool line_ok(const struct st *s, const char *l, size_t n) {
	if (n == 0 || n > MAX_LINE) return false;
	for (size_t i = 0; i < n; i++)
		if (l[i] < 32 || l[i] > 126) return false;
	if (s->raw) return true;
	return (n == 4 && !memcmp(l, "STOP", 4)) || (n > 2 && l[0] == 'V' && l[1] == ' ');
}

static void to_base(struct st *s, const char *l, size_t n) {
	char b[MAX_LINE + 1];
	memcpy(b, l, n);
	b[n] = '\n';
	if (write(s->uart, b, n + 1) != (ssize_t)(n + 1)) s->drops++;
	else s->fwd++;
}

static void send_out(struct st *s, const char *b, size_t n) {
	if (s->have_tm) sendto(s->tx, b, n, 0, (struct sockaddr *)&s->tm, sizeof(s->tm));
	if (s->have_ai_tm) sendto(s->tx, b, n, 0, (struct sockaddr *)&s->ai_tm, sizeof(s->ai_tm));
}

static bool pilot_driving(const struct st *s, uint64_t now) {
	return s->pilot_cmd_at && now - s->pilot_cmd_at < PILOT_DRIVE_MS;
}

static bool ai_may_drive(const struct st *s, uint64_t now) {
	if (!s->ai_allowed || pilot_driving(s, now)) return false;
	return s->hold || (s->pilot_hb_at && now - s->pilot_hb_at < PILOT_HB_MS);
}

// one datagram, split into lines
static void on_datagram(struct st *s, char *d, size_t n, bool pilot, uint64_t now) {
	size_t i = 0;
	while (i < n) {
		size_t j = i;
		while (j < n && d[j] != '\n') j++;
		size_t len = j - i;
		if (len && d[i + len - 1] == '\r') len--;
		char *l = d + i;
		i = j + 1;
		if (!len) continue;
		if (pilot && l[0] == '#') {
			s->pilot_hb_at = now;
			if (len >= 5 && !memcmp(l, "#ai ", 4)) s->ai_allowed = l[4] == '1';
			continue;
		}
		if (!line_ok(s, l, len)) { s->bad++; continue; }
		if (pilot) {
			s->up++;
			s->pilot_cmd_at = s->pilot_hb_at = now;
			to_base(s, l, len);
		} else {
			s->aiin++;
			if (len == 4 && !memcmp(l, "STOP", 4))
				to_base(s, "V 0 0", 5);      // AI may always stop, but never clear a fault
			else if (ai_may_drive(s, now))
				to_base(s, l, len);
		}
	}
}

int main(int argc, char **argv) {
	const char *dev = NULL, *pilot = "127.0.0.1:5620", *ai = "127.0.0.1:5621";
	const char *tm = "127.0.0.1:5623", *ai_tm = NULL;
	int baud = 115200, c;
	struct st s = {0};
	while ((c = getopt(argc, argv, "d:b:u:a:t:T:HR")) != -1) {
		switch (c) {
		case 'd': dev = optarg; break;
		case 'b': baud = atoi(optarg); break;
		case 'u': pilot = optarg; break;
		case 'a': ai = optarg; break;
		case 't': tm = optarg; break;
		case 'T': ai_tm = optarg; break;
		case 'H': s.hold = true; break;
		case 'R': s.raw = true; break;
		default: dev = NULL; optind = argc; break;
		}
	}
	if (!dev) {
		fprintf(stderr, "robotlink -d UART [-b baud] [-u pilot] [-a ai] [-t tm] [-T ai_tm] [-H] [-R]\n");
		return 2;
	}
	struct sockaddr_in pa, aa;
	if (parse_addr(pilot, &pa) || parse_addr(ai, &aa) || (tm && *tm && parse_addr(tm, &s.tm)) ||
	    (ai_tm && *ai_tm && parse_addr(ai_tm, &s.ai_tm))) {
		fprintf(stderr, "robotlink: bad address\n");
		return 2;
	}
	s.have_tm = tm && *tm;
	s.have_ai_tm = ai_tm && *ai_tm;
	s.uart = uart_open(dev, baud);
	int pfd = udp_bind(&pa), afd = udp_bind(&aa);
	s.tx = socket(AF_INET, SOCK_DGRAM, 0);
	if (s.uart < 0 || pfd < 0 || afd < 0 || s.tx < 0) {
		fprintf(stderr, "robotlink: open failed (%s): uart %d pilot %d ai %d\n", strerror(errno),
		        s.uart, pfd, afd);
		return 1;
	}
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	fprintf(stderr, "robotlink: %s @%d, pilot udp %s, AI udp %s, telemetry -> %s%s%s\n", dev, baud,
	        pilot, ai, s.have_tm ? tm : "-", s.have_ai_tm ? ", " : "", s.have_ai_tm ? ai_tm : "");

	char line[128];
	size_t ll = 0;
	bool overflow = false;
	uint64_t stat_at = now_ms(), log_at = stat_at;
	while (!quit) {
		struct pollfd p[3] = {{s.uart, POLLIN, 0}, {pfd, POLLIN, 0}, {afd, POLLIN, 0}};
		poll(p, 3, 100);
		uint64_t now = now_ms();
		char d[1500];
		if (p[1].revents & POLLIN) {
			ssize_t n = recv(pfd, d, sizeof(d), 0);
			if (n > 0) on_datagram(&s, d, (size_t)n, true, now);
		}
		if (p[2].revents & POLLIN) {
			ssize_t n = recv(afd, d, sizeof(d), 0);
			if (n > 0) on_datagram(&s, d, (size_t)n, false, now);
		}
		if (p[0].revents & POLLIN) {
			ssize_t n = read(s.uart, d, sizeof(d));
			for (ssize_t k = 0; k < n; k++) {
				char ch = d[k];
				if (ch == '\n') {
					if (!overflow && ll) {
						line[ll++] = '\n';
						send_out(&s, line, ll);
						s.base++;
					}
					ll = 0;
					overflow = false;
				} else if (ll < sizeof(line) - 2) {
					line[ll++] = ch;
				} else {
					overflow = true;
				}
			}
		}
		strcpy(s.src, pilot_driving(&s, now) ? "pilot" : ai_may_drive(&s, now) ? "ai" : "none");
		if (now - stat_at >= 1000) {
			char b[160];
			int n = snprintf(b, sizeof(b), "rl src=%s ai=%d up=%u aiin=%u fwd=%u bad=%u base=%u drops=%u\n",
			                 s.src, s.ai_allowed, s.up, s.aiin, s.fwd, s.bad, s.base, s.drops);
			send_out(&s, b, (size_t)n);
			stat_at = now;
			if (now - log_at >= 5000) {
				fprintf(stderr, "robotlink: %s", b + 3);
				log_at = now;
			}
			s.up = s.aiin = s.fwd = s.bad = s.base = s.drops = 0;
		}
	}
	fprintf(stderr, "robotlink: exit\n");
	return 0;
}
