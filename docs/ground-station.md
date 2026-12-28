# Ground station (Linux PC)

The ground station mirrors the board: plain wfb-ng binaries of the same version (26.11) driven by
shell scripts, no python wfb-ng stack. Settings are in `gs/gs.conf` and must match the board's
`wfb.conf` (channel, link id, keys and stream ids).

## Requirements

- An RTL8812AU USB adapter.
- gcc/g++, libsodium, libpcap, libevent (with headers), rsync.
- Kernel headers for the running kernel (to build the adapter driver).
- GStreamer: `udpsrc`, `rtpjitterbuffer`, `rtph265depay`, `h265parse` and a decoder
  (`nvh265dec` is used when present, otherwise `avdec_h265`).
- `python3` (standard library only) for the adaptive-link reports.

## One-time setup

```bash
air/fetch.sh            # if not done yet: wfb-ng + driver sources in third_party/
gs/build.sh             # wfb-ng → build/gs/ (x86: FEC with SSSE3)
gs/build-driver.sh      # svpcom driver for the running kernel → build/gs-driver/88XXau_wfb.ko (no root)
tools/newkeys.sh        # if not done yet (see build.md): keys/gs.key + keys/link.conf are used here
```

Optional self-test without hardware (two virtual radios via `mac80211_hwsim`):

```bash
sudo gs/selftest-hwsim.sh        # expects "SELFTEST OK"
```

## The adapter driver: temporary, nothing installed

Recent kernels ship `rtw88_8812au`, which grabs the 8812AU but can't inject. The svpcom driver is
loaded **for the session only**:

```bash
# adapter UNPLUGGED
sudo gs/load-driver-temp.sh        # unloads rtw88_8812au, insmods build/gs-driver/88XXau_wfb.ko
# now plug the adapter in: the already registered svpcom driver claims it first
sudo gs/load-driver-temp.sh --revert   # back to rtw88 (or just reboot)
```

Nothing goes to `/lib/modules` or `/etc`, no DKMS, no blacklist: a reboot restores the stock
state. The PC's own Wi-Fi uses a different driver and is not affected.

Load it with the adapter unplugged: if `rtw88` is stuck probing a misbehaving adapter, its probe
holds the USB hub worker of that bus and `modprobe -r` hangs until a reboot
(see [troubleshooting.md](troubleshooting.md)).

`gs/install-driver.sh` is the permanent variant (DKMS + blacklist of `rtw88_8812au`). It changes
the system; prefer the temporary one unless you want that.

The driver must be rebuilt (`gs/build-driver.sh`) after a kernel update; `load-driver-temp.sh`
refuses a module built for another kernel.

## Running

```bash
sudo gs/wfb-gs.sh [wlanX]          # interface auto-detected (svpcom driver) if omitted
gs/view.sh h265                    # in another terminal, no root
```

`wfb-gs.sh` puts the adapter into monitor mode on the channel (after making NetworkManager let go
of it, and verifying the mode actually stuck), then starts:

| Process | Stream | What |
|---|---|---|
| `wfb_rx -p 0` | 0x00 in | video → UDP 127.0.0.1:5600 for the viewer; stats every 200 ms → `abr_feedback.py` |
| `gs/abr_feedback.py` | — | turns the stats into link reports → UDP 5612 |
| `wfb_tx -p 192` | 0xc0 out | the reports to the board, MCS0, each sent 3× 3 ms apart |
| `wfb_tx -p 160` | 0xa0 out | tunnel PC → board, MCS0, FEC 1/3 spread 3 ms |
| `wfb_rx -p 32` | 0x20 in | tunnel board → PC |
| `wfb_tun` | — | interface `gs-wfb` 10.5.0.1/24 |

Ctrl-C stops all of them. The terminal shows one line per second:

```
rx:   250 pkt/s  loss  2.1%  fec   5  lost   0  snr  26 dB  rssi  -47 dBm  (fb 5 sent)
```

- `loss` — fragments lost on the air before FEC; `fec` — packets rebuilt by FEC;
  `lost` — packets FEC could not rebuild (picture damage).
- `snr` / `rssi` — best antenna.
- `session: 0:1:8:12` lines appear when the board's FEC session (re)starts.

Logs: `/tmp/wfb-gs-abr-tx.log` (report transmitter), `/tmp/wfb-gs-tun.log` (tunnel).

## Viewing

`gs/view.sh [h265|h264] [port]` — GStreamer window with an FPS overlay. The jitter buffer is
100 ms (`LATENCY=60 gs/view.sh h265` to change). It must cover FEC recovery: a packet rebuilt from
parity leaves `wfb_rx` only when its FEC block (8 packets, 25–40 ms at these rates) is complete.
With 20 ms the buffer dropped exactly those packets, and the decoder showed "ghost" blocks of
moving objects until the next keyframe while `wfb_rx` reported `lost 0`.

Any other RTP H.265 player listening on UDP 5600 works too.

With a flight controller attached (`FC_LINK` on the board), `gs/view_osd.py h265` shows the same
video with the FC's OSD drawn on top, and `gs/fc_telem.py` prints the telemetry (and forwards the
OSD to the viewer) — see [fc-link.md](fc-link.md).

## ssh to the board

```bash
ssh -o UserKnownHostsFile=keys/known_hosts root@10.5.0.2
```

Key-only (the key installed by `tools/push-key.sh`). The separate `known_hosts` keeps the board's
host key out of `~/.ssh`. Measured on the bench: login + command 0.5 s, RTT ~8 ms,
board → PC ~1 Mbit/s, PC → board ~240 kbit/s.

## Turning parts off

In `gs/gs.conf`: `GS_ABR_ENABLE=0` (no reports: the board stays on its failsafe profile unless
`WFB_ABR_ENABLE=0` there too), `GS_TUN_ENABLE=0` (no tunnel).
