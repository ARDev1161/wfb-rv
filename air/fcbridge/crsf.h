// CRSF (Crossfire / ExpressLRS serial protocol) as seen by a flight controller.
//
// Frame: [addr][len][type][payload...][crc8]; len = 1 (type) + payload + 1 (crc);
// crc8 = poly 0xD5 over type + payload. The air unit plays the receiver in mode B.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "fc_types.h"

#define CRSF_ADDR_FC          0xC8   // flight controller (also the sync byte)
#define CRSF_ADDR_RADIO       0xEA   // handset
#define CRSF_ADDR_RECEIVER    0xEC
#define CRSF_MAX_FRAME        64     // addr + len + up to 62

#define CRSF_TYPE_GPS         0x02
#define CRSF_TYPE_VARIO       0x07
#define CRSF_TYPE_BATTERY     0x08
#define CRSF_TYPE_LINK_STATS  0x14
#define CRSF_TYPE_RC_CHANNELS 0x16
#define CRSF_TYPE_ATTITUDE    0x1E
#define CRSF_TYPE_FLIGHT_MODE 0x21

struct crsf_link_stats {
	uint8_t up_rssi1, up_rssi2;   // dBm, positive (= -dBm)
	uint8_t up_lq;                // 0..100 %
	int8_t up_snr;                // dB
	uint8_t active_ant, rf_mode, up_tx_power;
	uint8_t down_rssi, down_lq;
	int8_t down_snr;
};

uint8_t crsf_crc8(const uint8_t *p, size_t n);

// µs <-> CRSF ticks, same mapping as Betaflight (172 -> 988, 992 -> 1500, 1811 -> 2012).
uint16_t crsf_us_to_ticks(uint16_t us);
uint16_t crsf_ticks_to_us(uint16_t ticks);

// Build frames into out (>= CRSF_MAX_FRAME bytes); return the frame length.
size_t crsf_build_rc(uint8_t *out, const struct fc_rc *rc);
size_t crsf_build_link_stats(uint8_t *out, const struct crsf_link_stats *ls);

// Incremental parser: feed bytes, get complete frames with a valid CRC.
struct crsf_parser {
	uint8_t buf[CRSF_MAX_FRAME];
	size_t n;
	unsigned bad_crc, resync;
};
// Feeds one byte; returns the frame length when buf holds a complete valid frame, else 0.
size_t crsf_parse_byte(struct crsf_parser *p, uint8_t b);

// Decode the frame in buf (from the parser) into telemetry / channels.
// Returns the frame type if something was decoded, 0 otherwise.
int crsf_decode(const uint8_t *frame, size_t len, struct fc_telem *t, struct fc_rc *rc_out);
