# Architecture

## Board boot

| Init script | Source | What it does |
|---|---|---|
| `S21appinit` | overlay (replaces the SDK one) | runs `/oem` init scripts, waits for `/userdata`, loads camera/ISP/encoder kernel modules through a copy of `/oem/usr/ko/insmod_ko.sh` **without** its `insmod_wifi.sh` line; does **not** start `rkipc` |
| `S50sshd` | overlay | host key in `/userdata/ssh` (created on first boot), copies `authorized_keys` to `/root/.ssh`, fixes `/root` ownership, starts key-only sshd |
| `S50telnet` | overlay | disabled (no-op) |
| `S50usbdevice` | overlay | disabled: USB-C is a host port, adbd would only cost ~10 MB |
| `S95wfb` | overlay | cfg80211 + `8812au.ko` (with the TX power index), monitor mode, channel, TX power, then the wfb-ng processes below |
| `S96video` | overlay | starts `wfb_video` with the camera and adaptive-link options from `wfb.conf` |
| `S97fcbridge` | overlay | starts `fcbridge` when `FC_LINK` is `msp` or `crsf` |

Why `S21appinit` is replaced: both `rkipc` (its network module) and `insmod_wifi.sh` →
`rkwifi_server` start `wpa_supplicant` + `udhcpc` on any `wlan0` they see, which flips the 8812 out
of monitor mode. `rkipc` also holds the camera and ~9 MB of RAM.

## Processes on the board

| Process | Radio stream | Ports | RAM (RSS) |
|---|---|---|---|
| `wfb_video` | — | RTP → udp 127.0.0.1:5602; reports in on udp :5612 | ~6 MB (3 MB private) |
| `wfb_tx` video | 0x00 out | in udp :5602, control udp 127.0.0.1:8000 | ~1.4 MB |
| `wfb_rx` reports | 0xc0 in | → udp 127.0.0.1:5612 | ~1.8 MB |
| `wfb_tx` tunnel | 0x20 out | in udp :5801 | ~1.4 MB |
| `wfb_rx` tunnel | 0xa0 in | → udp 127.0.0.1:5800 | ~1.8 MB |
| `wfb_tun` | — | `wfb-tun` 10.5.0.2/24, udp 5800/5801 | ~0.5 MB |
| `sshd` | — | tcp :22 (reachable through the tunnel) | ~0.8 MB + per session |
| `fcbridge` (`FC_LINK` ≠ off) | — | UART3; pilot RC udp :5620, AI udp :5621, telemetry/OSD → udp :5623 | <1 MB |
| `wfb_rx` / `wfb_tx` FC link (`FC_LINK` ≠ off) | 0xc1 in / 0x41 out | → udp :5620 / in udp :5623 | ~1.8 / ~1.4 MB |

The low-rate receivers run with `wfb_rx -R 131072`: libpcap's default 2 MB capture ring made each
`wfb_rx` ~5 MB RSS. The capture filter is per link id + stream in the kernel, so the small ring is
enough.

## Radio streams

| Stream | Direction | Contents | MCS / FEC |
|---|---|---|---|
| 0x00 | board → PC | video RTP | ABR profile (MCS0–3, 8/16 or 8/12) |
| 0x20 | board → PC | IP tunnel | MCS1, 1/2 |
| 0xa0 | PC → board | IP tunnel | MCS0, 1/3, copies 3 ms apart |
| 0xc0 | PC → board | adaptive-link reports | MCS0, 1/3, copies 3 ms apart |
| 0xc1 | PC → board | pilot RC for the flight controller | MCS0, 1/3, copies 3 ms apart |
| 0x41 | board → PC | FC telemetry + OSD (DisplayPort) | MCS1, 1/2 |

0x00 / 0x20 / 0xa0 are the stock wfb-ng video and tunnel streams; 0xc0 is unused in stock wfb-ng.
All streams share the link id and the keys.

## Video pipeline (`wfb_video`)

```
rkaiq (ISP, sc3336 IQ file) → VI channel 0 (scaled to WxH, NV12, mirror/flip) → bind → VENC 0 (H.265/H.264 CBR)
    → GetStream → Annex-B split into NAL units → RTP (single NAL or FU, marker on the last packet of a frame)
    → udp 127.0.0.1:5602 → wfb_tx
```

- H.265 per RFC 7798 (FU type 49, PT 97), H.264 per RFC 6184 (FU-A, PT 96), 90 kHz timestamps from
  the encoder PTS.
- Rotation uses the VI channel's mirror/flip (`rk_aiq_uapi2_setMirrorFlip` returned OK but did
  nothing).
- `-o file` also writes the raw Annex-B stream, `-p 0` disables UDP (useful for local tests).
- The adaptive link runs in its own thread (`abr_io.c`) and calls back into the encoder.

## Memory

64 MB RAM: 16 MB CMA for the camera (`rk_dma_heap_cma=16M`; 720p H.265 uses 11.4 MB of it), the
rest for Linux (MemTotal 41.8 MB). With everything running and an ssh session ~16 MB are available.
With the SDK default of 24 MB CMA only ~9 MB were available.

Measured peak CMA use by sampling `/proc/meminfo` `CmaAllocated` every 0.2 s through a camera
restart (`/proc/rk_dma_heap/alloc_bitmap` shows the same). Raise the reserve before going above
720p.

## PC side

See [ground-station.md](ground-station.md): `wfb_rx` (video + stats) → `abr_feedback.py` → report
`wfb_tx`, tunnel `wfb_tx`/`wfb_rx`/`wfb_tun`, GStreamer viewer on udp 5600.
