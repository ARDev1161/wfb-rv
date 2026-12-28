# Flashing and first boot

Everything lives on the 128 MB SPI NAND: `env 256K, idblock 256K, uboot 512K, boot 4M, oem 30M,
userdata 6M, rootfs 85M`. No microSD card is needed; don't leave a card with another bootable
image inserted, it can take boot priority.

## 1. MaskROM

1. Disconnect the radio module from the board's USB-C and remove the 5 V from the USB-TTL
   (the board must be fully off).
2. Hold **BOOT**, plug a USB-C cable from the PC into the board, release after a second.
3. Check: `lsusb | grep 2207` shows `2207:110c`.

MaskROM does not depend on the DTS, so it works even though the firmware switches USB to host.

## 2. Flash

```bash
sudo tools/flash.sh                    # writes all partitions except userdata, then resets the board
sudo FLASH_USERDATA=1 tools/flash.sh   # blank board: also userdata (wipes key/config → push them again)
DRY=1 tools/flash.sh                   # print the upgrade_tool commands only
sudo LUCKFOX_SDK=/path/to/luckfox-pico tools/flash.sh   # SDK not at ../luckfox-pico
```

`tools/flash.sh` reads the partition table from `env.img`, downloads `download.bin` and writes
each image with `upgrade_tool wl` (with the partition size for UBI images), like the SDK's
`rkdownload.sh`. It is used instead of `upgrade_tool uf update.img`, which (v2.17) segfaults while
parsing the image on the tested host. The USB device node is root-only, hence `sudo`.

**userdata is kept by default**: it holds the link key, the link id, local config overrides and
the ssh keys, so a normal reflash keeps the rig paired.

If `upgrade_tool` reports "No found any rockusb device" or "Creating Comm Object failed", the board
is not in MaskROM or the USB port is unreliable (enumeration errors `-71` in `dmesg`) — try another
port (on the test PC one root port worked, a hub port did not).

## 3. Reconnect and check

Reconnect the radio module to USB-C and power from the USB-TTL. The board boots and starts
everything by itself. Console:

```bash
picocom -b 115200 /dev/ttyUSB0        # or tools/console.py 'command' ...
```

Login on the console: the SDK default `root` / `luckfox` (override for the helper tools with
`LUCKFOX_USER` / `LUCKFOX_PASS`).

```sh
cat /proc/device-tree/model             # Luckfox Pico Mini WFB
/etc/init.d/S95wfb status               # wlan0 type monitor, channel 165; tx_video, rx_abr, tx_tun ...
tail /tmp/video.log                     # video: N frames, kbps; abr: P0 ... | no feedback (until the PC runs)
grep rk_dma_heap_cma /proc/cmdline      # 16M
```

## 4. Key, link id and ssh key (blank board or after rotating keys)

```bash
tools/push-key.sh                       # ssh key: $SSH_PUBKEY or ~/.ssh/id_ed25519.pub
```

Over the UART console it installs `/userdata/wfb/drone.key` (mode 600), writes `WFB_LINK_ID`
into `/userdata/wfb/wfb.conf`, installs `/userdata/ssh/authorized_keys`, removes any old
`/etc/wfb/drone.key`, restarts sshd, the radio and the camera, and prints the key md5 on both
sides for comparison. Without a key the board does not transmit.

## Updating without reflashing

Board files can be replaced live over the console (slow, ~6–8 KB/s) or over ssh through the
radio tunnel:

```bash
tools/xfer.py push build/air/bin/wfb_video /tmp/wfb_video --mode 755
tools/console.py "/etc/init.d/S96video stop; cp /tmp/wfb_video /usr/bin/; /etc/init.d/S96video start"
```

The rootfs is writable UBIFS, so such changes survive a reboot (but not a reflash).
