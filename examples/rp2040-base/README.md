# RP2040 robot base (example)

Firmware for the bench robot used with `FC_LINK=robot` (see [docs/robot.md](../../docs/robot.md)):
Waveshare RP2040-Zero, an L298N driver, two DC motors with one slotted-disc encoder per wheel.

- Build with the Arduino-Pico core (Earle Philhower). Board: Waveshare RP2040 Zero.
- Line protocol on `Serial1` (GP0 TX, GP1 RX) at 115200: `V <v> <w>` / `STOP` in, `T ...` out.
- Soft start and stop: the speed setpoint ramps at `ACCEL` (0 -> `MAX_SPEED` 1 m/s in 250 ms) and the PWM
  duty is slew-limited both ways (`PWM_SLEW`, 0 -> 255 in ~255 ms), so the motors never take a
  current step that trips the battery protection. `V 0 0` and a direction change wind the PWM down
  before coasting; there is no full-power kick at start.
- Emergency stops are immediate (EN off, coast): `STOP`, 250 ms after the last command, on any
  malformed line, and when an encoder stops
  giving pulses (latched fault, cleared by `STOP`). Watchdog 500 ms.

Wiring:

| RP2040-Zero | Connection |
|---|---|
| GP0 / GP1 | Luckfox UART4 RX (GPIO1_C4) / TX (GPIO1_C5), or UART3 (GPIO1_D1 / GPIO1_D0) |
| GP2 / GP9 | left / right encoder (external pull-up to 3.3 V) |
| GP3 / GP8 | L298N ENA / ENB (PWM; jumpers removed, 10k pull-down on each) |
| GP4, GP5 / GP7, GP6 | L298N IN1, IN2 / IN3, IN4 |
| GP14 | motor activity LED |
| GND | common with the L298N and the Luckfox |

Tune `PWM_MIN`, `INVERT_LEFT` / `INVERT_RIGHT` with the wheels lifted.
