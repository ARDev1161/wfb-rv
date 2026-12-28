// Adaptive link controller: I/O side. Feedback from the ground arrives as UDP on
// 127.0.0.1:fb_port (wfb_rx of the return stream forwards it); MCS and FEC of the video
// wfb_tx are changed through its control port (wfb-ng tx_cmd protocol), the encoder bitrate
// through a callback into wfb_video.
#include "abr.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "tx_cmd.h"   // third_party/wfb-ng/src

static struct abr *A;
static struct abr_io_cfg C;
static pthread_t th;
static bool running;
static int fb_fd = -1, ctl_fd = -1;

static uint64_t now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int udp_bind(int port) {
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	a.sin_port = htons(port);
	int one = 1;
	if (fd < 0) return -1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (bind(fd, (struct sockaddr *)&a, sizeof(a))) { close(fd); return -1; }
	return fd;
}

// one request to wfb_tx -C; 0 = accepted
static int tx_cmd(cmd_req_t *req, size_t len) {
	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	a.sin_port = htons(C.txctl_port);
	req->req_id = htonl(rand());
	if (sendto(ctl_fd, req, len, 0, (struct sockaddr *)&a, sizeof(a)) < 0) return -1;
	uint64_t deadline = now_ms() + 300;
	for (;;) {
		int left = (int)(deadline - now_ms());
		struct pollfd p = {.fd = ctl_fd, .events = POLLIN};
		if (left <= 0 || poll(&p, 1, left) <= 0) return -1;
		cmd_resp_t r;
		ssize_t n = recv(ctl_fd, &r, sizeof(r), 0);
		if (n < (ssize_t)offsetof(cmd_resp_t, u) || r.req_id != req->req_id) continue;   // stale
		return r.rc ? -1 : 0;
	}
}

static int set_radio(int mcs) {
	cmd_req_t r;
	memset(&r, 0, sizeof(r));
	r.cmd_id = CMD_SET_RADIO;
	r.u.cmd_set_radio.stbc = C.stbc;
	r.u.cmd_set_radio.ldpc = C.ldpc;
	r.u.cmd_set_radio.short_gi = C.short_gi;
	r.u.cmd_set_radio.bandwidth = C.bw;
	r.u.cmd_set_radio.mcs_index = mcs;
	r.u.cmd_set_radio.vht_mode = false;
	r.u.cmd_set_radio.vht_nss = 1;
	r.u.cmd_set_radio.subch = 0;
	return tx_cmd(&r, offsetof(cmd_req_t, u) + sizeof(r.u.cmd_set_radio));
}

static int set_fec(int k, int n) {
	cmd_req_t r;
	memset(&r, 0, sizeof(r));
	r.cmd_id = CMD_SET_FEC;
	r.u.cmd_set_fec.k = k;
	r.u.cmd_set_fec.n = n;
	return tx_cmd(&r, offsetof(cmd_req_t, u) + sizeof(r.u.cmd_set_fec));
}

// what wfb_tx / the encoder currently run (-1: unknown, push on the next pass)
static struct { int mcs, k, n, kbps; } have = {-1, -1, -1, -1};

// Bring wfb_tx and the encoder to profile `want`. Capacity first when going up, bitrate
// first when going down, so the stream never exceeds what the radio carries. Failed parts
// stay "unknown" and are retried on the next pass.
static void reconcile(const struct abr_profile *w) {
	bool up = have.kbps < 0 || w->kbps >= have.kbps;
	for (int pass = 0; pass < 2; pass++) {
		bool radio_pass = (pass == 0) == up;
		if (radio_pass) {
			if (have.mcs != w->mcs) {
				if (set_radio(w->mcs) == 0) have.mcs = w->mcs;
				else { have.mcs = -1; fprintf(stderr, "abr: wfb_tx set_radio mcs %d failed\n", w->mcs); }
			}
			if (have.k != w->k || have.n != w->n) {
				if (set_fec(w->k, w->n) == 0) { have.k = w->k; have.n = w->n; }
				else { have.k = -1; fprintf(stderr, "abr: wfb_tx set_fec %d/%d failed\n", w->k, w->n); }
			}
		} else if (have.kbps != w->kbps) {
			C.set_bitrate(w->kbps);
			have.kbps = w->kbps;
		}
	}
}

static void *loop(void *arg) {
	(void)arg;
	char buf[300];
	uint64_t last_idr = 0, last_log = now_ms(), last_sync = 0;
	unsigned nfb = 0, nbad = 0;
	struct abr_fb last = {0};
	bool have_last = false;

	reconcile(&A->prof[A->cur]);
	fprintf(stderr, "abr: start P%d, feedback udp 127.0.0.1:%d, wfb_tx control %d\n",
	        A->cur, C.fb_port, C.txctl_port);
	while (!*C.quit) {
		struct pollfd p = {.fd = fb_fd, .events = POLLIN};
		struct abr_fb fb, *f = NULL;
		if (poll(&p, 1, 100) > 0) {
			ssize_t n = recv(fb_fd, buf, sizeof(buf) - 1, 0);
			if (n > 0) {
				buf[n] = 0;
				if (abr_parse_fb(buf, &fb) == 0) { f = &fb; nfb++; last = fb; have_last = true; }
				else nbad++;
			}
		}
		uint64_t t = now_ms();
		int before = A->cur;
		int next = abr_step(A, f, t);
		if (next != before) {
			const struct abr_profile *q = &A->prof[next];
			fprintf(stderr, "abr: P%d -> P%d (mcs %d, fec %d/%d, %d kbps): %s\n", before, next,
			        q->mcs, q->k, q->n, q->kbps, A->why);
		}
		// push changes; re-push everything every 10 s in case wfb_tx restarted
		if (t - last_sync >= 10000) { have.mcs = have.k = -1; last_sync = t; }
		reconcile(&A->prof[A->cur]);
		if (A->idr && t - last_idr >= 1000) {
			C.request_idr();
			last_idr = t;
		}
		if (t - last_log >= 5000) {
			const struct abr_profile *q = &A->prof[A->cur];
			if (have_last && A->linked)
				fprintf(stderr, "abr: P%d mcs %d fec %d/%d %d kbps | snr %.1f (min %d) rssi %d, "
				        "loss %.1f%%, fec %d, lost %d | fb %.1f/s, up hold %d s%s\n",
				        A->cur, q->mcs, q->k, q->n, q->kbps, A->snr_ema, last.snrmin, last.rssi,
				        A->frags_ema > 0 ? 100.0 * A->flost_ema / A->frags_ema : 0.0, last.fec, last.lost,
				        nfb * 1000.0 / (t - last_log), A->hold_ms / 1000, nbad ? " (bad msgs)" : "");
			else
				fprintf(stderr, "abr: P%d mcs %d fec %d/%d %d kbps | no feedback\n",
				        A->cur, q->mcs, q->k, q->n, q->kbps);
			nfb = nbad = 0;
			last_log = t;
		}
	}
	return NULL;
}

int abr_io_start(struct abr *a, const struct abr_io_cfg *cfg) {
	A = a;
	C = *cfg;
	fb_fd = udp_bind(C.fb_port);
	ctl_fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fb_fd < 0 || ctl_fd < 0) {
		fprintf(stderr, "abr: cannot open sockets (port %d): %s\n", C.fb_port, strerror(errno));
		return -1;
	}
	if (pthread_create(&th, NULL, loop, NULL)) return -1;
	running = true;
	return 0;
}

void abr_io_stop(void) {
	if (!running) return;
	pthread_join(th, NULL);
	running = false;
	close(fb_fd);
	close(ctl_fd);
}
