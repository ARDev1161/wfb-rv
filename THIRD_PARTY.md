# Third-party components

The repository's own code and docs are under [LICENSE.md](LICENSE.md) (PolyForm Noncommercial 1.0.0;
commercial use: [COMMERCIAL.md](COMMERCIAL.md)). The following are not, or are only used at build
time:

| Component | Where | License | Notes |
|---|---|---|---|
| Luckfox Pico DTS | `sdk/kernel/arch/arm/boot/dts/rv1103g-luckfox-pico-mini-wfb.dts` | GPL-2.0+ OR MIT (its SPDX header) | extends `rv1103g-luckfox-pico-mini.dts` from the SDK |
| Luckfox Pico SDK (kernel, U-Boot, buildroot, Rockchip media libraries) | not in the repo; `../luckfox-pico` | GPL-2.0 (kernel), various (buildroot packages), proprietary (Rockchip rockit / rkaiq / mpp / rga binaries) | `sdk/` files are installed into it; the board config is derived from the SDK's Mini board config |
| wfb-ng | not in the repo; `air/fetch.sh` → `third_party/wfb-ng` | GPL-3.0 | built for the board and the PC; `air/video/abr_io.c` includes its `src/tx_cmd.h` (wfb_tx control protocol) at build time |
| svpcom/rtl8812au | not in the repo; `air/fetch.sh` → `third_party/rtl8812au` | GPL-2.0 | kernel module for the board and the PC |
| PolyForm Noncommercial License 1.0.0 text | `LICENSE.md` | license text by the PolyForm Project | copied verbatim |

`air/video/wfb_video.c` uses the Rockchip RKMPI / rkaiq API; its setup sequence follows Rockchip's
`media/samples/simple_test/simple_vi_bind_venc_rtsp.c` from the SDK.

**Firmware images** built with this repository contain the Linux kernel, the RTL8812AU driver,
wfb-ng, buildroot packages and Rockchip's binary libraries. Whoever distributes such images must
comply with those licenses (for the GPL parts: provide the corresponding source code), whatever
license applies to this repository's own code.
