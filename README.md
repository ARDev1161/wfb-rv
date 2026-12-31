# wfb-rv — WFB-ng digital video link on the Luckfox Pico Mini B (RV1103)

An SC3336 camera on a Luckfox Pico Mini B streams H.265 video over WFB-ng (RTL8812AU, 5.8 GHz)
to a Linux PC. On top of the video link: an adaptive link (MCS / FEC / bitrate driven by ground
station reports), encryption with per-rig keys, and an IP tunnel over the same radio with ssh
into the board.

```
SC3336 → ISP (rkaiq) → VI → VENC H.265 → RTP → wfb_tx → BL-R8812AF1 ~~ 5.8 GHz ~~ RTL8812AU → wfb_rx → GStreamer
                                    ▲                                                      │
                     wfb_video (ABR) └────────── link-quality reports (return stream) ◀────┘
                     sshd ◀════════════════ IP tunnel 10.5.0.2 ⇄ 10.5.0.1 ════════════════▶ ssh
```

![Wiring](docs/wiring.svg)

## Features

| | |
|---|---|
| Video | H.265 (or H.264) 1280×720@30, CBR, 1 s GOP, RTP (RFC 7798), 180° rotation |
| Radio | WFB-ng 26.11, channel 165 HT20, FEC 8/12, STBC/LDPC, configurable TX power |
| Adaptive link | 4 profiles (MCS0–3, 1.2–7 Mbit/s) chosen by SNR and loss, up-step backoff, failsafe without reports |
| Return channel | the ground station sends 5 reports/s on its own wfb-ng stream |
| Control | IP tunnel (wfb_tun) + key-only ssh; UART console for debugging |
| Security | per-rig wfb-ng keys, no key in the firmware image (`/userdata` only), telnet disabled |
| Memory | camera CMA reserve 16 MB instead of 24: ~16 MB free for Linux with everything running |
| Ground station | Linux PC, shell scripts without the wfb-ng python stack; the driver is loaded temporarily, nothing is installed system-wide |

All of it was verified on a bench (December 2026): 30 fps with no dropped frames, ssh over the
radio, adaptive link tested with the signal attenuated down to −85 dBm. Details and measurements
are in the docs.

## Documentation

| Document | Contents |
|---|---|
| [docs/hardware.md](docs/hardware.md) | parts, wiring, power |
| [docs/build.md](docs/build.md) | building: SDK, Docker, board binaries, firmware image |
| [docs/flash.md](docs/flash.md) | flashing in MaskROM, keys, first boot |
| [docs/ground-station.md](docs/ground-station.md) | PC side: driver, receiving, viewing, tunnel |
| [docs/usage.md](docs/usage.md) | day-to-day: start, ssh, settings, logs |
| [docs/configuration.md](docs/configuration.md) | every `wfb.conf` / `gs.conf` parameter |
| [docs/adaptive-link.md](docs/adaptive-link.md) | how the adaptive link works, tests |
| [docs/architecture.md](docs/architecture.md) | processes, wfb-ng streams, ports, board boot |
| [docs/security.md](docs/security.md) | encryption, keys, ssh |
| [docs/troubleshooting.md](docs/troubleshooting.md) | known pitfalls and how to get around them |
| [docs/fc-link.md](docs/fc-link.md) | flight controller link: MSP / CRSF modes, pilot RC and AI over wfb-ng, telemetry, OSD |
| [docs/robot.md](docs/robot.md) | robot base on the same UART: drive from the PC (keyboard / joystick) or AI, wheel telemetry |

## Quick start

```bash
# 0. the Luckfox SDK next to this repo (tested at e2b0ffa)
git clone https://github.com/LuckfoxTECH/luckfox-pico.git ../luckfox-pico

# 1. wfb-ng and driver sources, keys
air/fetch.sh
gs/build.sh                 # wfb-ng for the PC (also provides wfb_keygen)
tools/newkeys.sh

# 2. board firmware (details: docs/build.md)
sdk/apply.sh && docker/build.sh          # first SDK build
docker/build.sh run air/build.sh         # driver, wfb-ng, wfb_video for the board
sdk/apply.sh && docker/build.sh          # image with them
sudo tools/flash.sh                      # board in MaskROM (docs/flash.md)
tools/push-key.sh                        # key, link id and ssh key to the board over UART

# 3. PC (details: docs/ground-station.md)
gs/build-driver.sh
sudo gs/load-driver-temp.sh              # adapter UNPLUGGED, plug it in afterwards
sudo gs/wfb-gs.sh                        # receive + return channel + tunnel
gs/view.sh h265                          # video window
ssh -o UserKnownHostsFile=keys/known_hosts root@10.5.0.2
```

## Repository layout

```
air/                 board software
  fetch.sh             fetch wfb-ng 26.11 and svpcom/rtl8812au v5.2.20 into third_party/
  build.sh             cross-build 8812au.ko, wfb_*, wfb_video into build/air/ (in Docker)
  video/               wfb_video: camera → H.265 → RTP, adaptive link (abr*.c), unit test
  fcbridge/            flight-controller link: MSP / CRSF, pilot + AI arbitration, tests, fake FC
sdk/                 everything installed into the Luckfox SDK (apply.sh copies it)
  apply.sh             install into the SDK and select the board
  kernel/              DTS (USB host) and kernel config fragment (cfg80211, TUN)
  buildroot/           rootfs packages (iw, libpcap, libsodium, libevent, tcpdump)
  project/cfg/         board config (SPI NAND, CMA 16M, overlay)
  overlay/overlay-wfb/ board init scripts, wfb.conf, sshd_config
docker/              Ubuntu 22.04 image for the SDK build, build.sh wrapper
gs/                  ground station (PC): wfb-ng build, driver, receive, view, return channel
tools/               flash.sh, UART console and file transfer, key generation and install
docs/                documentation and wiring diagram
keys/                (not in git) wfb-ng keys, link id, known_hosts
build/, third_party/ (not in git) build output and fetched sources
```

## Versions

- SDK: [LuckfoxTECH/luckfox-pico](https://github.com/LuckfoxTECH/luckfox-pico) `e2b0ffa` (2025-06-11), kernel 5.10.160, buildroot 2023.02.6
- [svpcom/wfb-ng](https://github.com/svpcom/wfb-ng) `wfb-ng-26.11` (same version on the board and the PC)
- [svpcom/rtl8812au](https://github.com/svpcom/rtl8812au) `v5.2.20` (board and PC)
- PC it was tested on: Manjaro, kernel 6.18, GStreamer with nvh265dec

## License

Source-available under the [PolyForm Noncommercial License 1.0.0](LICENSE.md): free for personal,
hobby, research, educational and other noncommercial use. **Commercial use requires a separate
paid license** — see [COMMERCIAL.md](COMMERCIAL.md). Third-party components keep their own
licenses ([THIRD_PARTY.md](THIRD_PARTY.md)); firmware images contain GPL software.
