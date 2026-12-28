// Host unit tests for the flight-controller link: CRSF and MSP codecs, source arbitration.
//   air/fcbridge/fcbridge_test.sh
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "crsf.h"
#include "msp.h"
#include "mux.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
	printf(__VA_ARGS__); printf("\n"); } } while (0)

static void rc_fill(struct fc_rc *rc, uint16_t v) { for (int i = 0; i < FC_CHANNELS; i++) rc->us[i] = v; }

static size_t crsf_frame(uint8_t *out, uint8_t type, const uint8_t *pl, size_t n) {
	out[0] = CRSF_ADDR_FC; out[1] = (uint8_t)(n + 2); out[2] = type;
	memcpy(out + 3, pl, n);
	out[3 + n] = crsf_crc8(out + 2, n + 1);
	return n + 4;
}

static size_t msp_reply(uint8_t *out, uint8_t cmd, const uint8_t *pl, uint8_t n) {
	size_t len = msp_build_v1(out, cmd, pl, n);
	out[2] = '>';
	return len;
}

static bool feed_msp(struct msp_parser *p, const uint8_t *b, size_t n) {
	bool got = false;
	for (size_t i = 0; i < n; i++) got = msp_parse_byte(p, b[i]) || got;
	return got;
}

static void test_crsf(void) {
	uint8_t f[CRSF_MAX_FRAME];
	struct fc_rc rc, back;
	struct fc_telem t;
	struct crsf_parser p;

	CHECK(crsf_crc8((const uint8_t *)"123456789", 9) == 0xBC, "CRC-8/DVB-S2 check value");

	CHECK(crsf_us_to_ticks(988) == 172 && crsf_us_to_ticks(1500) == 992 && crsf_us_to_ticks(2012) == 1811,
	      "ticks at ends/center: %u %u %u", crsf_us_to_ticks(988), crsf_us_to_ticks(1500), crsf_us_to_ticks(2012));
	int bad = 0;
	for (int us = FC_US_MIN; us <= FC_US_MAX; us++) bad += crsf_ticks_to_us(crsf_us_to_ticks(us)) != us;
	CHECK(bad == 0, "us -> ticks -> us roundtrip: %d mismatches", bad);
	CHECK(crsf_us_to_ticks(500) == 172 && crsf_us_to_ticks(3000) == 1811, "out of range clamped");

	// reference frame: all channels centered (992)
	static const uint8_t ref[] = {0xC8, 0x18, 0x16, 0xE0, 0x03, 0x1F, 0xF8, 0xC0, 0x07, 0x3E, 0xF0, 0x81, 0x0F,
	                              0x7C, 0xE0, 0x03, 0x1F, 0xF8, 0xC0, 0x07, 0x3E, 0xF0, 0x81, 0x0F, 0x7C, 0xAD};
	rc_fill(&rc, 1500);
	size_t n = crsf_build_rc(f, &rc);
	CHECK(n == sizeof(ref) && !memcmp(f, ref, n), "RC frame matches the reference all-center frame");

	for (int i = 0; i < FC_CHANNELS; i++) rc.us[i] = (uint16_t)(988 + i * 64);
	n = crsf_build_rc(f, &rc);
	memset(&p, 0, sizeof(p));
	size_t got = 0;
	const uint8_t junk[] = {0x00, 0xFF, 0x13};
	for (size_t i = 0; i < sizeof(junk); i++) crsf_parse_byte(&p, junk[i]);
	for (size_t i = 0; i < n; i++) got = crsf_parse_byte(&p, f[i]);
	CHECK(got == n, "parser finds the RC frame after junk (got %zu)", got);
	memset(&back, 0, sizeof(back));
	memset(&t, 0, sizeof(t));
	CHECK(crsf_decode(p.buf, got, &t, &back) == CRSF_TYPE_RC_CHANNELS && !memcmp(&back, &rc, sizeof(rc)),
	      "RC channels decode back");

	f[5] ^= 0x40;                                  // corrupt -> CRC error, frame dropped
	unsigned bad_before = p.bad_crc;
	got = 0;
	for (size_t i = 0; i < n; i++) got = crsf_parse_byte(&p, f[i]) ? 1 : got;
	CHECK(!got && p.bad_crc == bad_before + 1, "corrupted frame rejected");

	struct crsf_link_stats ls = {.up_rssi1 = 60, .up_lq = 100, .up_snr = 12};
	n = crsf_build_link_stats(f, &ls);
	CHECK(n == 14 && f[2] == CRSF_TYPE_LINK_STATS && f[13] == crsf_crc8(f + 2, 11), "link stats frame");

	// telemetry the FC sends
	uint8_t bat[] = {0x00, 0xA8, 0x00, 0x7B, 0x00, 0x04, 0xD2, 85};          // 16.8 V, 12.3 A, 1234 mAh, 85 %
	n = crsf_frame(f, CRSF_TYPE_BATTERY, bat, sizeof(bat));
	memset(&t, 0, sizeof(t));
	CHECK(crsf_decode(f, n, &t, NULL) == CRSF_TYPE_BATTERY && t.have_battery && fabsf(t.vbat - 16.8f) < 0.01f &&
	      fabsf(t.current - 12.3f) < 0.01f && t.mah == 1234 && t.battery_pct == 85, "battery telemetry");
	uint8_t att[] = {0x0F, 0xA0, 0xF0, 0x60, 0x00, 0x00};                    // pitch 0.4 rad, roll -0.4 rad
	n = crsf_frame(f, CRSF_TYPE_ATTITUDE, att, sizeof(att));
	CHECK(crsf_decode(f, n, &t, NULL) == CRSF_TYPE_ATTITUDE && fabsf(t.pitch - 22.918f) < 0.01f &&
	      fabsf(t.roll + 22.918f) < 0.01f, "attitude telemetry (%.3f %.3f)", t.pitch, t.roll);
	uint8_t fm[] = {'A', 'C', 'R', 'O', 0};
	n = crsf_frame(f, CRSF_TYPE_FLIGHT_MODE, fm, sizeof(fm));
	CHECK(crsf_decode(f, n, &t, NULL) == CRSF_TYPE_FLIGHT_MODE && !strcmp(t.mode, "ACRO"), "flight mode");
	uint8_t gps[] = {0x1D, 0xCD, 0x65, 0x00, 0x05, 0xF5, 0xE1, 0x00, 0x00, 0x64, 0x23, 0x28, 0x04, 0x4C, 9};
	n = crsf_frame(f, CRSF_TYPE_GPS, gps, sizeof(gps));
	CHECK(crsf_decode(f, n, &t, NULL) == CRSF_TYPE_GPS && t.lat == 500000000 && t.lon == 100000000 &&
	      fabsf(t.speed_ms - 2.778f) < 0.01f && fabsf(t.course - 90.0f) < 0.01f &&
	      fabsf(t.gps_alt_m - 100.0f) < 0.01f && t.sats == 9, "GPS telemetry");
}

static void test_msp(void) {
	uint8_t f[MSP_MAX_PAYLOAD + 16];
	struct msp_parser p;
	struct fc_telem t;
	struct fc_rc rc;

	CHECK(msp_crc8_dvb_s2(0, '1') == crsf_crc8((const uint8_t *)"1", 1), "DVB-S2 crc step");
	uint8_t crc = 0;
	for (const char *s = "123456789"; *s; s++) crc = msp_crc8_dvb_s2(crc, (uint8_t)*s);
	CHECK(crc == 0xBC, "MSPv2 CRC check value");

	size_t n = msp_build_v1(f, MSP_RC, NULL, 0);
	CHECK(n == 6 && !memcmp(f, "$M<\x00\x69\x69", 6), "MSP_RC request bytes");

	for (int i = 0; i < FC_CHANNELS; i++) rc.us[i] = (uint16_t)(1000 + i * 50);
	rc.us[15] = 2500;                              // clamped to 2012
	n = msp_build_set_raw_rc(f, &rc);
	memset(&p, 0, sizeof(p));
	CHECK(n == 38 && feed_msp(&p, f, n) && p.m.cmd == MSP_SET_RAW_RC && p.m.dir == '<' && p.m.len == 32 &&
	      p.m.payload[0] == (1000 & 0xFF) && p.m.payload[30] == (2012 & 0xFF) && p.m.payload[31] == 2012 >> 8,
	      "MSP_SET_RAW_RC roundtrip with clamping");

	uint8_t pl2[3] = {1, 2, 3};
	n = msp_build_v2(f, 0x3001, pl2, 3);
	memset(&p, 0, sizeof(p));
	CHECK(feed_msp(&p, f, n) && p.m.v2 && p.m.cmd == 0x3001 && p.m.len == 3 && p.m.payload[2] == 3,
	      "MSPv2 roundtrip");

	// replies from the FC
	memset(&t, 0, sizeof(t));
	uint8_t att[] = {0x85, 0xFF, 0xC8, 0x01, 0x0E, 0x01};    // roll -12.3, pitch 45.6, yaw 270
	n = msp_reply(f, MSP_ATTITUDE, att, sizeof(att));
	memset(&p, 0, sizeof(p));
	CHECK(feed_msp(&p, f, n) && msp_decode(&p.m, &t) && fabsf(t.roll + 12.3f) < 0.01f &&
	      fabsf(t.pitch - 45.6f) < 0.01f && t.yaw == 270, "MSP_ATTITUDE");
	uint8_t an[] = {168, 0xD2, 0x04, 0, 0, 0xCE, 0x04, 0x90, 0x06};   // 16.8 V, 1234 mAh, 12.30 A, 16.80 V
	n = msp_reply(f, MSP_ANALOG, an, sizeof(an));
	CHECK(feed_msp(&p, f, n) && msp_decode(&p.m, &t) && fabsf(t.vbat - 16.8f) < 0.01f && t.mah == 1234 &&
	      fabsf(t.current - 12.3f) < 0.01f, "MSP_ANALOG");
	uint8_t st[11] = {0};
	st[6] = 0x01;                                  // flight mode flags bit 0: armed
	n = msp_reply(f, MSP_STATUS, st, sizeof(st));
	CHECK(feed_msp(&p, f, n) && msp_decode(&p.m, &t) && t.armed && t.have_status, "MSP_STATUS armed");
	uint8_t rcp[8] = {0xDC, 0x05, 0xE8, 0x03, 0xD0, 0x07, 0xDC, 0x05};     // 1500 1000 2000 1500
	n = msp_reply(f, MSP_RC, rcp, sizeof(rcp));
	CHECK(feed_msp(&p, f, n) && msp_decode(&p.m, &t) && t.rc_count == 4 && t.rc.us[1] == 1000 &&
	      t.rc.us[2] == 2000, "MSP_RC");

	// DisplayPort push from the FC: kept raw for forwarding
	uint8_t dp[] = {3, 5, 10, 0, 'B', 'A', 'T'};             // write string at row 5 col 10
	n = msp_reply(f, MSP_DISPLAYPORT, dp, sizeof(dp));
	CHECK(feed_msp(&p, f, n) && p.m.cmd == MSP_DISPLAYPORT && p.m.raw_len == n && !memcmp(p.m.raw, f, n) &&
	      !msp_decode(&p.m, &t), "DisplayPort frame kept raw, not decoded as telemetry");

	// bad checksum and junk
	unsigned bad = p.bad_ck;
	f[n - 1] ^= 0xFF;
	CHECK(!feed_msp(&p, f, n) && p.bad_ck == bad + 1, "bad checksum rejected");
	const uint8_t junk[] = "x$Mq$$M>";
	feed_msp(&p, junk, sizeof(junk) - 1);
	n = msp_reply(f, MSP_ATTITUDE, att, sizeof(att));
	memset(&p, 0, sizeof(p));
	feed_msp(&p, junk, sizeof(junk) - 4);
	CHECK(feed_msp(&p, f, n) && p.m.cmd == MSP_ATTITUDE && p.m.raw_len == n && !memcmp(p.m.raw, f, n),
	      "resyncs after junk, raw copy exact (%zu/%zu)", p.m.raw_len, n);
}

static void test_mux_companion(void) {
	struct mux_cfg c;
	struct mux m;
	struct fc_rc pilot, ai, fcrc;
	struct mux_out o;
	uint64_t t = 1000;

	mux_default_cfg(&c, MUX_COMPANION);
	c.ai_switch_ch = 6;                            // AUX3 on the pilot's ELRS radio
	mux_init(&m, &c);

	o = mux_step(&m, t);
	CHECK(!o.send && o.base == MUX_NONE, "A: nothing alive -> send nothing");

	rc_fill(&fcrc, 1500); fcrc.us[6] = 1000; fcrc.us[4] = 1900;   // armed, AI switch off
	mux_fc_rc(&m, &fcrc, t);
	o = mux_step(&m, t);
	CHECK(!o.send && o.base == MUX_FC_RC, "A: only the FC's receiver -> no echo");

	rc_fill(&ai, 1800); ai.us[4] = 1000; ai.us[2] = 2000;
	mux_ai(&m, &ai, t);
	o = mux_step(&m, t);
	CHECK(!o.send && !o.ai_active, "A: AI alive but switch off -> nothing");

	fcrc.us[6] = 1800;                             // pilot enables AI on the ELRS radio
	mux_fc_rc(&m, &fcrc, t);
	o = mux_step(&m, t);
	CHECK(o.send && o.ai_active && o.rc.us[0] == 1800 && o.rc.us[1] == 1800 && o.rc.us[3] == 1800,
	      "A: AI drives roll/pitch/yaw");
	CHECK(o.rc.us[2] == 1500 && o.rc.us[4] == 1900 && o.rc.us[6] == 1800,
	      "A: throttle, arm and the switch stay from the FC receiver (%u %u %u)", o.rc.us[2], o.rc.us[4], o.rc.us[6]);

	rc_fill(&pilot, 1400); pilot.us[4] = 1900; pilot.us[6] = 1000;
	mux_pilot(&m, &pilot, t);
	o = mux_step(&m, t);
	CHECK(o.send && o.base == MUX_PILOT && o.ai_active && o.rc.us[2] == 1400 && o.rc.us[0] == 1800,
	      "A: pilot over wfb is the base, AI still overlays (switch read from the FC)");

	t += 250;                                      // pilot over wfb silent
	mux_ai(&m, &ai, t);
	mux_fc_rc(&m, &fcrc, t);
	o = mux_step(&m, t);
	CHECK(o.send && o.base == MUX_FC_RC && o.ai_active, "A: pilot timeout -> FC receiver base, AI on");

	t += 250;                                      // AI silent too
	mux_fc_rc(&m, &fcrc, t);
	o = mux_step(&m, t);
	CHECK(!o.send && !o.ai_active, "A: AI timeout -> nothing sent");

	mux_ai(&m, &ai, t);
	t += 600;                                      // MSP_RC polling lost: switch unknown -> off
	mux_ai(&m, &ai, t);
	o = mux_step(&m, t);
	CHECK(!o.send && !o.ai_active, "A: stale FC channels -> AI off");

	ai.us[0] = 3000;
	mux_fc_rc(&m, &fcrc, t);
	mux_ai(&m, &ai, t);
	o = mux_step(&m, t);
	CHECK(o.rc.us[0] == 2012, "A: AI values clamped (%u)", o.rc.us[0]);

	// even a mask with every channel never hands the arm switch or the AI switch to the AI
	c.ai_mask = 0xFFFF;
	mux_init(&m, &c);
	rc_fill(&ai, 1000);                            // AI tries to disarm and to turn itself on/off
	mux_fc_rc(&m, &fcrc, t);
	mux_ai(&m, &ai, t);
	o = mux_step(&m, t);
	CHECK(o.ai_active && o.rc.us[4] == 1900 && o.rc.us[6] == 1800 && o.rc.us[2] == 1000,
	      "A: full mask: arm (%u) and AI switch (%u) stay with the pilot, throttle (%u) allowed",
	      o.rc.us[4], o.rc.us[6], o.rc.us[2]);
}

static void test_mux_receiver(void) {
	struct mux_cfg c;
	struct mux m;
	struct fc_rc pilot, ai;
	struct mux_out o;
	uint64_t t = 1000;

	mux_default_cfg(&c, MUX_RECEIVER);
	c.ai_switch_ch = 6;
	c.ai_switch_src = MUX_SWITCH_FC;               // ignored in mode B
	mux_init(&m, &c);
	CHECK(m.cfg.ai_switch_src == MUX_SWITCH_PILOT, "B: switch always from the pilot");

	o = mux_step(&m, t);
	CHECK(!o.send, "B: no pilot -> no frames (FC failsafe)");

	rc_fill(&pilot, 1500); pilot.us[4] = 1900; pilot.us[2] = 1300; pilot.us[6] = 1000;
	rc_fill(&ai, 1700);
	mux_pilot(&m, &pilot, t);
	mux_ai(&m, &ai, t);
	o = mux_step(&m, t);
	CHECK(o.send && o.base == MUX_PILOT && !o.ai_active && o.rc.us[0] == 1500, "B: pilot only while switch off");

	pilot.us[6] = 1900;
	mux_pilot(&m, &pilot, t);
	o = mux_step(&m, t);
	CHECK(o.ai_active && o.rc.us[0] == 1700 && o.rc.us[2] == 1300 && o.rc.us[4] == 1900, "B: AI overlay");

	t += 250;
	mux_ai(&m, &ai, t);
	o = mux_step(&m, t);
	CHECK(!o.send, "B: pilot lost -> frames stop even with AI (default)");

	c.ai_without_pilot = true;
	mux_init(&m, &c);
	mux_pilot(&m, &pilot, t);
	t += 250;
	mux_ai(&m, &ai, t);
	o = mux_step(&m, t);
	CHECK(o.send && o.base == MUX_HOLD && o.ai_active && o.rc.us[4] == 1900 && o.rc.us[2] == 1300 &&
	      o.rc.us[0] == 1700, "B opt-in: AI keeps flying, arm/throttle held from the last pilot frame");
	t += 250;
	o = mux_step(&m, t);
	CHECK(!o.send, "B opt-in: AI silent too -> frames stop");

	c.ai_without_pilot = true;
	mux_init(&m, &c);
	pilot.us[6] = 1000;                            // switch was off when the pilot link dropped
	mux_pilot(&m, &pilot, t);
	t += 250;
	mux_ai(&m, &ai, t);
	o = mux_step(&m, t);
	CHECK(!o.send, "B opt-in: AI was not enabled -> no hold");

	c.ai_switch_ch = -1;
	mux_init(&m, &c);
	pilot.us[6] = 2000;
	mux_pilot(&m, &pilot, t);
	mux_ai(&m, &ai, t);
	o = mux_step(&m, t);
	CHECK(o.send && !o.ai_active, "no switch channel configured -> AI never");
}

int main(void) {
	test_crsf();
	test_msp();
	test_mux_companion();
	test_mux_receiver();
	printf(fails ? "fcbridge_test: %d FAILED\n" : "fcbridge_test: all OK\n", fails);
	return fails != 0;
}
