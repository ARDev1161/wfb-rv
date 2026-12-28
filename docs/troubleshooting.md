# Troubleshooting

Problems met while bringing this up, with causes and fixes.

## Board

**`wlan0` falls out of monitor mode a few seconds after boot.**
`rkipc` and `insmod_wifi.sh` (→ `rkwifi_server`) start `wpa_supplicant` + `udhcpc` on any `wlan0`.
The overlay's `S21appinit` loads the camera modules without them. If you re-enable `rkipc`, expect
this again.

**The camera image is upside down / mirroring has no effect.**
`rk_aiq_uapi2_setMirrorFlip` returns OK but does nothing here; `wfb_video` uses the VI channel's
mirror/flip (`WFB_CAMERA_ROTATE`).

**ssh: `Permission denied (publickey)` although the key is installed.**
sshd log: `Authentication refused: bad ownership or modes for directory /root`. The SDK packs the
rootfs with uid 1000. `S50sshd` chowns `/root` at start; check that the overlay version is installed.

**No video, `S95wfb` log says "no key".**
`/userdata/wfb/drone.key` is missing (blank board or `FLASH_USERDATA=1`): `tools/push-key.sh`.

**Not enough memory / `top` shows 38 MB for `wfb_video`.**
VSZ is address space, not RAM (real ~3 MB private). Real memory hogs found: the 24 MB camera CMA
reserve (reduced to 16 MB) and libpcap's 2 MB capture ring per `wfb_rx` (`-R 131072`).
Check with `grep -E 'MemAvail|Cma' /proc/meminfo` and `/proc/<pid>/smaps_rollup`.

**The radio module gets hot.**
Lower `WFB_TXPWR_IDX` (1 is the minimum; 0 means full power). The module also dissipates heat just
by transmitting continuously, whatever the power index; a heatsink or airflow helps.

**`tools/console.py` / `xfer.py` time out or get garbage.**
Other processes print to the same console and the UART has no flow control: the tools confirm the
shell with a marker command and transfer in md5-checked blocks. Use generous timeouts (`-t`);
`grep -r` over the board's filesystem is slow; use `grep -a` for files with NUL bytes. BusyBox here
has no `nc` and no `timeout` (use `socat`, background + `kill`).

## Flashing

**`upgrade_tool uf update.img` segfaults.** Use `tools/flash.sh` (per-partition `wl`).

**"No found any rockusb device" / "Creating Comm Object failed".** Not in MaskROM (hold BOOT while
plugging in, with the board otherwise unpowered), not root, or a bad USB port: `dmesg` shows
`-71` / `can't set config` → try another port (a root port, not a hub).

## PC adapter

**The adapter is not seen, or disappears while the driver loads (`-71`, `-110`, "failed to download
firmware", repeated reconnects).** The chip resets when its radio powers up: supply or soldering.
Same symptoms with the stock driver point to hardware.

**`modprobe -r rtw88_8812au` hangs, unplugging does nothing, `lsusb` keeps showing a stale device.**
`rtw88` is stuck probing a failing adapter and holds the USB hub worker of that bus (`ps` shows a
`kworker…usb_hub_wq` in `D` state). Only a reboot frees that bus; another USB bus still works.
Prevention: run `gs/load-driver-temp.sh` with the adapter unplugged, then plug it in.

**`wfb-gs.sh` runs but receives 0 packets; the interface type is 1 (managed), not 803.**
NetworkManager unmanages the card asynchronously and flipped it back to managed right after
`iw set monitor`. `wfb-gs.sh` now waits and verifies `/sys/class/net/<if>/type`.

**A helper script misdetects loaded modules.** `lsmod | grep -q` under `set -o pipefail` fails
when grep exits early (SIGPIPE to lsmod). The scripts test `/sys/module/<name>` instead.

## Link and video

**"Ghost" blocks of moving objects for ~1 s, while `wfb_rx` shows `lost 0`.**
The viewer's jitter buffer was 20 ms with drop-on-latency; packets rebuilt by FEC arrive later
(the whole FEC block must be in) and were dropped. `gs/view.sh` uses 100 ms.

**The adaptive link jumps down on single loss bursts.** Fixed: pre-FEC loss is smoothed over ~1 s;
only unrecoverable loss acts immediately.

**False "weak signal" down-steps.** Intervals without per-antenna stats were reported as SNR 0;
now `snr=-1` (unknown) and ignored.

**Board falls to P0 with "no feedback" while the video is still fine.**
PC → board is the weaker direction on this rig (the board hears the PC 13–20 dB weaker), so the
reports dropped out first. They are now sent 3× 3 ms apart at MCS0.

**ssh over the tunnel is slow / pings are lost.** PC → board lost 15–27 % of packets with FEC 1/2;
stopping the video did not change it, so it is not collisions but the weaker uplink. With MCS0,
FEC 1/3 and 3 ms spacing it is ~7 %, which TCP absorbs.

**`wfb_tx -d` → `wfb_rx -a` loopback test shows everything as `bad`.** That mode expects forwarder
frames; use `gs/selftest-hwsim.sh` for an end-to-end test without hardware.

**Interpreting `wfb_rx` stats** (`PKT` line): `all:bytes:dec_err:session:data:uniq:fec_rec:lost:bad:out:out_bytes:frags:frags_lost`.
`dec_err > 0` → key mismatch; `bad > 0` with nothing out → wrong input format or link id.

## Build

See [build.md](build.md#build-pitfalls-already-handled): build in the container, setgid bits,
stale `BR2_EXTERNAL`, host OpenSSL 4.x.
