// CRSF codec (see crsf.h).
#include "crsf.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

uint8_t crsf_crc8(const uint8_t *p, size_t n) {
	uint8_t crc = 0;
	while (n--) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++) crc = crc & 0x80 ? (uint8_t)(crc << 1) ^ 0xD5 : (uint8_t)(crc << 1);
	}
	return crc;
}

// Betaflight: us = ticks * 0.62477 + 881 (= ticks * 1024 / 1639 + 881), truncated.
uint16_t crsf_ticks_to_us(uint16_t ticks) {
	return (uint16_t)(ticks * 1024u / 1639u + 881u);
}

// CRSF/ELRS convention: ticks = 992 + floor((us - 1500) * 8 / 5): 988 -> 172, 1500 -> 992,
// 2012 -> 1811, and Betaflight's decode above gives back exactly the same us for 988..2012.
uint16_t crsf_us_to_ticks(uint16_t us) {
	int d = (fc_clamp_us(us) - 1500) * 8;
	return (uint16_t)(992 + (d >= 0 ? d / 5 : -((-d + 4) / 5)));
}

static size_t finish(uint8_t *out, uint8_t type, size_t payload) {
	out[0] = CRSF_ADDR_FC;
	out[1] = (uint8_t)(payload + 2);
	out[2] = type;
	out[3 + payload] = crsf_crc8(out + 2, payload + 1);
	return payload + 4;
}

size_t crsf_build_rc(uint8_t *out, const struct fc_rc *rc) {
	uint8_t *p = out + 3;
	uint32_t acc = 0;
	int bits = 0;
	memset(p, 0, 22);
	for (int i = 0; i < FC_CHANNELS; i++) {
		acc |= (uint32_t)(crsf_us_to_ticks(rc->us[i]) & 0x7FF) << bits;
		bits += 11;
		while (bits >= 8) {
			*p++ = (uint8_t)acc;
			acc >>= 8;
			bits -= 8;
		}
	}
	return finish(out, CRSF_TYPE_RC_CHANNELS, 22);
}

size_t crsf_build_link_stats(uint8_t *out, const struct crsf_link_stats *ls) {
	uint8_t *p = out + 3;
	p[0] = ls->up_rssi1;
	p[1] = ls->up_rssi2;
	p[2] = ls->up_lq;
	p[3] = (uint8_t)ls->up_snr;
	p[4] = ls->active_ant;
	p[5] = ls->rf_mode;
	p[6] = ls->up_tx_power;
	p[7] = ls->down_rssi;
	p[8] = ls->down_lq;
	p[9] = (uint8_t)ls->down_snr;
	return finish(out, CRSF_TYPE_LINK_STATS, 10);
}

static bool is_addr(uint8_t b) {
	return b == CRSF_ADDR_FC || b == CRSF_ADDR_RADIO || b == CRSF_ADDR_RECEIVER || b == 0xEE;
}

size_t crsf_parse_byte(struct crsf_parser *p, uint8_t b) {
	if (p->n == 0) {
		if (is_addr(b)) p->buf[p->n++] = b;        // frames start with a known address byte
		else p->resync++;
		return 0;
	}
	if (p->n == 1 && (b < 2 || b > CRSF_MAX_FRAME - 2)) {   // impossible length
		p->n = 0;
		p->resync++;
		return crsf_parse_byte(p, b);
	}
	p->buf[p->n++] = b;
	if (p->n < (size_t)p->buf[1] + 2) return 0;
	size_t len = p->n;
	p->n = 0;
	if (crsf_crc8(p->buf + 2, len - 3) == p->buf[len - 1]) return len;
	// bad CRC: the real frame may start inside what we took; re-feed from the next address byte
	p->bad_crc++;
	uint8_t tail[CRSF_MAX_FRAME];
	size_t k = 1;
	while (k < len && !is_addr(p->buf[k])) k++;
	size_t tn = len - k;
	memcpy(tail, p->buf + k, tn);
	size_t got = 0;
	for (size_t i = 0; i < tn; i++) {
		size_t r = crsf_parse_byte(p, tail[i]);
		if (r) got = r;                            // a frame completed inside the tail
	}
	return got;
}

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be24(const uint8_t *p) { return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

int crsf_decode(const uint8_t *f, size_t len, struct fc_telem *t, struct fc_rc *rc_out) {
	if (len < 4) return 0;
	uint8_t type = f[2];
	const uint8_t *p = f + 3;
	size_t n = len - 4;   // payload length
	const float rad10k = 180.0f / (float)M_PI / 10000.0f;
	switch (type) {
	case CRSF_TYPE_BATTERY:
		if (n < 8) return 0;
		t->vbat = be16(p) / 10.0f;
		t->current = be16(p + 2) / 10.0f;
		t->mah = be24(p + 4);
		t->battery_pct = p[7];
		t->have_battery = true;
		return type;
	case CRSF_TYPE_ATTITUDE:
		if (n < 6) return 0;
		t->pitch = (int16_t)be16(p) * rad10k;
		t->roll = (int16_t)be16(p + 2) * rad10k;
		t->yaw = (int16_t)be16(p + 4) * rad10k;
		t->have_attitude = true;
		return type;
	case CRSF_TYPE_GPS:
		if (n < 15) return 0;
		t->lat = (int32_t)be32(p);
		t->lon = (int32_t)be32(p + 4);
		t->speed_ms = be16(p + 8) / 10.0f / 3.6f;      // km/h * 10
		t->course = be16(p + 10) / 100.0f;
		t->gps_alt_m = (float)be16(p + 12) - 1000.0f;
		t->sats = p[14];
		t->have_gps = true;
		return type;
	case CRSF_TYPE_VARIO:
		if (n < 2) return 0;
		t->vario = (int16_t)be16(p) / 100.0f;
		return type;
	case CRSF_TYPE_FLIGHT_MODE: {
		size_t k = 0;
		while (k < n && k < sizeof(t->mode) - 1 && p[k]) { t->mode[k] = (char)p[k]; k++; }
		t->mode[k] = 0;
		t->have_mode = true;
		return type;
	}
	case CRSF_TYPE_RC_CHANNELS: {
		if (n < 22 || !rc_out) return 0;
		uint32_t acc = 0;
		int bits = 0, ch = 0;
		for (size_t i = 0; i < 22 && ch < FC_CHANNELS; i++) {
			acc |= (uint32_t)p[i] << bits;
			bits += 8;
			while (bits >= 11 && ch < FC_CHANNELS) {
				rc_out->us[ch++] = crsf_ticks_to_us(acc & 0x7FF);
				acc >>= 11;
				bits -= 11;
			}
		}
		return type;
	}
	default:
		return 0;
	}
}
