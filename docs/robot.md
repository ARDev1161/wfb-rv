# Robot base link

Instead of a flight controller, UART3 can drive a wheeled robot base: a small microcontroller
(an RP2040 with an L298N in the reference build) that takes speed commands as text lines. The
camera video, the adaptive link and the tunnel work as usual. The robot uses the same wfb-ng streams
and ports as the [flight controller link](fc-link.md), so only one of them can be active at a time.

```
PC: gs/robot_drive.py ──udp 5630──▶ wfb_tx 0xc1 ~~~▶ wfb_rx ──udp 5620──▶ robotlink ──UART3──▶ base MCU
PC: gs/robot_drive.py ◀─udp 5631── wfb_rx 0x41 ◀~~~ wfb_tx ◀─udp 5623── robotlink ◀─UART3── base MCU
                                                   AI on the board ──udp 5621──▶ robotlink
```

## Base controller protocol

115200 8N1, 3.3 V levels, one ASCII line per message, LF terminated, at most 47 characters.

| Direction | Line | Meaning |
|---|---|---|
| to base | `V <v> <w>` | linear speed v (m/s) and turn rate w (rad/s, positive = left), 20–50 times a second |
| to base | `STOP` | stop and clear a latched fault |
| from base | `T <ms> <ticksL> <ticksR> <speedL> <speedR> <pwmL> <pwmR> <fault>` | ~20 Hz; speeds in mm/s, signed PWM |

The base stops by itself when no command has arrived for 250 ms. That is the failsafe for a lost
radio link, and the air unit adds nothing on top of it. Any malformed line also stops it.

## Wiring

| Base MCU (RP2040-Zero, `Serial1` on GP0/GP1) | Luckfox Pico Mini B |
|---|---|
| GP0 (TX) | GPIO1_D1 (UART3 RX) |
| GP1 (RX) | GPIO1_D0 (UART3 TX) |
| GND | GND |

On the Mini B (USB-C at the top), GPIO1_D0 is the bottom pin of the right-hand row and GPIO1_D1
is the one above it. Don't use GPIO1_B2 / GPIO1_B3 (pins 4–5 on the left, `UART2_M1`): that is the
board's console. The base's telemetry would be typed into the login shell, and the kernel messages
would reach the base as garbage. UART4 (bottom two pins on the left: GPIO1_C4 RX, GPIO1_C5 TX) also
works with `FC_UART=/dev/ttyS4`.

Power the board from a 5 V DC-DC converter rated 2–3 A on VBUS (pin 1). The 5 V regulator on an
L298N module (78M05, about 0.5 A) is too weak for the board and the RTL8812AU while it transmits,
and the board keeps rebooting.

## Air unit

In `/userdata/wfb/wfb.conf`:

```sh
FC_LINK=robot
# FC_UART=/dev/ttyS3     (default)
# FC_BAUD=115200         (default for robot)
```

Then reboot (or run `/etc/init.d/S95wfb restart; /etc/init.d/S97fcbridge restart`).
`S95wfb` starts the radio streams 0xc1 / 0x41 and `S97fcbridge` starts `robotlink`. The log is in
`/tmp/fcbridge.log`, with a status line every 5 s:

```
robotlink: src=pilot ai=0 up=20 aiin=0 fwd=20 bad=0 base=20 drops=0
```

`up` is pilot lines per second, `fwd` is lines written to the base, `base` is telemetry lines from
the base, `bad` is rejected lines, `drops` is UART write failures.

`robotlink` forwards only `V ...` and `STOP` lines. Anything else is counted as `bad` and dropped;
`-R` passes any printable line instead, for other base firmware.

## Driving from the PC

All in one terminal: `gs/robot.sh` starts the ground station (asks for the sudo password), the
video window and the drive console; Q in the console closes everything again. Options go through
to `robot_drive.py` (`gs/robot.sh --spnav`); a ground station that is already running is reused.
Logs: `/tmp/robot-gs.log`, `/tmp/robot-video.log`.

Or by hand, each in its own terminal:

```bash
sudo gs/wfb-gs.sh                          # as usual
gs/robot_drive.py                          # keyboard
gs/robot_drive.py --joy /dev/input/js0     # joystick (left stick: Y = speed, X = turn)
gs/robot_drive.py --spnav                  # 3Dconnexion SpaceMouse through spacenavd
```

SpaceMouse: `--spnav` reads the spacenavd socket (`/run/spnav.sock`; spacenavd keeps running,
other apps still get the device). Push the cap forward/back for speed, twist it to turn, let go to stop.
Defaults measured on a SpaceMouse Wireless (BT): forward = spnav `y` +176, twist left = `rz` +176
(`--spnav-v=y --spnav-w=rz --spnav-scale 176`). spacenavd may swap or invert axes in its config;
the console shows the raw spnav values, so read yours off it and pass other axes (`x y z rx ry rz`,
a leading `-` reverses one, written with `=`); button 1 = stop, button 2 = `STOP`. Full speed at a deflection of 176 (`--spnav-scale`). If
spacenavd sends no motion for 1 s (`--spnav-timeout`) or goes away, the command drops to zero. A
reversed direction is fixed with `--invert-v` / `--invert-w`.

| Key | Action |
|---|---|
| W / S, Up / Down | speed ± 0.1 m/s |
| A / D, Left / Right | turn left / right ± 0.785 rad/s (1/8 turn) |
| Space | stop (`V 0 0`) |
| X | `STOP`: stop and clear a latched fault |
| I | allow / forbid AI control on the air unit |
| Q | quit (sends a stop) |

The screen shows the command, wheel speeds, PWM, encoder ticks, the base's fault flag and the
air unit's status line. "NO LINK" means no status from `robotlink` for 3 s. Limits:
`--vmax` (1.0 m/s), `--wmax` (6.283 rad/s = one turn per second), `--rate` (20 commands/s). Don't run `gs/fc_telem.py` at
the same time, because both listen on udp 5631.

## AI control on the board

A local program sends the same lines to udp 127.0.0.1:5621 (`FC_AI_ADDR`) and reads the base
telemetry and status from 127.0.0.1:5624 (`FC_AI_TM_ADDR`). The arbitration rules:

- The pilot drives whenever it sent a command in the last 300 ms. `STOP` from the pilot always
  passes.
- AI lines are forwarded only after the pilot allowed AI (`#ai 1`, key I in `robot_drive.py`),
  and only while the pilot's heartbeat is fresh (500 ms). When the pilot link drops, AI stops too,
  unless `FC_AI_HOLD=1`.
- Moving the pilot's stick, or any pilot command, takes over immediately.
- AI may always stop the base: its `STOP` is forwarded as `V 0 0` at any time, so it never clears
  a latched fault. Only the pilot can do that.

Lines starting with `#` are commands for `robotlink` itself and never reach the base.

## Tests without hardware

```bash
air/robot/sim/run.sh       # robotlink against a fake base on a pty: forwarding, failsafe, AI arbitration
python3 air/robot/sim/fakebase.py    # standalone fake base, prints its pty
```
