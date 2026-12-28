// Control-source arbitration (see mux.h).
#include "mux.h"

#include <string.h>

void mux_default_cfg(struct mux_cfg *c, enum mux_mode mode) {
	memset(c, 0, sizeof(*c));
	c->mode = mode;
	c->pilot_timeout_ms = 200;
	c->ai_timeout_ms = 200;
	c->fc_rc_timeout_ms = 500;
	c->ai_switch_ch = -1;
	c->ai_switch_min_us = 1700;
	c->ai_switch_src = mode == MUX_COMPANION ? MUX_SWITCH_FC : MUX_SWITCH_PILOT;
	c->ai_mask = 0x0B;        // AETR: roll, pitch, yaw; throttle stays with the pilot
	c->arm_ch = 4;            // AUX1
	c->ai_without_pilot = false;
}

void mux_init(struct mux *m, const struct mux_cfg *c) {
	memset(m, 0, sizeof(*m));
	m->cfg = *c;
	if (m->cfg.mode == MUX_RECEIVER) m->cfg.ai_switch_src = MUX_SWITCH_PILOT;
}

static bool switch_on(const struct mux *m, const struct fc_rc *rc) {
	int ch = m->cfg.ai_switch_ch;
	return ch >= 0 && ch < FC_CHANNELS && rc->us[ch] >= m->cfg.ai_switch_min_us;
}

void mux_pilot(struct mux *m, const struct fc_rc *rc, uint64_t now) {
	m->pilot = *rc;
	m->pilot_t = now;
	m->have_pilot = true;
	if (m->cfg.ai_switch_src == MUX_SWITCH_PILOT) m->ai_was_on = switch_on(m, rc);
}

void mux_ai(struct mux *m, const struct fc_rc *rc, uint64_t now) {
	m->ai = *rc;
	m->ai_t = now;
	m->have_ai = true;
}

void mux_fc_rc(struct mux *m, const struct fc_rc *rc, uint64_t now) {
	m->fc_rc = *rc;
	m->fc_rc_t = now;
	m->have_fc_rc = true;
}

static bool alive(bool have, uint64_t t, int timeout, uint64_t now) {
	return have && now - t <= (uint64_t)timeout;
}

struct mux_out mux_step(struct mux *m, uint64_t now) {
	struct mux_out o;
	const struct mux_cfg *c = &m->cfg;
	bool pilot_ok = alive(m->have_pilot, m->pilot_t, c->pilot_timeout_ms, now);
	bool ai_ok = alive(m->have_ai, m->ai_t, c->ai_timeout_ms, now);
	bool fc_ok = alive(m->have_fc_rc, m->fc_rc_t, c->fc_rc_timeout_ms, now);
	bool sw;

	memset(&o, 0, sizeof(o));
	for (int i = 0; i < FC_CHANNELS; i++) o.rc.us[i] = FC_US_MID;

	// where the non-AI channels come from
	if (pilot_ok) {
		o.base = MUX_PILOT;
		o.rc = m->pilot;
	} else if (c->mode == MUX_COMPANION && fc_ok) {
		o.base = MUX_FC_RC;
		o.rc = m->fc_rc;
	} else if (c->mode == MUX_RECEIVER && c->ai_without_pilot && m->have_pilot && m->ai_was_on && ai_ok) {
		o.base = MUX_HOLD;                     // last pilot frame (keeps arm and throttle as they were)
		o.rc = m->pilot;
	} else {
		o.base = MUX_NONE;
	}

	// AI enable switch
	if (c->ai_switch_src == MUX_SWITCH_FC) sw = fc_ok && switch_on(m, &m->fc_rc);
	else sw = o.base == MUX_HOLD ? m->ai_was_on : pilot_ok && switch_on(m, &m->pilot);

	o.ai_active = ai_ok && sw && o.base != MUX_NONE;
	if (o.ai_active) {
		for (int i = 0; i < FC_CHANNELS; i++) {
			if (!(c->ai_mask & (1u << i)) || i == c->arm_ch || i == c->ai_switch_ch) continue;
			o.rc.us[i] = fc_clamp_us(m->ai.us[i]);
		}
	}

	if (c->mode == MUX_COMPANION)
		o.send = pilot_ok || o.ai_active;      // echoing the FC's own receiver would only add latency
	else
		o.send = o.base != MUX_NONE;
	return o;
}
