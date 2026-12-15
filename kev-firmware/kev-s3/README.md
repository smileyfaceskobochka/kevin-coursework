# kev-s3 — differential head mechanism test

Benches the mechanical differential on **Kevin's head**: two JGA DC motors
(with quadrature encoders) driven by **one TC1508A** dual H-bridge module,
controlled from an **ESP32-S3**. No display, no UI — UART console only.

The point of the test is to prove the differential kinematics and get the
wiring/signs right before any head controller is written against it:

```
axis A = (cnt1 + cnt2) / 2    motors turn the SAME way
axis B = (cnt1 - cnt2) / 2    motors turn OPPOSITE ways
```

## Wiring

| Signal | ESP32-S3 GPIO | Notes |
|---|---|---|
| M1 IN1 / IN2 | 4 / 5 | TC1508A A-channel inputs (LEDC PWM) |
| M2 IN1 / IN2 | 6 / 7 | TC1508A B-channel inputs (LEDC PWM) |
| M1 encoder A / B | 12 / 13 | quadrature, HW pulse counter, pull-ups on |
| M2 encoder A / B | 14 / 15 | quadrature, HW pulse counter, pull-ups on |

- Power the TC1508A motor supply (VM) from a supply rated for the motors —
  **never from the devkit's 3V3 rail**. Logic side comes from the S3.
- **Common ground**: S3 GND, TC1508A GND and the motor supply must share GND.
- Encoder VCC per the JGA module's spec (3V3 if it accepts it; check before
  tying a 5V-powered encoder output into a GPIO).
- GPIO 4–7 and 12–15 avoid the S3's strapping pins, native USB (19/20) and
  the UART console (43/44), so nothing here fights the monitor.

## Build & run

ESP-IDF v6.1 via Docker (same setup as `../kev-p4`):

```bash
docker compose run --rm build     # compile
docker compose run --rm flash     # build + flash
docker compose run --rm monitor   # serial console / keyboard control
```

Port defaults to `/dev/ttyACM0`; for a USB-UART bridge board use
`KEV_S3_PORT=/dev/ttyUSB0 docker compose run --rm flash`. If the port is
busy: `fuser -k /dev/ttyACM0; sleep 2` on the host first.

**Console:** this board's USB is the S3's native **USB Serial/JTAG**
(`303a:1001`), so `sdkconfig.defaults` sets the primary console to USB
Serial/JTAG (`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`). With the default
UART0 console instead, boot logs still appear in the monitor (they are
mirrored to the secondary USB console) but the banner, `spd=` telemetry
and keyboard control silently go to GPIO43/44, where nothing is attached.
Note the fix only takes effect after a rebuild **and reflash** — a stale
`sdkconfig` also overrides `sdkconfig.defaults`, so delete it when
switching console settings.

## Controls

| Key | Action |
|---|---|
| `q` / `a` | M1 forward / reverse |
| `w` / `s` | M2 forward / reverse |
| `z` / `c` | both motors same direction / reversed (**axis A**) |
| `x` / `v` | motors opposite / opposite reversed (**axis B**) |
| `space` | stop both (PWM ramped to 0, then off) |
| `+` / `-` | speed ±15 (of 255), takes effect on the next command |
| `r` | reset both encoder counters |
| `e` | stall guard on/off |

Telemetry every 200 ms:

```
spd=140  m1 pwm=140 cnt=12345  m2 pwm=140 cnt=12344  | axisA=12344 axisB=0
```

Exit the monitor with Ctrl-`]` — but press `space` first: leaving the
monitor does **not** stop the motors.

## Getting the signs right

`M1_SIGN`, `M2_SIGN`, `E1_SIGN`, `E2_SIGN` at the top of `main/main.c` are
the only knobs; the correct values depend on how the motors/encoders happen
to be mounted and wired, so determine them empirically:

1. **Encoder sign, one motor at a time.** Send `q`: note which way M1
   physically turns and whether `cnt` rises or falls. Pick M1's "forward"
   (the way you just ran it) as positive — if `cnt` fell, set `E1_SIGN=-1`.
   Repeat with `w` for `E2_SIGN`. After this, "+1 command" ⇒ counter rises
   for both motors.
2. **Motor sign.** With encoder signs fixed, send `z` (both "+1"). Both
   counters should move the same way (axis A changes, axis B stays ~0) and
   the head should move along ONE axis only. If one motor runs backwards
   relative to the other under `z`, flip that motor's `M*_SIGN` and retest.
3. **Name the axes.** Send `x`: axis B should move and axis A stay ~0.
   Watch the head: whichever of `z`/`x` pans and whichever tilts, write it
   down here — the future head controller needs `axisA = pan or tilt?`.

Expected result of a correct setup: `z` drives one head axis with the other
axis's counter flat, `x` drives the other axis with its counter flat — even
while both motors are spinning the whole time.

## Safety behaviour in the firmware

- PWM is ramped (10 counts / 20 ms tick, 0→255 in ~0.5 s), never slammed.
- **Stall guard** (default on): above PWM 60, after a 200 ms grace period,
  if a motor's encoder moves < 2 counts/tick for 250 ms, both motors stop
  and `*** STALL on motor N ***` is printed. Toggle with `e`.
- A brownout reset on the previous boot is reported at startup — that means
  the motor supply dipped under load; fix the supply, not the code.

## Knobs (`main/main.c`)

| Define | Default | Meaning |
|---|---|---|
| `PWM_FREQ` | 10000 Hz | LEDC frequency; try 20000 if the motors whine |
| `RAMP_STEP` | 10 / tick | ramp rate |
| `MIN_PWM` / `MIN_COUNTS` / `STALL_MS` | 60 / 2 / 250 ms | stall detection thresholds |
| `M1_SIGN` … `E2_SIGN` | all `+1` | see "Getting the signs right" |

Encoder counters use the PCNT overflow compensation (`accum_count`), so
`cnt`/`axisA`/`axisB` don't jump at the ±32000 hardware wrap during a long
test run.
