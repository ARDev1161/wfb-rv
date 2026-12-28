// Common types of the flight-controller link (see docs/fc-link.md).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define FC_CHANNELS 16
#define FC_US_MIN 988
#define FC_US_MID 1500
#define FC_US_MAX 2012

// RC channels in microseconds (988..2012), independent of the wire protocol.
struct fc_rc {
	uint16_t us[FC_CHANNELS];
};

// Telemetry in a protocol-independent form. A field is valid when its have_* flag is set.
struct fc_telem {
	bool have_battery, have_attitude, have_gps, have_alt, have_mode, have_rc, have_status;
	float vbat;          // V
	float current;       // A
	uint32_t mah;        // consumed
	uint8_t battery_pct; // CRSF only (0 if unknown)
	float roll, pitch, yaw;  // degrees
	int32_t lat, lon;    // degrees * 1e7
	float gps_alt_m;     // GPS altitude, m (have_gps)
	float alt_m;         // baro/estimated altitude, m (have_alt)
	float speed_ms;      // ground speed m/s
	float course;        // degrees
	uint8_t sats, gps_fix;
	float vario;         // m/s
	char mode[16];       // flight mode text (CRSF) or "" (MSP: see flags)
	uint32_t mode_flags; // MSP_STATUS box flags (bit 0 = armed in Betaflight)
	bool armed;
	struct fc_rc rc;     // channels the FC currently uses from its own receiver (MSP_RC)
	uint8_t rc_count;
};

static inline uint16_t fc_clamp_us(int v) {
	return v < FC_US_MIN ? FC_US_MIN : v > FC_US_MAX ? FC_US_MAX : (uint16_t)v;
}
