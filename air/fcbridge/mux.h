// Control-source arbitration for the flight-controller link (pure logic, time passed in).
//
// Sources: the pilot over wfb-ng (radio on the PC as a USB joystick) and AI code. The pilot always
// wins; AI only drives the channels in ai_mask, only while its enable switch is on, never the arm
// channel. A source counts as alive while fresh frames arrive within its timeout.
//
// Mode A (companion, MSP Override): the FC flies on its own receiver; what we send only applies to
// the override channels while the FC's MSP OVERRIDE mode is on. The AI switch is read from the
// FC's own receiver channels (MSP_RC) or from the pilot channels. No live source -> send nothing.
//
// Mode B (receiver, CRSF): we are the FC's only receiver. The AI switch is read from the pilot
// channels. No live pilot -> send nothing (the FC's failsafe takes over), unless ai_without_pilot
// lets an already enabled AI keep flying (opt-in, e.g. for an autonomous return).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "fc_types.h"

enum mux_mode { MUX_COMPANION, MUX_RECEIVER };
enum mux_switch_src { MUX_SWITCH_FC, MUX_SWITCH_PILOT };
enum mux_base { MUX_NONE, MUX_PILOT, MUX_FC_RC, MUX_HOLD };

struct mux_cfg {
	enum mux_mode mode;
	int pilot_timeout_ms;      // default 200
	int ai_timeout_ms;         // default 200
	int fc_rc_timeout_ms;      // default 500 (MSP_RC polling)
	int ai_switch_ch;          // channel index (0-based) enabling AI; -1 = AI never
	int ai_switch_min_us;      // switch on at or above this value (default 1700)
	enum mux_switch_src ai_switch_src;  // mode A: FC (default) or pilot; mode B: always pilot
	uint16_t ai_mask;          // bit i: AI may drive channel i (default: roll, pitch, yaw = 0b1011)
	int arm_ch;                // channel index of the arm switch (never from AI); default 4 (AUX1)
	bool ai_without_pilot;     // mode B only: keep an enabled AI flying when the pilot link drops
};

struct mux_out {
	bool send;                 // false: send nothing this tick
	struct fc_rc rc;
	enum mux_base base;        // where the non-AI channels come from
	bool ai_active;            // AI channels applied
};

struct mux {
	struct mux_cfg cfg;
	struct fc_rc pilot, ai, fc_rc;
	uint64_t pilot_t, ai_t, fc_rc_t;
	bool have_pilot, have_ai, have_fc_rc;
	bool ai_was_on;            // AI switch state at the last pilot frame (mode B hold)
};

void mux_default_cfg(struct mux_cfg *c, enum mux_mode mode);
void mux_init(struct mux *m, const struct mux_cfg *c);
void mux_pilot(struct mux *m, const struct fc_rc *rc, uint64_t now_ms);
void mux_ai(struct mux *m, const struct fc_rc *rc, uint64_t now_ms);
void mux_fc_rc(struct mux *m, const struct fc_rc *rc, uint64_t now_ms);  // FC's own receiver (mode A)
struct mux_out mux_step(struct mux *m, uint64_t now_ms);
