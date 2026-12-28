# Flight controller link (in progress)

Goal: connect the air unit to a flight controller (Betaflight first, but nothing Betaflight-only
in the core) over one UART, so that:

- the pilot can fly over the wfb-ng link (radio on the PC as a USB joystick → PC → wfb-ng → board),
- AI code (on the board or on the PC) can send the same kind of control as a receiver would,
- telemetry the FC normally sends to its receiver comes back to the PC and to the AI,
- the FC's OSD is shown on the PC.

## Status

| Part | State |
|---|---|
| CRSF codec (`air/fcbridge/crsf.c`): CRC8, RC channel frames, link statistics, telemetry decode (battery, attitude, GPS, vario, flight mode), resyncing parser | done, host-tested |
| MSP codec (`air/fcbridge/msp.c`): v1/v2 framing, `MSP_SET_RAW_RC`, telemetry decode (RC, attitude, analog, battery state, status, GPS, altitude), DisplayPort frames kept raw | done, host-tested |
| Source arbitration (`air/fcbridge/mux.c`): both modes, AI switch and mask, arm channel protection, watchdogs, mode B hold option | done, host-tested |
| `fcbridge` daemon (UART, wfb-ng streams, local AI API), DTS UART, PC side (joystick, telemetry, OSD renderer) | to do |

`air/fcbridge/fcbridge_test.sh` runs the unit tests (ASan/UBSan). They were mutation-checked:
breaking the CRC polynomial, the arm-channel and AI-switch protection or the mode A send policy
makes them fail. The CRSF all-center RC frame is compared byte for byte with the well-known
reference frame, and the µs ↔ CRSF mapping (`992 + floor((us − 1500) · 8/5)`) round-trips exactly
through Betaflight's decoder for every value 988–2012.

## Two modes

| | **A. Companion (MSP)** | **B. Receiver (CRSF)** |
|---|---|---|
| Use case | FC keeps its own receiver (e.g. built-in ELRS that can't be rewired); only a free UART is available | FC without any other receiver: the air unit *is* the receiver |
| Betaflight setup | Ports: UART → MSP (+ "VTX (MSP + DisplayPort)") | Receiver: Serial, CRSF on that UART |
| Control | `MSP_SET_RAW_RC` + MSP Override: an AUX switch on the pilot's own radio enables the mode, `msp_override_channels_mask` selects the channels taken from the air unit | CRSF RC channel frames, as from an ELRS receiver, plus link statistics frames |
| Telemetry | MSP polling: `MSP_RC` (what the receiver sends), `MSP_ATTITUDE`, `MSP_ANALOG` / `MSP_BATTERY_STATE`, `MSP_STATUS`, `MSP_RAW_GPS`, `MSP_ALTITUDE` | CRSF telemetry frames the FC sends by itself |
| Failsafe | stock, driven by the FC's own receiver | stock: the air unit stops sending frames when no source is alive |
| OSD | MSP DisplayPort on the same UART | MSP DisplayPort on a second UART (or an own OSD from CRSF telemetry) |
| Works with | Betaflight builds that include MSP Override | anything that speaks CRSF (Betaflight, INAV, ArduPilot) |

Mode A limitation (stock Betaflight): failsafe follows the FC's own receiver. If that link is lost,
failsafe triggers and the override switch goes with it, even if wfb-ng is alive. A real fallback
receiver needs a small Betaflight patch (MSP as backup receiver) in a custom build — later, if needed.

First target: mode A on a whoop with a built-in ELRS receiver.

## Core (`fcbridge`, shared by both modes)

```
PC: radio (USB joystick) ─┐                                ┌─▶ backend A: MSP  ──UART──▶ FC
    AI / scripts on PC ───┼─ wfb-ng (control stream) ─▶ fcbridge (board) ─┤
                          │   ◀── telemetry, OSD ──┘  ▲ AI on the board (local UDP) └─▶ backend B: CRSF ──UART──▶ FC
```

- Channel model: 16 channels in µs (988–2012), converted to MSP or CRSF units.
- Sources: pilot over wfb-ng, AI (board-local UDP or from the PC). Priority: pilot > AI.
- AI only when enabled by a switch channel, only on allowed channels, never the arm channel.
- Watchdogs: a source is alive while fresh frames arrive (pilot 200 ms, AI 200 ms); a silent AI
  source is dropped at once.
- Mode A with no live source: no override is sent (the FC's receiver flies). Mode B with no live
  source: frames stop → FC failsafe. Option for later: "AI keeps control on pilot link loss"
  (e.g. autonomous return), off by default.
- Telemetry in a common form → PC over wfb-ng and → AI over local UDP.
- Config in `wfb.conf`: `FC_LINK=msp|crsf`, UART device, baud, AI channel mask.
- Host unit tests for codecs (MSP v1/v2, CRSF with CRC8) and the arbitration, as for the ABR.

## OSD: rendered on the ground

```
FC ──MSP DisplayPort (UART)──▶ board ──forwarded as is, wfb-ng telemetry stream──▶ PC: HD font + overlay on the video
```

- A few kbit/s (Betaflight redraws ~10×/s), no CPU, CMA or video bitrate on the board.
- Crisp regardless of video compression; keeps updating when the video stalls.
- Needs a renderer on the PC (Betaflight HD font, overlay in the viewer); the raw video recording
  has no OSD (an OSD track can be saved next to it).
- Burning the OSD into the video on the board (Rockchip RGN overlay, 1.8–3.6 MB CMA at 720p) is a
  possible later option (`OSD_MODE=burn`), not planned now.

## Hardware

- Free FC UART ↔ board UART3 (GPIO1_D0 TX / GPIO1_D1 RX) or UART4 — to be enabled in the DTS.
  TX↔RX crossed, common ground, 3.3 V logic.
- MSP at 115200 is safe. CRSF's 420000 baud must be checked on the RV1103 UART (fractional clock
  divider) before mode B is promised.

## Open questions

- Betaflight version/target of the test FC and whether MSP Override is in its build
  (`version`, `get msp_override`, `serial` in the CLI).
- Control-stream transport: own wfb-ng stream pair vs. the existing IP tunnel (own streams give
  bounded latency and no TCP; likely own streams).
- Using the RV1103's RISC-V MCU (HPMCU) for the time-critical part later (survives a Linux hang).
