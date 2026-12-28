# Adaptive link

The board changes the video MCS, the FEC ratio and the encoder bitrate together, following link
reports from the ground station. The decisions are made on the board, so the board also knows
what to do when the reports stop.

```
PC:    wfb_rx (video, stats every 200 ms) ─► gs/abr_feedback.py ─udp 5612─► wfb_tx (stream 0xc0, MCS0, 3× copies)
                                                                                │ radio
board: wfb_rx (stream 0xc0) ─udp 5612─► wfb_video (abr) ─┬─ encoder bitrate (RK_MPI_VENC_SetChnAttr)
                                                          └─ wfb_tx -C 8000: set_radio (MCS), set_fec (k/n)
```

## Report

One UDP text line per `wfb_rx` stats interval (200 ms):

```
fb seq=812 ms=200 pkts=50 frags=60 flost=3 lost=0 fec=2 snr=26 snrmin=19 rssi=-48
```

| Field | Meaning |
|---|---|
| `pkts` | radio packets heard on the video stream (0 → the PC hears no video) |
| `frags` / `flost` | FEC fragments expected / missing: channel loss before FEC |
| `fec` | packets rebuilt by FEC |
| `lost` | packets FEC could not rebuild: picture damage |
| `snr`, `snrmin`, `rssi` | best antenna; `snr=-1` when the interval had no per-antenna stats (unknown, not zero) |

## Profiles

`WFB_ABR_PROFILES` = `mcs:fec_k:fec_n:kbps:min_snr,...`, lowest first:

| | MCS | FEC | Bitrate | Min SNR |
|---|---|---|---|---|
| P0 (failsafe) | 0 | 8/16 | 1200 kbit/s | — |
| P1 | 1 | 8/12 | 3000 kbit/s | 10 dB |
| P2 | 2 | 8/12 | 5000 kbit/s | 14 dB |
| P3 | 3 | 8/12 | 7000 kbit/s | 20 dB |

Bitrates stay below what each MCS carries after FEC at 20 MHz with the radio's real efficiency.
The encoder's CBR is a ceiling: a static scene at a 7000 kbit/s target produces ~2.5 Mbit/s.

## Rules (`air/video/abr.c`, defaults in `abr_init()`)

- **Down immediately** (at most every 300 ms) on unrecoverable loss, smoothed pre-FEC loss above
  20 %, or smoothed SNR below the current profile's minimum. It jumps straight to the best profile
  the SNR allows.
  - Pre-FEC loss is an EMA over ~1 s: a single burst that FEC absorbs does not count.
  - SNR is an EMA (weight 0.3 per report).
- **Up one step** after the link stayed clean (loss ≤ 10 %, no unrecoverable loss, SNR ≥ next
  profile's minimum + 3 dB) for the current *hold*.
- **Backoff:** the hold is 3 s and doubles on every down step (6, 12, 24, max 30 s); after 30 s
  without a down step it goes back to 3 s. A marginal link doesn't see-saw between two profiles.
- **Failsafe P0** at start, when no report arrives for 1 s, or when the PC reports `pkts=0`.
- For 700 ms after a change loss is ignored: `set_fec` restarts the FEC session.
- On unrecoverable loss the encoder is asked for a keyframe (at most once per second).
- Order of changes: going up, radio capacity first, then bitrate; going down, bitrate first.
- Every 10 s the radio settings are pushed again in case `wfb_tx` was restarted.

Logs (`/tmp/video.log` on the board):

```
abr: P2 -> P1 (mcs 1, fec 8/12, 3000 kbps): weak signal: snr 13.8, loss 1.4%, lost 0
abr: P1 mcs 1 fec 8/12 3000 kbps | snr 13.7 (min 10) rssi -78, loss 1.5%, fec 0, lost 0 | fb 5.0/s, up hold 6 s
```

## Code

| File | What |
|---|---|
| `air/video/abr.h`, `abr.c` | pure decision logic: `abr_step(state, report_or_NULL, now_ms)` → profile index; no I/O, time passed in |
| `air/video/abr_io.c` | thread in `wfb_video`: report socket, `wfb_tx` control protocol (`tx_cmd.h` from wfb-ng), encoder callbacks, logs |
| `air/video/abr_test.c`, `abr_test.sh` | host unit test (ASan/UBSan): climbing, SNR and loss down-steps, settle time, burst tolerance, `snr=-1`, backoff growth/cap/reset, timeouts |
| `gs/abr_feedback.py` | PC side: parses `wfb_rx` IPC lines (`RX_ANT`, `PKT`), sends reports, prints the `rx:` summary |

`wfb_video` options: `-F fb_port -C wfb_tx_ctl_port -P profiles [-B bw] [-G long|short] [-S stbc] [-L ldpc]`
(`S96video` builds them from `wfb.conf`).

## Tests on the bench (2026-12-28)

1. **Fake reports** (`socat` on the board): climbs P0 → P3 at 3 s per step, falls back to P0 1 s
   after the reports stop.
2. **Real link, strong signal** (RSSI −47 dBm, SNR ~26 dB): ~5 reports/s arrive, the board climbs
   to P3 in ~10 s and holds it; occasional single steps down on real unrecoverable loss, back up
   after the hold. MCS changes are visible in the PC's `RX_ANT` lines.
3. **Weak signal** (board TX power index 1, PC adapter wrapped in foil; RSSI −73…−85 dBm, SNR 8–19 dB):
   - first version: the reports (PC → board, the weaker direction) dropped out before the video,
     the board fell to P0 on "no feedback" and climbed straight back to P3 → oscillation;
   - after sending each report 3× 3 ms apart, adding the backoff and raising P3 to 20 dB: reports
     steady at 5/s, steps driven by SNR (P2 → P1 → P0 and back), hold 3 → 6 → 12 s and reset after
     calm, no unrecoverable loss in the window.

Lowering only the board's TX power is not enough to test weak signal on a desk: the lowest index
reaches −57…−66 dBm, and SNR stays ~25 dB until RSSI approaches −70 dBm (at strong signal SNR is
limited by the transmitter's own quality, not by noise). Attenuate physically (distance, walls,
shielding) to test the SNR thresholds.

Not implemented: changing the resolution on the fly (needs recreating VI/VENC: ~1 s without video
and enough CMA).
