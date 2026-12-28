# Hardware and wiring

![Wiring](wiring.svg)

## Parts

| Part | Model | Notes |
|---|---|---|
| Board | Luckfox Pico Mini B | RV1103, 64 MB RAM, 128 MB SPI NAND (no microSD needed) |
| Camera | SC3336 (bundled) | 3 MP; the sensor only outputs 2304×1296 @ 30/25 fps, anything smaller is ISP scaling |
| Board radio | BL-R8812AF1 | RTL8812AU, USB 2.0, 3.3 V supply, up to ~100 mW |
| PC radio | any RTL8812AU USB adapter | needs the svpcom driver (monitor mode / injection) |
| Console | 3.3 V USB-TTL (CP2102 on the bench) | also powers the board (5 V) |

## Board connections

| From | To (Mini B pin) | Purpose |
|---|---|---|
| USB-TTL 5V | 1 VBUS | board power |
| USB-TTL GND | 2 GND | ground |
| USB-TTL TXD | 5 UART2_RX (GPIO1_B3) | console, 115200 8N1 |
| USB-TTL RXD | 4 UART2_TX (GPIO1_B2) | console |
| BL-R8812AF1 VCC | 3V3 (OUT) | 3.3 V module supply |
| BL-R8812AF1 GND | GND | ground |
| BL-R8812AF1 D+ / D− | D+ / D− of the board's USB-C | USB runs as host (set in the DTS) |
| Camera | MIPI CSI connector | FPC cable |

Pin numbers follow the Luckfox Pico Mini B pinout. The USB data lines come from the USB-C
connector (through an OTG adapter) or from the D+/D− pads on the board.

## Powering the radio module

- **From the board (as on the bench).** 3V3(OUT) is one channel of the on-board EA3036C buck
  (~1 A per channel) that also feeds the SoC, the SPI NAND and the camera. At low TX power
  (`WFB_TXPWR_IDX` 5–20) that is enough.
- **Ceramic decoupling only at the module:** 10–22 µF + 100 nF right at its supply pins. Do not put
  hundreds of µF on the board's 3V3: the inrush current at power-up exceeds the EA3036C soft start,
  trips its current limit and breaks the SoC power sequencing.
- **For high TX power** use a separate 3.3 V buck (≥1.5 A) from the same 5 V with a common ground
  (bulk capacitors are fine there), or a load switch with controlled slew rate (TPS22918 class)
  enabled from a GPIO after boot (which also lets you power-cycle a hung adapter).
- Signs of a weak supply: the adapter drops off `lsusb` or the board resets while transmitting.

## Heat

The module heats up from continuous transmitting, more so at higher TX power. On a desk the
minimum index 1 is enough (about −50…−57 dBm at the PC from half a metre); the bench rig runs at 1
because the module got hot at 5. Use a heatsink or airflow for long runs. The driver treats index 0
as "default", i.e. full power, so never use 0. Set the value in `/userdata/wfb/wfb.conf` (see [configuration.md](configuration.md)).

## PC

- An RTL8812AU USB adapter. The PC's built-in Wi-Fi is not used and the scripts never touch it.
- A re-soldered or home-made adapter needs a solid supply: the current jumps when the radio
  starts. If the adapter drops off while the driver uploads the chip firmware (`-71`, `-110` in
  `dmesg`), it is power or soldering, not the driver (see [troubleshooting.md](troubleshooting.md)).

## Flashing

MaskROM needs the board's USB-C connected to the PC, so for flashing disconnect the radio module
from the USB-C and remove the USB-TTL power. Details in [flash.md](flash.md).
