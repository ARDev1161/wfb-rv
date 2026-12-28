// MSP codec (see msp.h).
#include "msp.h"

#include <string.h>

uint8_t msp_crc8_dvb_s2(uint8_t crc, uint8_t b) {
	crc ^= b;
	for (int i = 0; i < 8; i++) crc = crc & 0x80 ? (uint8_t)(crc << 1) ^ 0xD5 : (uint8_t)(crc << 1);
	return crc;
}

size_t msp_build_v1(uint8_t *out, uint8_t cmd, const uint8_t *payload, uint8_t len) {
	uint8_t ck = len ^ cmd;
	out[0] = '$'; out[1] = 'M'; out[2] = '<'; out[3] = len; out[4] = cmd;
	for (unsigned i = 0; i < len; i++) { out[5 + i] = payload[i]; ck ^= payload[i]; }
	out[5 + len] = ck;
	return 6u + len;
}

size_t msp_build_v2(uint8_t *out, uint16_t cmd, const uint8_t *payload, uint16_t len) {
	uint8_t crc = 0;
	out[0] = '$'; out[1] = 'X'; out[2] = '<';
	out[3] = 0;                                   // flag
	out[4] = (uint8_t)cmd; out[5] = (uint8_t)(cmd >> 8);
	out[6] = (uint8_t)len; out[7] = (uint8_t)(len >> 8);
	memcpy(out + 8, payload, len);
	for (size_t i = 3; i < 8u + len; i++) crc = msp_crc8_dvb_s2(crc, out[i]);
	out[8 + len] = crc;
	return 9u + len;
}

size_t msp_build_set_raw_rc(uint8_t *out, const struct fc_rc *rc) {
	uint8_t pl[2 * FC_CHANNELS];
	for (int i = 0; i < FC_CHANNELS; i++) {
		uint16_t v = fc_clamp_us(rc->us[i]);
		pl[2 * i] = (uint8_t)v;
		pl[2 * i + 1] = (uint8_t)(v >> 8);
	}
	return msp_build_v1(out, MSP_SET_RAW_RC, pl, sizeof(pl));
}

enum { S_IDLE, S_PROTO, S_DIR, S_V1_SIZE, S_V1_CMD, S_V2_HDR, S_PAYLOAD, S_CK };

static void raw_add(struct msp_parser *p, uint8_t b) {
	if (p->m.raw_len < sizeof(p->m.raw)) p->m.raw[p->m.raw_len++] = b;
}

bool msp_parse_byte(struct msp_parser *p, uint8_t b) {
	struct msp_msg *m = &p->m;
	switch (p->state) {
	case S_IDLE:
		if (b == '$') { m->raw_len = 0; raw_add(p, b); p->state = S_PROTO; }
		return false;
	case S_PROTO:
		if (b == 'M' || b == 'X') { m->v2 = b == 'X'; raw_add(p, b); p->state = S_DIR; }
		else if (b == '$') { m->raw_len = 0; raw_add(p, b); }   // restart on a repeated '$'
		else p->state = S_IDLE;
		return false;
	case S_DIR:
		if (b != '<' && b != '>' && b != '!') { p->state = S_IDLE; return false; }
		m->dir = (char)b;
		raw_add(p, b);
		p->pos = 0;
		p->ck = 0;
		p->state = m->v2 ? S_V2_HDR : S_V1_SIZE;
		return false;
	case S_V1_SIZE:
		raw_add(p, b);
		m->len = b;
		p->ck = b;
		p->state = S_V1_CMD;
		return false;
	case S_V1_CMD:
		raw_add(p, b);
		m->cmd = b;
		p->ck ^= b;
		p->pos = 0;
		p->state = m->len ? S_PAYLOAD : S_CK;
		return false;
	case S_V2_HDR:
		raw_add(p, b);
		p->hdr[p->pos++] = b;
		p->ck = msp_crc8_dvb_s2(p->ck, b);
		if (p->pos == 5) {
			m->cmd = (uint16_t)(p->hdr[1] | p->hdr[2] << 8);
			m->len = (uint16_t)(p->hdr[3] | p->hdr[4] << 8);
			if (m->len > MSP_MAX_PAYLOAD) { p->too_long++; p->state = S_IDLE; return false; }
			p->pos = 0;
			p->state = m->len ? S_PAYLOAD : S_CK;
		}
		return false;
	case S_PAYLOAD:
		raw_add(p, b);
		m->payload[p->pos++] = b;
		p->ck = m->v2 ? msp_crc8_dvb_s2(p->ck, b) : p->ck ^ b;
		if (p->pos == m->len) p->state = S_CK;
		return false;
	case S_CK:
		raw_add(p, b);
		p->state = S_IDLE;
		if (b != p->ck) { p->bad_ck++; return false; }
		return true;
	}
	p->state = S_IDLE;
	return false;
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

bool msp_decode(const struct msp_msg *m, struct fc_telem *t) {
	const uint8_t *p = m->payload;
	unsigned n = m->len;
	if (m->dir != '>') return false;
	switch (m->cmd) {
	case MSP_RC:
		t->rc_count = (uint8_t)(n / 2 > FC_CHANNELS ? FC_CHANNELS : n / 2);
		for (unsigned i = 0; i < t->rc_count; i++) t->rc.us[i] = le16(p + 2 * i);
		t->have_rc = true;
		return true;
	case MSP_ATTITUDE:
		if (n < 6) return false;
		t->roll = (int16_t)le16(p) / 10.0f;
		t->pitch = (int16_t)le16(p + 2) / 10.0f;
		t->yaw = (int16_t)le16(p + 4);
		t->have_attitude = true;
		return true;
	case MSP_ANALOG:
		if (n < 7) return false;
		t->vbat = p[0] / 10.0f;
		t->mah = le16(p + 1);
		t->current = (int16_t)le16(p + 5) / 100.0f;
		if (n >= 9) t->vbat = le16(p + 7) / 100.0f;   // Betaflight 4.x: precise voltage
		t->have_battery = true;
		return true;
	case MSP_BATTERY_STATE:
		if (n < 9) return false;
		t->vbat = p[3] / 10.0f;
		t->mah = le16(p + 4);
		t->current = le16(p + 6) / 100.0f;
		if (n >= 11) t->vbat = le16(p + 9) / 100.0f;
		t->have_battery = true;
		return true;
	case MSP_STATUS:
		if (n < 10) return false;
		t->mode_flags = le32(p + 6);
		t->armed = t->mode_flags & 1;
		t->have_status = true;
		return true;
	case MSP_RAW_GPS:
		if (n < 16) return false;
		t->gps_fix = p[0];
		t->sats = p[1];
		t->lat = (int32_t)le32(p + 2);
		t->lon = (int32_t)le32(p + 6);
		t->gps_alt_m = le16(p + 10);
		t->speed_ms = le16(p + 12) / 100.0f;
		t->course = le16(p + 14) / 10.0f;
		t->have_gps = true;
		return true;
	case MSP_ALTITUDE:
		if (n < 6) return false;
		t->alt_m = (int32_t)le32(p) / 100.0f;
		t->vario = (int16_t)le16(p + 4) / 100.0f;
		t->have_alt = true;
		return true;
	default:
		return false;
	}
}
