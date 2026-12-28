// Adaptive link controller: pure decision logic (see abr.h).
#include "abr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void abr_init(struct abr *a) {
	memset(a, 0, sizeof(*a));
	a->p.timeout_ms = 1000;
	a->p.settle_ms = 700;
	a->p.down_gap_ms = 300;
	a->p.up_hold_ms = 3000;
	a->p.up_hold_max_ms = 30000;
	a->p.calm_ms = 30000;
	a->p.up_margin_db = 3;
	a->p.loss_down = 0.20;   // FEC 8/12 survives 33% per block
	a->p.loss_up = 0.10;
	a->p.loss_alpha = 0.25;
	a->hold_ms = a->p.up_hold_ms;
}

int abr_parse_profiles(struct abr *a, const char *spec) {
	const char *s = spec;
	a->nprof = 0;
	while (*s) {
		struct abr_profile p;
		int used = 0;
		if (a->nprof >= ABR_MAX_PROFILES) return -1;
		if (sscanf(s, "%d:%d:%d:%d:%d%n", &p.mcs, &p.k, &p.n, &p.kbps, &p.snr, &used) != 5) return -1;
		if (p.mcs < 0 || p.mcs > 31 || p.k < 1 || p.n < p.k || p.n > 255 || p.kbps < 100) return -1;
		if (a->nprof && p.kbps < a->prof[a->nprof - 1].kbps) return -1;   // must ascend
		a->prof[a->nprof++] = p;
		s += used;
		while (*s == ',' || *s == ' ') s++;
	}
	a->cur = 0;
	return a->nprof ? a->nprof : -1;
}

int abr_parse_fb(const char *msg, struct abr_fb *fb) {
	struct { const char *k; int *v; } keys[] = {
		{"ms", &fb->ms}, {"pkts", &fb->pkts}, {"frags", &fb->frags}, {"flost", &fb->flost},
		{"lost", &fb->lost}, {"fec", &fb->fec}, {"snr", &fb->snr}, {"snrmin", &fb->snrmin},
		{"rssi", &fb->rssi},
	};
	char buf[256];
	int seen = 0;
	memset(fb, 0, sizeof(*fb));
	if (strncmp(msg, "fb ", 3)) return -1;
	snprintf(buf, sizeof(buf), "%s", msg + 3);
	for (char *save, *t = strtok_r(buf, " \n", &save); t; t = strtok_r(NULL, " \n", &save)) {
		char *eq = strchr(t, '=');
		if (!eq) continue;
		*eq = 0;
		if (!strcmp(t, "seq")) { fb->seq = strtoul(eq + 1, NULL, 10); continue; }
		for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
			if (!strcmp(t, keys[i].k)) { *keys[i].v = atoi(eq + 1); seen++; }
	}
	return seen >= 5 ? 0 : -1;
}

static int change(struct abr *a, int next, uint64_t now) {
	if (next < a->cur) {                       // back off: wait longer before climbing again
		a->hold_ms = a->hold_ms * 2 > a->p.up_hold_max_ms ? a->p.up_hold_max_ms : a->hold_ms * 2;
		a->last_down = now;
	}
	a->cur = next;
	a->last_change = now;
	a->good_since = 0;
	return next;
}

int abr_step(struct abr *a, const struct abr_fb *fb, uint64_t now) {
	int cur = a->cur;
	a->idr = false;
	if (a->hold_ms > a->p.up_hold_ms && now - a->last_down >= (uint64_t)a->p.calm_ms)
		a->hold_ms = a->p.up_hold_ms;

	if (!fb) {
		if (a->linked && now - a->last_fb > (uint64_t)a->p.timeout_ms) {
			a->linked = false;
			a->have_snr = false;
			if (cur > 0) {
				snprintf(a->why, sizeof(a->why), "no feedback for %d ms", a->p.timeout_ms);
				return change(a, 0, now);
			}
		}
		return cur;
	}

	a->linked = true;
	a->last_fb = now;

	if (fb->pkts == 0) {                       // return link alive, video not heard at all
		a->have_snr = false;
		a->frags_ema = a->flost_ema = 0;
		a->good_since = 0;
		if (cur > 0) {
			snprintf(a->why, sizeof(a->why), "ground hears no video");
			return change(a, 0, now);
		}
		return cur;
	}

	if (fb->snr >= 0) {                        // -1: no antenna stats in this interval
		a->snr_ema = a->have_snr ? 0.7 * a->snr_ema + 0.3 * fb->snr : fb->snr;
		a->have_snr = true;
	}
	bool settling = now - a->last_change < (uint64_t)a->p.settle_ms;
	if (!settling) {   // a profile change restarts the FEC session: its losses are not the channel's
		double w = a->frags_ema > 0 ? a->p.loss_alpha : 1.0;
		a->frags_ema += w * (fb->frags - a->frags_ema);
		a->flost_ema += w * (fb->flost - a->flost_ema);
	}
	double loss = a->frags_ema > 0 ? a->flost_ema / a->frags_ema : 0;
	if (fb->lost > 0) a->idr = true;           // the caller rate-limits IDRs

	bool lossy = !settling && (fb->lost > 0 || loss > a->p.loss_down);
	bool weak = a->have_snr && a->snr_ema < a->prof[cur].snr;
	if (lossy || weak) {
		a->good_since = 0;
		if (cur == 0 || now - a->last_change < (uint64_t)a->p.down_gap_ms) return cur;
		int next = cur - 1;
		while (next > 0 && a->snr_ema < a->prof[next].snr) next--;
		snprintf(a->why, sizeof(a->why), "%s: snr %.1f, loss %.1f%%, lost %d",
		         lossy ? "loss" : "weak signal", a->snr_ema, loss * 100, fb->lost);
		return change(a, next, now);
	}

	bool good = cur + 1 < a->nprof && a->have_snr && fb->lost == 0 && loss <= a->p.loss_up &&
	            a->snr_ema >= a->prof[cur + 1].snr + a->p.up_margin_db;
	if (!good) {
		a->good_since = 0;
		return cur;
	}
	if (!a->good_since) a->good_since = now;
	if (now - a->good_since >= (uint64_t)a->hold_ms &&
	    now - a->last_change >= (uint64_t)a->hold_ms) {
		snprintf(a->why, sizeof(a->why), "link good for %d s: snr %.1f, loss %.1f%%",
		         a->hold_ms / 1000, a->snr_ema, loss * 100);
		return change(a, cur + 1, now);
	}
	return cur;
}
