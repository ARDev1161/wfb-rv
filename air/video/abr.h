// Adaptive bitrate / link profile controller for wfb_video.
//
// The ground station sends one feedback report per wfb_rx stats interval (gs/abr_feedback.py,
// over the wfb-ng return stream). The controller picks a link profile (MCS, FEC k/n, encoder
// bitrate) from an ascending table:
//   - down at once (rate-limited) on unrecoverable loss, high smoothed pre-FEC loss or SNR below the
//     current profile's minimum; straight to the lowest profile whose SNR minimum is met;
//   - up one step after the link stayed clean for the current hold with SNR above the next
//     profile's minimum + up_margin_db; the hold starts at up_hold_ms and doubles on every down
//     step (up to up_hold_max_ms), back to up_hold_ms after calm_ms without a down step - so a
//     marginal link doesn't see-saw between two profiles;
//   - to profile 0 (failsafe) when feedback stops for timeout_ms or the ground hears nothing.
// abr_step() is pure (no I/O, time passed in) so it is unit-tested on the host (abr_test.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define ABR_MAX_PROFILES 8

struct abr_profile {
	int mcs, k, n, kbps;
	int snr;              // minimum smoothed SNR (dB) to stay on this profile
};

struct abr_fb {           // one ground report = one wfb_rx stats interval
	uint32_t seq;
	int ms;               // interval length
	int pkts;             // radio packets heard on the video stream
	int frags, flost;     // FEC fragments expected / missing (pre-FEC channel loss)
	int lost;             // packets lost after FEC (picture damage)
	int fec;              // packets recovered by FEC
	int snr, snrmin, rssi;// best antenna: avg SNR, min SNR (dB), avg RSSI (dBm)
};

struct abr_params {
	int timeout_ms;       // no feedback this long -> failsafe
	int settle_ms;        // ignore loss right after a profile change (FEC session restart)
	int down_gap_ms;      // min time between two down steps
	int up_hold_ms;       // clean link this long before one up step (base)
	int up_hold_max_ms;   // cap of the doubled hold after repeated down steps
	int calm_ms;          // no down step this long -> hold back to up_hold_ms
	int up_margin_db;     // SNR headroom over the next profile's minimum
	double loss_down;     // smoothed pre-FEC loss ratio that forces a down step
	double loss_up;       // max smoothed pre-FEC loss ratio that still allows going up
	double loss_alpha;    // EMA weight of one report (~1 s window at 5 reports/s)
};

struct abr {
	struct abr_profile prof[ABR_MAX_PROFILES];
	int nprof, cur;
	struct abr_params p;
	uint64_t last_fb, last_change, good_since, last_down;
	int hold_ms;          // current up hold (backoff)
	double snr_ema;
	double frags_ema, flost_ema;   // pre-FEC loss, smoothed: single bursts are FEC's job
	bool have_snr, linked;
	bool idr;             // out: picture damaged, ask the encoder for an IDR
	char why[96];         // out: reason of the last change
};

void abr_init(struct abr *a);
// "mcs:k:n:kbps:snr,..." lowest (failsafe) first; returns number of profiles or -1
int abr_parse_profiles(struct abr *a, const char *spec);
// "fb seq=.. ms=.. pkts=.. frags=.. flost=.. lost=.. fec=.. snr=.. snrmin=.. rssi=.."; 0 = ok
int abr_parse_fb(const char *msg, struct abr_fb *fb);
// fb == NULL: periodic tick without a report. Returns the profile index to use.
int abr_step(struct abr *a, const struct abr_fb *fb, uint64_t now_ms);

// I/O side (abr_io.c): feedback socket, wfb_tx control port, encoder callbacks.
struct abr_io_cfg {
	int fb_port;          // UDP 127.0.0.1 port the return-stream wfb_rx forwards to
	int txctl_port;       // wfb_tx -C port (video stream)
	int bw, stbc;         // radio settings kept constant while MCS changes
	bool ldpc, short_gi;
	void (*set_bitrate)(int kbps);
	void (*request_idr)(void);
	volatile bool *quit;
};
int abr_io_start(struct abr *a, const struct abr_io_cfg *cfg);
void abr_io_stop(void);
