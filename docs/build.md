# Building

The board image is built with the Luckfox SDK inside an Ubuntu 22.04 Docker container. The board
software (RTL8812AU driver, wfb-ng, `wfb_video`) is cross-built separately and then put into the
image through a rootfs overlay.

## Prerequisites

- Linux host with Docker, git, rsync, about 25 GB of disk.
- For the PC side (see [ground-station.md](ground-station.md)): gcc/g++, libsodium, libpcap,
  libevent with headers; kernel headers for the PC driver; GStreamer for viewing.

## 1. Sources

```bash
# SDK next to this repo; the scripts default to ../luckfox-pico, or set LUCKFOX_SDK=/path
git clone https://github.com/LuckfoxTECH/luckfox-pico.git ../luckfox-pico
git -C ../luckfox-pico checkout e2b0ffa            # the tested revision

air/fetch.sh     # wfb-ng 26.11 and svpcom/rtl8812au v5.2.20 into third_party/
```

The SDK directory must be called `luckfox-pico`: buildroot's host tools have
`/home/luckfox-pico/...` baked in, and `docker/build.sh` mounts the SDK's parent directory at
`/home` so the SDK always sits at that path inside the container.

## 2. Keys (once per rig)

```bash
gs/build.sh          # builds wfb-ng for the PC into build/gs/ (includes wfb_keygen)
tools/newkeys.sh     # keys/drone.key, keys/gs.key, keys/link.conf (random link id)
```

The key is **not** built into the image; it goes to the board's `/userdata` after flashing
(see [flash.md](flash.md) and [security.md](security.md)).

## 3. First SDK build

```bash
sdk/apply.sh         # install DTS, kernel fragment, buildroot fragment, board config, overlay; select the board
docker/build.sh      # full SDK build (./build.sh in the container) → ../luckfox-pico/output/image/
```

`apply.sh` warns that `build/air` is missing on the first run — expected: the board software
needs a built SDK (kernel objects, buildroot staging libraries) to compile against.

`docker/build.sh` builds the image on first use and runs as your UID. Other forms:

```bash
docker/build.sh kernel          # any SDK ./build.sh arguments
docker/build.sh shell           # interactive shell in the SDK
docker/build.sh run CMD...      # run CMD in /work (this repo)
```

## 4. Board software

```bash
docker/build.sh run air/build.sh
```

Produces `build/air/`:

| File | What |
|---|---|
| `lib/modules/8812au.ko` | RTL8812AU driver (svpcom fork). Built with `CONFIG_PLATFORM_ARM_RPI=y` (the default i386 platform adds `-mhard-float`) and only RTL8812A enabled, hence the module name `8812au.ko` |
| `bin/wfb_tx`, `wfb_rx`, `wfb_tun`, `wfb_tx_cmd` | wfb-ng 26.11, NEON FEC |
| `bin/wfb_video` | camera → H.265 → RTP with the adaptive link (`air/video/`) |

The adaptive-link decision logic has a host unit test:

```bash
air/video/abr_test.sh          # builds with ASan/UBSan, prints "abr_test: all OK"
```

## 5. Final image

```bash
sdk/apply.sh && docker/build.sh    # now the overlay contains build/air
```

Result in `../luckfox-pico/output/image/`: `env.img`, `idblock.img`, `uboot.img`, `boot.img`,
`oem.img`, `userdata.img`, `rootfs.img`, `download.bin`, `update.img`. Flash with
[`tools/flash.sh`](flash.md).

After changing only board software or overlay files, rerun step 5. After changing the kernel
fragment or DTS, `docker/build.sh kernel` is enough before the full build.

## What `sdk/apply.sh` changes in the SDK

| Repo file | SDK destination |
|---|---|
| `sdk/kernel/arch/arm/boot/dts/rv1103g-luckfox-pico-mini-wfb.dts` | same path under `sysdrv/source/kernel` — Mini B DTS + `dr_mode = "host"` |
| `sdk/kernel/arch/arm/configs/rv1103-wfb.config` | kernel config fragment: cfg80211/mac80211 as modules, TUN, no signed regdb |
| `sdk/buildroot/wfb.fragment` | appended to `luckfox_pico_defconfig` → `luckfox_pico_wfb_defconfig` (iw, libpcap, libsodium, libevent, tcpdump) |
| `sdk/project/cfg/BoardConfig_IPC/…Mini_WFB-IPC.mk` | board config: SPI NAND, CMA 16M, kernel fragment, overlay-wfb; `.BoardConfig.mk` points to it |
| `sdk/overlay/overlay-wfb/` + `build/air/` | `project/cfg/BoardConfig_IPC/overlay/overlay-wfb` (recreated every run, never contains a key) |

`apply.sh` is idempotent: rerun it after any change in `sdk/` or `build/air/`.

## Build pitfalls already handled

- **Build in the container, not natively.** Host OpenSSL 4.x cannot build the kernel's
  `scripts/extract-cert`; the kernel fragment disables signed regdb and `SYSTEM_TRUSTED_KEYRING`,
  but the container also avoids other host drift.
- **setgid bits.** If the SDK checkout lives in a directory with `g+s`, regular files inherit the
  setgid bit; setgid executables ignore `LD_PRELOAD`, which breaks fakeroot and fails `rootfs.tar`.
  Fix: `find <buildroot>/output/{host,target,build} -type f -perm -2000 -exec chmod g-s {} +`.
- **Stale `BR2_EXTERNAL`.** If the SDK was built before with another external tree, buildroot's
  `output/.br2-external.mk` may point to a missing directory; regenerating the defconfig
  (`apply.sh` + a full build) clears it.
- The rootfs is packed with the build user's uid (1000) — harmless, except that sshd's StrictModes
  rejects it for `/root`; `S50sshd` fixes ownership at start.

The full chain was built and flashed from an SDK that had been built before; a build from a
completely fresh SDK clone was not repeated end to end.
