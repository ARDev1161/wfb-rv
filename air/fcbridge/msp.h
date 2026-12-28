// MSP (MultiWii Serial Protocol) as used by Betaflight, for mode A (companion on a free UART).
//
// v1: '$' 'M' dir  size cmd  payload  xor(size, cmd, payload)
// v2: '$' 'X' dir  flag cmd16 size16 payload  crc8_dvb_s2(flag .. payload)
// dir: '<' to the FC, '>' from the FC (replies and pushes such as DisplayPort), '!' error.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fc_types.h"

#define MSP_STATUS        101
#define MSP_RAW_GPS       106
#define MSP_RC            105
#define MSP_ATTITUDE      108
#define MSP_ALTITUDE      109
#define MSP_ANALOG        110
#define MSP_BATTERY_STATE 130
#define MSP_DISPLAYPORT   182
#define MSP_SET_RAW_RC    200

#define MSP_MAX_PAYLOAD   256

uint8_t msp_crc8_dvb_s2(uint8_t crc, uint8_t b);

// Build a v1 request (cmd < 256) or a v2 request (any cmd) to the FC; return the frame length.
size_t msp_build_v1(uint8_t *out, uint8_t cmd, const uint8_t *payload, uint8_t len);
size_t msp_build_v2(uint8_t *out, uint16_t cmd, const uint8_t *payload, uint16_t len);
// MSP_SET_RAW_RC with all FC_CHANNELS channels (out >= 6 + 2*FC_CHANNELS bytes).
size_t msp_build_set_raw_rc(uint8_t *out, const struct fc_rc *rc);

struct msp_msg {
	bool v2;
	char dir;            // '<', '>' or '!'
	uint16_t cmd;
	uint16_t len;
	uint8_t payload[MSP_MAX_PAYLOAD];
	// the whole frame, for forwarding as is (DisplayPort -> ground)
	uint8_t raw[MSP_MAX_PAYLOAD + 9];
	size_t raw_len;
};

struct msp_parser {
	int state;
	struct msp_msg m;
	uint16_t pos, need;
	uint8_t ck;
	uint8_t hdr[5];
	unsigned bad_ck, too_long;
};

// Feed one byte; returns true when parser->m holds a complete message with a good checksum.
bool msp_parse_byte(struct msp_parser *p, uint8_t b);

// Decode replies into telemetry; returns true if the message was understood.
bool msp_decode(const struct msp_msg *m, struct fc_telem *t);
