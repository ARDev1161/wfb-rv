# Day-to-day use

## Start

1. Power the board (USB-TTL 5 V). It boots in ~15 s and starts the radio and the camera by itself;
   until the PC answers it streams on the failsafe profile (MCS0, 1.2 Mbit/s).
2. On the PC (driver loaded once per PC boot, see [ground-station.md](ground-station.md)):

   ```bash
   sudo gs/wfb-gs.sh
   gs/view.sh h265
   ```

3. Within ~10 s the adaptive link climbs to the best profile the signal allows.

## Shell on the board

```bash
ssh -o UserKnownHostsFile=keys/known_hosts root@10.5.0.2       # over the radio
tools/console.py 'cmd1' 'cmd2'                                   # over the UART console
picocom -b 115200 /dev/ttyUSB0                                   # interactive console
```

`tools/console.py` logs in if needed and prints each command's output with `### cmd [rc=N]`.
`tools/xfer.py push|pull SRC DST` copies files over the console (base64, md5-checked; pull is
block-wise with retries because the UART has no flow control).

## Services on the board

```sh
/etc/init.d/S95wfb {start|stop|restart|status}   # driver, monitor mode, wfb_tx/wfb_rx, tunnel
/etc/init.d/S96video {start|stop|restart}       # wfb_video (camera, encoder, adaptive link)
/etc/init.d/S50sshd restart
```

Restarting `S95wfb` leaves the camera running; restart `S96video` after camera or profile changes.

## Changing settings

Defaults are in `/etc/wfb/wfb.conf` (from the image). Put overrides into
`/userdata/wfb/wfb.conf` — same syntax, read after the defaults, survives reflashing:

```sh
echo 'WFB_TXPWR_IDX=5' >> /userdata/wfb/wfb.conf
/etc/init.d/S96video stop; /etc/init.d/S95wfb restart; /etc/init.d/S96video start
```

TX power can also be changed live without a restart (lost at the next radio restart):

```sh
iw dev wlan0 set txpower fixed -500     # negative mBm = raw power index for the svpcom driver (here 5)
```

Radio parameters (channel, bandwidth, link id) must be changed on both sides
(`gs/gs.conf` on the PC). All parameters: [configuration.md](configuration.md).

## Logs and status

| Where | What |
|---|---|
| board `/tmp/video.log` | `video:` fps / kbps / RTP errors / current TX power index every 5 s, `abr:` profile changes and status every 5 s, `venc: bitrate …` |
| board `/tmp/wfb.log` | radio setup by `S95wfb` |
| board `/etc/init.d/S95wfb status` | interface mode/channel/power, running wfb processes |
| PC terminal of `wfb-gs.sh` | `rx:` line per second |
| PC `/tmp/wfb-gs-*.log` | ground transmitters, tunnel |

Status lines from the board look like:

```
video: 302 frames, 1860 kbps (target 7000), rtp 1631 pkts 0 err, txpwr idx 1
```

```
abr: P3 mcs 3 fec 8/12 7000 kbps | snr 25.4 (min 19) rssi -47, loss 1.2%, fec 2, lost 0 | fb 5.0/s, up hold 3 s
```

`txpwr idx` is the board's own TX power (driver index); `snr` / `rssi` in the `abr:` line are what the
PC measures when receiving the board: RSSI is the received power (dBm), SNR how far the signal is
above the noise (dB).

`htop` on the board lists `wfb_video` many times: those are its threads (rkaiq/rockit create
most of them), not separate processes; press `H` to hide threads. Its ~38 MB VSZ is address space;
the real footprint is ~3 MB private + ~2 MB shared libraries.

## Typical numbers (bench)

- Video: 30 fps, 0 dropped frames; encoder output 2–3 Mbit/s on a static scene (CBR is a ceiling).
- Link: 250–400 radio packets/s, pre-FEC loss 0–6 %, `lost 0` most of the time.
- Board: CPU ~25 % busy, ~16 MB RAM available, SoC ~53 °C at TX power index 5.

## Shutting down

There is nothing to sync: logs are in RAM, settings and keys only change when you write them.
Just remove power. On the PC, Ctrl-C in the `wfb-gs.sh` terminal; the driver stays loaded until
reboot or `sudo gs/load-driver-temp.sh --revert`.
