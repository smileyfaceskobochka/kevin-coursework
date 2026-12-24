# kev-s3 — body controller firmware

Firmware for the **ESP32-S3** body controller on Kevin. S3 is always on while
the robot is powered and owns the four drive motors:

- **Head:** two JGA DC motors with quadrature encoders coupled through the
  mechanical differential (pan/tilt). The two motors are driven by one
  TC1508A dual H-bridge module.
- **Wheels:** two wheel motors in a differential-drive layout, driven from
  four H-bridge input pins. Wheel encoders are not allocated yet, so the wheel
  path currently runs open-loop.

S3 does not run a keyboard test console any more. It receives targets from
the P4 over a framed UART link and enforces motion safety locally. See
[`docs/DESIGN.md`](../../docs/DESIGN.md),
[`docs/ARCHITECTURE.md`](../../docs/ARCHITECTURE.md) and
[`docs/PROTOCOL.md`](../../docs/PROTOCOL.md).

## Firmware structure

| Module | Core | Role |
| --- | --- | --- |
| `main/s3_config.h` | — | Pins, signs and calibration/tuning constants |
| `main/motor.c/.h` | 1 (init before tasks) | LEDC PWM for four motors, PCNT quadrature for two head encoders |
| `main/head_diff.c/.h` | 1 | Head differential kinematics, deadband/LPF/rate limit, stall/settle |
| `main/wheel_diff.c/.h` | 1 | Wheel differential mixing and open-loop odometry estimate |
| `main/motion.c/.h` | 1 | 20 ms real-time task, ramps, failsafe, telemetry snapshot |
| `main/s3_link.c/.h` | 0 | UART1 protocol task, heartbeats, target validation, telemetry send |
| `main/main.c` | — | Startup orchestration only |

The shared COBS/CRC protocol codec lives in
`kev-firmware/components/s3_proto/` and is mounted into the Docker build from
`../components`.

## Wiring

| Signal | ESP32-S3 GPIO | Notes |
| --- | --- | --- |
| UART1 TX (to P4 GPIO51 RX) | 17 | Link to P4, 921600 8N1 |
| UART1 RX (from P4 GPIO52 TX) | 18 | Link to P4, 921600 8N1 |
| M1 IN1 / IN2 | 6 / 5 | TC1508A A-channel inputs (LEDC PWM) |
| M2 IN1 / IN2 | 4 / 3 | TC1508A B-channel inputs (LEDC PWM) |
| M1 encoder A / B | 40 / 39 | Quadrature, hardware PCNT, pull-ups on |
| M2 encoder A / B | 38 / 37 | Quadrature, hardware PCNT, pull-ups on |
| Left wheel IN1 / IN2 | 11 / 12 | Wheel H-bridge inputs (LEDC PWM) |
| Right wheel IN1 / IN2 | 13 / 14 | Wheel H-bridge inputs (LEDC PWM) |

Suggested (not yet fixed on a board) control pins: IRQ out to P4 on GPIO16
and open-drain drive for P4 EN on GPIO21. Full pin/electrical notes are in
[`docs/HARDWARE.md`](../../docs/HARDWARE.md).

Electrical reminders:

- Power the TC1508A motor supply (VM) from a supply rated for the motors —
  **never from the devkit's 3V3 rail**. Logic side comes from the S3.
- **Common ground:** S3 GND, TC1508A GND, wheel driver GND and the motor
  supply must share GND.
- Encoder VCC per the JGA module's spec (3V3 only if it accepts it; check
  before tying a 5 V-powered encoder output into a GPIO).
- The UART link is 3.3 V TTL with 100 Ω series resistors on TX, 10 kΩ
  pull-ups on RX and a shared GND. 460800 baud is the fallback rate.

## Build & run

ESP-IDF v6.1 via Docker (same setup as `../kev-p4`):

```bash
docker compose run --rm build     # compile
docker compose run --rm flash     # build + flash
docker compose run --rm monitor   # serial console
```

The serial port defaults to `/dev/ttyACM0` (native USB Serial/JTAG). For a
USB-UART bridge board:

```bash
KEV_S3_PORT=/dev/ttyUSB0 docker compose run --rm flash
KEV_S3_PORT=/dev/ttyUSB0 docker compose run --rm monitor
```

If the port is busy, kill the holder on the host first:

```bash
fuser -k /dev/ttyACM0; sleep 2
```

**Console:** this board's USB is the S3's native **USB Serial/JTAG**
(`303a:1001`), so `sdkconfig.defaults` sets the primary console to USB
Serial/JTAG (`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`). With the default UART0
console, boot logs are mirrored to USB but the banner and link/status logs
go to GPIO43/44, where nothing is attached. Delete a stale `sdkconfig` when
switching console settings.

The console reports boot pin assignments, `P4 link up` / `P4 link down`,
target-timeout failsafe engagement, stall faults and brownout-reset warnings.
The P4 System/Settings tabs show the live S3 link status and robot telemetry.

## Behaviour and safety

- The core-0 link task validates frames, clamps targets to S3-owned limits
  (±35° pan, ±20° tilt, ±0.5 m/s wheel linear speed) and rejects non-finite
  values.
- The core-1 motion task runs a fixed 20 ms tick. If no valid target is
  younger than 300 ms, it enters failsafe: fault flags are reported and all
  four motor PWM outputs ramp to zero.
- PWM is ramped (10 counts per 20 ms tick, 0→255 in ~0.5 s), never slammed.
- **Head stall guard:** above PWM 60, after a 200 ms grace period, a motor
  whose encoder moves fewer than 2 counts per tick for 250 ms latches a head
  fault. Head motors stop immediately and `S3_HEAD_FLAG_FAULT` is reported.
  An explicit zero head target clears the latched fault.
- A brownout reset on the previous boot is reported at startup — that means
  the motor supply dipped under load; fix the supply, not the code.
- Head encoder counters use PCNT overflow compensation so counts do not jump
  at the hardware wrap point.

## Signs and calibration

All wiring and tuning knobs live in `main/s3_config.h`:

| Group | Macros |
| --- | --- |
| Motor/encoder signs | `M1_SIGN`, `M2_SIGN`, `E1_SIGN`, `E2_SIGN`, `WHEEL_L_SIGN`, `WHEEL_R_SIGN` (all `+1` defaults) |
| Motor driver | `PWM_FREQ` 10000 Hz, `RAMP_STEP` 10, `DT_MS` 20, `MIN_PWM` 60, `MIN_COUNTS` 2, `STALL_MS` 250, `GRACE_MS` 200 |
| Head differential | `HEAD_COUNTS_PER_DEG` 10.0f, `HEAD_AXIS_A_IS_PAN` 1, `HEAD_KP_PWM_PER_DEG` 8.0f, `HEAD_SETTLE_TOL_DEG` 1.0f, `HEAD_DEADBAND` 1.5f, `HEAD_LPF_MS` 120.0f, `HEAD_MAX_RATE` 90.0f, `HEAD_SETTLE_MS` 300 |
| Head limits | `HEAD_PAN_LIMIT` 35°, `HEAD_TILT_LIMIT` 20° (pan positive looks right, tilt positive looks down) |
| Wheels | `WHEEL_MAX_LINEAR_MPS` 0.5f, `WHEEL_TRACK_M` 0.20f |
| Failsafe | `LINK_TIMEOUT_MS` 500, `TARGET_TIMEOUT_MS` 300 |

The head calibration constants and KP are **placeholders** and must be tuned
on the real mechanism. Determine signs with the motors lifted and the supply
current-limited:

1. **Encoder sign, one motor at a time.** Pick the physical direction you want
   to call positive for each motor. If its counter falls while it turns that
   way, invert the corresponding `E*_SIGN`.
2. **Motor sign.** Command equal positive motion on both head motors: both
   counters should move the same way (axis A changes, axis B stays ~0) and
   the head should move along one axis only. If one motor runs backwards,
   flip that `M*_SIGN` and retest.
3. **Name the axes.** Command opposite motor motion: axis B should move and
   axis A stay ~0. Whichever of axis A / axis B physically pans determines
   `HEAD_AXIS_A_IS_PAN`.
4. **Scale and gain.** Replace the placeholder counts-per-degree, gain, rate
   and settle values with measurements from the real mechanism.

See [`docs/PROTOCOL.md`](../../docs/PROTOCOL.md) for the complete wire
format, message IDs, rates, timeouts and safety behaviour.
