# Configuration reference

## Board: `wfb.conf`

Defaults: `/etc/wfb/wfb.conf` (source: `sdk/overlay/overlay-wfb/etc/wfb/wfb.conf`).
Overrides: `/userdata/wfb/wfb.conf`, same shell syntax, sourced after the defaults by `S95wfb` and
`S96video`; survives reflashing. `tools/push-key.sh` writes `WFB_LINK_ID` there.

### Radio (must match the PC)

| Parameter | Default | Meaning |
|---|---|---|
| `WFB_CHANNEL` | 165 | 5825 MHz |
| `WFB_BANDWIDTH` | 20 | 20 or 40 MHz (40 → HT40+) |
| `WFB_MCS` | 1 | video MCS before the adaptive link takes over (fixed if ABR is off) |
| `WFB_STBC` / `WFB_LDPC` | 1 / 1 | radiotap flags for all board transmitters |
| `WFB_GI` | long | `long` / `short` guard interval |
| `WFB_TXPWR_IDX` | 20 | driver power index 1..63, ~0.5 dB per step, **not dBm**. Applied at module load (`rtw_tx_pwr_idx_override`) and via `iw` on every radio start. 0 means "driver default" = full power: don't use it. Bench: 1 |
| `WFB_LINK_ID` | 0x7505d6 | 24-bit link id; stock "default" in the image, the rig's random id from `keys/link.conf` in `/userdata` |
| `WFB_KEY` | /userdata/wfb/drone.key | link key; no key → no transmit |
| `WFB_LOG` | /tmp/wfb.log | `S95wfb` log |

### Video stream

| Parameter | Default | Meaning |
|---|---|---|
| `WFB_VIDEO_ENABLE` | 1 | start the video `wfb_tx` |
| `WFB_VIDEO_PORT` | 5602 | UDP input of the video `wfb_tx` (wfb_video sends RTP here) |
| `WFB_VIDEO_STREAM` | 0 | radio stream id (stock wfb-ng video) |
| `WFB_VIDEO_FEC_K` / `_N` | 8 / 12 | FEC before ABR takes over |
| `WFB_VIDEO_CTL_PORT` | 8000 | `wfb_tx -C` control port (used by the adaptive link, `wfb_tx_cmd`) |

### Camera (`S96video` → `wfb_video`)

| Parameter | Default | Meaning |
|---|---|---|
| `WFB_CAMERA_ENABLE` | 1 | start `wfb_video` |
| `WFB_CAMERA_CODEC` | h265 | `h265` (RTP PT 97) / `h264` (PT 96) |
| `WFB_CAMERA_WIDTH` × `_HEIGHT` | 1280 × 720 | any size up to 2304×1296 (ISP scaling). Above 720p raise the CMA reserve first (below) |
| `WFB_CAMERA_FPS` | 30 | up to 30 |
| `WFB_CAMERA_KBPS` | 3000 | CBR bitrate when ABR is off (with ABR the profile sets it) |
| `WFB_CAMERA_GOP` | 30 | frames between keyframes (1 s: fast recovery after loss) |
| `WFB_CAMERA_MTU` | 1400 | RTP packet size |
| `WFB_CAMERA_ROTATE` | 180 | `0` / `180` / `mirror` / `flip` (VI channel mirror/flip) |

### Adaptive link (see [adaptive-link.md](adaptive-link.md))

| Parameter | Default | Meaning |
|---|---|---|
| `WFB_ABR_ENABLE` | 1 | 0 = fixed `WFB_MCS` / FEC / `WFB_CAMERA_KBPS` |
| `WFB_ABR_STREAM` | 0xc0 | report stream from the PC (unused in stock wfb-ng) |
| `WFB_ABR_PORT` | 5612 | its `wfb_rx` forwards reports to `wfb_video` here |
| `WFB_ABR_PROFILES` | `0:8:16:1200:0,1:8:12:3000:10,2:8:12:5000:14,3:8:12:7000:20` | `mcs:fec_k:fec_n:kbps:min_snr`, lowest (failsafe) first, kbps ascending |

### IP tunnel

| Parameter | Default | Meaning |
|---|---|---|
| `WFB_TUN_ENABLE` | 1 | start the tunnel |
| `WFB_TUN_IF` / `WFB_TUN_ADDR` | wfb-tun / 10.5.0.2/24 | board side of the tunnel |
| `WFB_TUN_STREAM_TX` / `_RX` | 0x20 / 0xa0 | stock wfb-ng tunnel streams (drone→gs / gs→drone) |
| `WFB_TUN_MCS` | 1 | fixed MCS of the board's tunnel transmitter |

### Flight controller link (see [fc-link.md](fc-link.md))

| Parameter | Default | Meaning |
|---|---|---|
| `FC_LINK` | off | `msp` (mode A, companion) / `crsf` (mode B, receiver) / `robot` (robot base, [robot.md](robot.md)) / `off` |
| `FC_UART` | /dev/ttyS3 | UART3_M1 (TX GPIO1_D0, RX GPIO1_D1) |
| `FC_BAUD` | (empty) | 115200 for msp and robot, 420000 for crsf |
| `FC_OSD_UART` | (empty) | mode B: second UART with MSP DisplayPort, e.g. /dev/ttyS4 |
| `FC_RATE` | (empty) | RC frames/s to the FC: 50 (msp) / 100 (crsf) |
| `FC_AI_SWITCH_CH` | 0 | 1-based switch channel that enables AI; 0 = AI never |
| `FC_AI_SWITCH_SRC` | fc | mode A: read the switch from the FC's receiver (`fc`) or the pilot (`pilot`) |
| `FC_AI_CHANNELS` | 1,2,4 | channels AI may drive (AETR roll, pitch, yaw); never the arm or switch channel |
| `FC_ARM_CH` | 5 | arm channel (AUX1), never driven by AI |
| `FC_AI_HOLD` | 0 | mode B and robot: 1 = an enabled AI keeps driving when the pilot link drops |
| `FC_AI_ADDR` / `FC_AI_TM_ADDR` | 127.0.0.1:5621 / :5624 | AI RC input / telemetry copy |
| `FC_STREAM_UP` / `FC_STREAM_DOWN` / `FC_MCS` | 0xc1 / 0x41 / 1 | radio streams and downlink MCS |

## PC: `gs/gs.conf`

Sourced by `gs/wfb-gs.sh` and `gs/selftest-hwsim.sh`. If `keys/link.conf` exists, its `LINK_ID`
replaces `GS_LINK_ID`.

| Parameter | Default | Meaning |
|---|---|---|
| `GS_CHANNEL`, `GS_BANDWIDTH` | 165, 20 | must match the board |
| `GS_LINK_ID` | 0x7505d6 | overridden by `keys/link.conf` |
| `GS_KEY` | keys/gs.key | ground key |
| `GS_VIDEO_STREAM` / `_HOST` / `_PORT` | 0 / 127.0.0.1 / 5600 | where received video goes (the viewer) |
| `GS_TXPOWER_IDX` | 20 | PC adapter power index (reports and tunnel uplink) |
| `GS_ABR_ENABLE` | 1 | send link reports |
| `GS_ABR_STREAM` / `_PORT` | 0xc0 / 5612 | report stream / local UDP input of its `wfb_tx` |
| `GS_ABR_MCS` | 0 | reports use the most robust rate |
| `GS_ABR_FEC_N` / `GS_ABR_FEC_DELAY_US` | 3 / 3000 | each report sent 3×, 3 ms apart |
| `GS_ABR_INTERVAL_MS` | 200 | `wfb_rx` stats interval = report interval |
| `GS_TUN_ENABLE` | 1 | start the tunnel |
| `GS_TUN_IF` / `GS_TUN_ADDR` | gs-wfb / 10.5.0.1/24 | PC side of the tunnel |
| `GS_TUN_STREAM_TX` / `_RX` | 0xa0 / 0x20 | gs→drone / drone→gs |
| `GS_TUN_MCS`, `GS_TUN_FEC_N`, `GS_TUN_FEC_DELAY_US` | 0, 3, 3000 | robust uplink (see [troubleshooting.md](troubleshooting.md)) |

| `GS_FC_ENABLE` | 1 | start the flight-controller link streams |
| `GS_FC_STREAM_UP` / `_DOWN` | 0xc1 / 0x41 | must match `FC_STREAM_*` on the board |
| `GS_FC_RC_PORT` / `GS_FC_TM_PORT` | 5630 / 5631 | `gs/fc_rc.py` sends here / `gs/fc_telem.py` listens here |
| `GS_FC_MCS`, `GS_FC_FEC_N`, `GS_FC_FEC_DELAY_US` | 0, 3, 3000 | robust uplink for pilot RC |

Viewer: `LATENCY=<ms> gs/view.sh` (jitter buffer, default 100).

## Board build-time settings

| Where | Setting |
|---|---|
| `sdk/project/cfg/BoardConfig_IPC/…Mini_WFB-IPC.mk` | `RK_BOOTARGS_CMA_SIZE="16M"` — memory reserved for the camera (ISP/VI/VENC). 720p H.265 peaks at 11.4 MB; the SDK default is 24M. Raise it before going above 720p |
| same | `RK_KERNEL_DTS`, `RK_KERNEL_DEFCONFIG_FRAGMENT`, `RK_BUILDROOT_DEFCONFIG`, `RK_POST_OVERLAY` |
| `sdk/kernel/…/rv1103g-luckfox-pico-mini-wfb.dts` | USB `dr_mode = "host"` |
| `sdk/overlay/overlay-wfb/etc/ssh/sshd_config` | key-only sshd, host key in `/userdata/ssh` |
