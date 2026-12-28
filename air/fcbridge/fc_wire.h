// UDP packets between the PC / AI programs and fcbridge (see docs/fc-link.md).
//
// RC (to fcbridge: pilot over wfb-ng, or AI on the local API), 38 bytes, little endian:
//   'R' 'C' ver=1 flags seq:u16 ch[16]:u16 (microseconds, 988..2012)
//
// From fcbridge (to the PC over wfb-ng, and telemetry also to the AI telemetry port):
//   "tm k=v k=v ...\n"   text telemetry line, ~5 Hz
//   "OSD" + one or more raw MSP DisplayPort frames ('$M>' ... cmd 182 ...)
#pragma once
#include <stdint.h>
#include <string.h>

#include "fc_types.h"

#define FC_RC_MAGIC0 'R'
#define FC_RC_MAGIC1 'C'
#define FC_RC_VER    1
#define FC_RC_LEN    (6 + 2 * FC_CHANNELS)

static inline int fc_rc_pack(uint8_t *out, const struct fc_rc *rc, uint16_t seq, uint8_t flags) {
	out[0] = FC_RC_MAGIC0; out[1] = FC_RC_MAGIC1; out[2] = FC_RC_VER; out[3] = flags;
	out[4] = (uint8_t)seq; out[5] = (uint8_t)(seq >> 8);
	for (int i = 0; i < FC_CHANNELS; i++) {
		out[6 + 2 * i] = (uint8_t)rc->us[i];
		out[7 + 2 * i] = (uint8_t)(rc->us[i] >> 8);
	}
	return FC_RC_LEN;
}

// returns 0 on success
static inline int fc_rc_unpack(const uint8_t *in, int len, struct fc_rc *rc, uint16_t *seq) {
	if (len < FC_RC_LEN || in[0] != FC_RC_MAGIC0 || in[1] != FC_RC_MAGIC1 || in[2] != FC_RC_VER) return -1;
	if (seq) *seq = (uint16_t)(in[4] | in[5] << 8);
	for (int i = 0; i < FC_CHANNELS; i++) rc->us[i] = fc_clamp_us(in[6 + 2 * i] | in[7 + 2 * i] << 8);
	return 0;
}
