// Host unit test for the adaptive link decision logic:  air/video/abr_test.sh
#include "abr.h"

#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
	printf(__VA_ARGS__); printf("\n"); } } while (0)

static const char *PROF = "0:8:16:1200:0,1:8:12:3000:10,2:8:12:5000:14,3:8:12:7000:18";

static struct abr_fb fb(int snr, int frags, int flost, int lost) {
	struct abr_fb f = {.ms = 200, .pkts = frags ? frags : 1, .frags = frags, .flost = flost,
	                   .lost = lost, .snr = snr, .snrmin = snr - 5, .rssi = -50};
	return f;
}

// feed the same report every 200 ms for `ms`; returns the time reached
static uint64_t run(struct abr *a, uint64_t t, int ms, struct abr_fb f) {
	for (int i = 0; i < ms; i += 200, t += 200) abr_step(a, &f, t);
	return t;
}

int main(void) {
	struct abr a;
	struct abr_fb f;
	uint64_t t = 1000000;

	/* parsing */
	abr_init(&a);
	CHECK(abr_parse_profiles(&a, PROF) == 4, "4 profiles");
	CHECK(a.prof[2].mcs == 2 && a.prof[2].k == 8 && a.prof[2].n == 12 && a.prof[2].kbps == 5000 &&
	      a.prof[2].snr == 14, "profile 2 fields");
	struct abr b;
	abr_init(&b);
	CHECK(abr_parse_profiles(&b, "1:8:12:3000:10,0:8:16:1200:0") < 0, "descending rejected");
	CHECK(abr_parse_profiles(&b, "1:8:4:3000:10") < 0, "n < k rejected");
	CHECK(abr_parse_profiles(&b, "garbage") < 0, "garbage rejected");
	CHECK(abr_parse_fb("fb seq=7 ms=200 pkts=50 frags=60 flost=3 lost=0 fec=2 snr=26 snrmin=17 rssi=-48", &f) == 0 &&
	      f.seq == 7 && f.frags == 60 && f.flost == 3 && f.snr == 26 && f.rssi == -48, "fb parse");
	CHECK(abr_parse_fb("hello", &f) < 0, "fb garbage rejected");

	/* no feedback yet: stay on failsafe */
	for (int i = 0; i < 50; i++, t += 100) abr_step(&a, NULL, t);
	CHECK(a.cur == 0, "stays P0 without feedback");

	/* clean strong link: one step up per up_hold (3 s) */
	t = run(&a, t, 2800, fb(26, 60, 0, 0));
	CHECK(a.cur == 0, "not up before hold (cur %d)", a.cur);
	t = run(&a, t, 400, fb(26, 60, 0, 0));
	CHECK(a.cur == 1, "P1 after 3 s (cur %d)", a.cur);
	t = run(&a, t, 3200, fb(26, 60, 0, 0));
	CHECK(a.cur == 2, "P2 (cur %d)", a.cur);
	t = run(&a, t, 3200, fb(26, 60, 0, 0));
	CHECK(a.cur == 3, "P3 (cur %d)", a.cur);
	t = run(&a, t, 6000, fb(26, 60, 0, 0));
	CHECK(a.cur == 3, "stays at top (cur %d)", a.cur);

	/* moderate pre-FEC loss (12%) blocks going up but does not force down */
	abr_init(&b);
	abr_parse_profiles(&b, PROF);
	uint64_t tb = run(&b, 0, 10000, fb(26, 100, 12, 0));
	CHECK(b.cur == 0, "12%% loss: no climbing (cur %d)", b.cur);
	/* a single 200 ms burst of pre-FEC loss (recovered by FEC) does not step down */
	tb = run(&b, tb, 1, fb(26, 100, 0, 0));
	abr_init(&b);
	abr_parse_profiles(&b, PROF);
	tb = run(&b, 0, 7000, fb(26, 48, 1, 0));
	CHECK(b.cur == 2, "b at P2 (cur %d)", b.cur);
	tb = run(&b, tb, 200, fb(26, 48, 8, 0));    // 16.7% in one interval, as seen on the bench
	tb = run(&b, tb, 2000, fb(26, 48, 1, 0));
	CHECK(b.cur == 2, "one burst ignored (cur %d)", b.cur);

	/* a report without antenna stats (snr=-1) does not count as a weak signal */
	f = fb(-1, 60, 0, 0);
	abr_step(&a, &f, t);
	t += 200;
	CHECK(a.cur == 3 && a.snr_ema > 25, "snr=-1 ignored (cur %d, ema %.1f)", a.cur, a.snr_ema);

	/* SNR falls to 15: down to the highest profile whose minimum is met (P2: 14) */
	t = run(&a, t, 2000, fb(15, 60, 0, 0));
	CHECK(a.cur == 2, "weak signal -> P2 (cur %d)", a.cur);
	t = run(&a, t, 10000, fb(15, 60, 0, 0));
	CHECK(a.cur == 2, "15 dB not enough to climb to P3 (needs 21) (cur %d)", a.cur);

	/* unrecoverable loss: down one step, IDR requested */
	f = fb(15, 60, 10, 3);
	abr_step(&a, &f, t);
	CHECK(a.cur == 1 && a.idr, "lost -> P1 + IDR (cur %d idr %d)", a.cur, a.idr);
	t += 200;
	abr_step(&a, &f, t);     // within settle_ms: loss ignored for stepping
	CHECK(a.cur == 1, "settle: no second step (cur %d)", a.cur);
	t += 600;
	abr_step(&a, &f, t);
	CHECK(a.cur == 0, "loss persists after settle -> P0 (cur %d)", a.cur);

	/* backoff: three downs above (weak signal, loss, loss): hold 3 -> 6 -> 12 -> 24 s */
	CHECK(a.hold_ms == 24000, "hold after three downs: %d ms", a.hold_ms);
	t = run(&a, t, 23000, fb(26, 60, 0, 0));
	CHECK(a.cur == 0, "no climb before the 24 s hold (cur %d)", a.cur);
	t = run(&a, t, 2000, fb(26, 60, 0, 0));
	CHECK(a.cur == 1, "climbs after 24 s (cur %d)", a.cur);
	t = run(&a, t, 7000, fb(26, 60, 0, 0));     // 30 s calm since the last down: hold resets
	CHECK(a.hold_ms == 3000 && a.cur == 2, "calm -> hold 3 s (hold %d, cur %d)", a.hold_ms, a.cur);
	t = run(&a, t, 3200, fb(26, 60, 0, 0));
	CHECK(a.cur == 3, "then 3 s per step again (cur %d)", a.cur);
	/* the hold is capped */
	a.hold_ms = 24000;
	a.last_down = t - 1000;                     // recent down: no calm reset
	f = fb(26, 60, 10, 3);
	abr_step(&a, &f, t);
	t += 200;
	CHECK(a.cur == 2 && a.hold_ms == 30000, "hold capped at 30 s (cur %d, hold %d)", a.cur, a.hold_ms);
	/* the scenarios below start from P0 with the base hold */
	a.cur = 0;
	a.last_change = t;
	a.good_since = 0;
	a.hold_ms = a.p.up_hold_ms;

	/* sustained heavy pre-FEC loss without unrecoverable loss also steps down (~1 s) */
	t = run(&a, t, 7000, fb(26, 60, 0, 0));
	CHECK(a.cur == 2, "recovered to P2 (cur %d)", a.cur);
	t += 1000;
	t = run(&a, t, 400, fb(26, 100, 30, 0));
	CHECK(a.cur == 2, "not yet after 400 ms (cur %d)", a.cur);
	t = run(&a, t, 1000, fb(26, 100, 30, 0));
	CHECK(a.cur < 2 && !a.idr, "30%% pre-FEC loss -> down, no IDR (cur %d)", a.cur);
	a.hold_ms = a.p.up_hold_ms;

	/* ground hears nothing -> failsafe at once (after the loss above: EMA cools ~1 s, then 3 s per step) */
	t = run(&a, t, 9000, fb(26, 60, 0, 0));
	CHECK(a.cur == 2, "back to P2 (cur %d)", a.cur);
	f = fb(26, 60, 0, 0);
	f.pkts = 0;
	abr_step(&a, &f, t);
	CHECK(a.cur == 0 && strstr(a.why, "no video"), "pkts=0 -> P0 (%s)", a.why);
	a.hold_ms = a.p.up_hold_ms;

	/* feedback stops -> failsafe after timeout */
	t = run(&a, t, 4000, fb(26, 60, 0, 0));
	CHECK(a.cur == 1, "P1 again (cur %d)", a.cur);
	uint64_t t_last = t - 200;
	for (; t < t_last + 900; t += 100) abr_step(&a, NULL, t);
	CHECK(a.cur == 1, "still P1 before timeout (cur %d)", a.cur);
	for (; t < t_last + 1200; t += 100) abr_step(&a, NULL, t);
	CHECK(a.cur == 0 && strstr(a.why, "no feedback"), "timeout -> P0 (%s)", a.why);

	(void)tb;
	printf(fails ? "abr_test: %d FAILED\n" : "abr_test: all OK\n", fails);
	return fails != 0;
}
