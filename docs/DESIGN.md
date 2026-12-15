# Core distribution and P4–S3 link design

## Intent

The current task layout grew by pinning tasks wherever they were added:
LVGL, touch, camera, face tracking and backlight all sit on P4 core 1 while
core 0 holds only the render task; network and RTSP tasks are unpinned and
float between both HP cores; the S3 runs only a head-motor test with no link
to the P4.

This design replaces that with one explicit rule: **every domain has one
owner, every task is pinned to a core, and every piece of hardware has one
master.**

- **S3** is the always-on body controller: four motors, presence, power and
  battery (the last three are future work).
- **P4 LP core** is the always-on board I/O core: slow I/O only.
- **P4 HP cores** are on-demand compute, split by one axis:
  **core 0 = interactive/control**, **core 1 = media/throughput**.

## Goals

- A single systematic split across the three P4 domains (LP, core 0, core 1)
  and the two S3 domains (core 0, core 1).
- S3 owns all four motors: two head motors coupled through a mechanical
  differential (pan/tilt) and two wheel motors (differential drive).
  P4 sends targets only; S3 computes movement and enforces safety.
- P4 LP keeps sole ownership of the panel I²C bus and slow board I/O; it is
  not involved in the S3 link or wake handshake.
- P4 core 0 owns all interactive timing plus the P4↔S3 link and command
  arbitration. P4 core 1 owns the camera/vision pipeline, RTSP and network.
- A framed, checked UART link between P4 and S3 with deterministic failsafe
  behaviour on timeout.

## Non-goals

- Implementing presence sensing, battery monitoring, or the P4 power state
  machine now. The link and ownership boundary reserve room for them.
- Moving the eyes to S3. Eyes are computed and rendered entirely on P4.
- Moving touch, camera SCCB, ATtiny88 control or the panel bus off the LP
  core.
- Defining the exact OTA update mechanism beyond the transport constraint
  below.

## Anti-goals

- Unpinned tasks or tasks whose core changes based on load.
- A cross-core shortcut that lets an HP task touch hardware owned by the LP
  core or the S3.
- Motor loops whose safety depends on the P4 being awake or responsive.

## Constraints

- ESP-IDF project, P4 and S3 built/flashed through their Docker compose
  helpers.
- The LP core already owns the panel I²C bus and talks to HP through the
  LP-RAM command ring (`lp_link_cmd`); this boundary stays.
- Existing head behaviour that feeds the face tracker must survive: deadband,
  low-pass, rate limit, settle/busy window used to pause motion detection.
- Head convention: pan positive looks right, tilt positive looks down,
  camera centre at (0.5, 0.5); current limits are pan ±35° and tilt ±20°.
- The S3 bootloader only listens on UART0, so S3 firmware updates go over
  the UART1 link (OTA messages); the FTDI header on UART0 is the recovery
  path.
- Hardware pin tables and electrical notes below replace the old
  `UART_DESIGN.md`.

## Approaches considered

### Motor control placement

1. **P4 closes the motor loops and S3 executes raw PWM/velocity commands.**
   Rejected: the S3 is always-on and must be able to stop the body when the
   P4 is asleep or the link dies. Putting real-time loops on P4 also makes
   them compete with vision and UI.
2. **S3 closes the loops from P4 targets (chosen).** P4 computes *where*
   (head pan/tilt from the face box or motion ROI; wheel linear/yaw-rate
   from the control plane), S3 computes *how* (kinematics, ramp, encoder
   loops, stall detection) and enforces failsafe locally.

### S3 link and wake ownership

1. **LP core relays the S3 link and wake handshake.** Rejected: the carrier
   already gives S3 a dedicated low-power IRQ pin and P4 EN, so S3 can wake
   the P4 directly. LP is already busy as the panel I²C master and stays a
   pure slow-I/O core.
2. **P4 core 0 owns the UART link (chosen).** It matches the interactive/
   control domain and keeps LP decoupled from the link protocol.

### P4 HP split

1. **Keep the current layout** (render on core 0; LVGL, touch, camera,
   face and backlight on core 1; net/RTSP floating). Rejected: the comment
   in `cam.c` says core 0 is for display/LVGL, but LVGL is actually on core 1,
   so UI and the whole media pipeline contend on one core.
2. **Core 0 = interactive/control, core 1 = media/throughput (chosen).**
   UI latency is isolated from throughput work and priorities can be ordered
   sensibly inside each core.

## Design

### Domain ownership

| Domain | Core | Owns |
| --- | --- | --- |
| **S3 — always-on body** | Core 0 | Presence (future), power/wake state machine, battery (future), UART link task, heartbeat/timeouts, S3 OTA-over-link handling |
| | Core 1 | 4-motor real-time loop: head differential kinematics + control, wheel differential drive + control, encoders, ramp, stall/safety, target timeout failsafe |
| **P4 LP — always-on board I/O** | LP | Slow I/O only: touch polling, ATtiny88 power/backlight/fade, OV5647 SCCB/telemetry, slow sensors/buttons; sole owner of the panel I²C bus |
| **P4 interactive/control** | Core 0 | LVGL, render/vsync, touch consumer, eyes (gaze/expression state and rendering), S3 link task, target arbitration (local UI vs remote) |
| **P4 media/throughput** | Core 1 | Camera capture, motion, face detection/tracking, RTSP/H.264, Wi-Fi/net, robot link |

### S3 responsibility split

- **Core 0 (management/control):** parses and validates link frames, checks
  heartbeats and target freshness, passes targets to the motion core via a
  queue, aggregates telemetry for P4, and will host presence/power/battery.
  The motor loop never touches UART directly.
- **Core 1 (real-time motion):** fixed-period control tick for all four
  motors:
  - **Head:** two motors driving a mechanical differential. The two axes are
    the sum and difference of the motor motions, mapped to pan and tilt by
    calibrated kinematics. S3 applies deadband, low-pass, rate limit and
    settle detection, closes the loop on the head encoders, and reports
    measured pan/tilt plus busy/settled and any stall/fault.
  - **Wheels:** two wheel motors in a differential-drive layout. S3 mixes
    body-frame linear velocity and yaw rate into left/right wheel targets,
    handles ramps and speed feedback, and reports speeds, odometry and
    stall/fault.
  - **Safety:** ramp head and wheels to zero on target timeout or link loss;
    stall detection stops the affected motion and reports a fault.

The current `kev-s3` test sketch is hardware bring-up only; its motor/encoder
drivers are folded into the real firmware behind the link and motion modules.

### P4 LP

Unchanged in role: touch polling, ATtiny88 power/backlight/fade, OV5647
SCCB/telemetry and slow sensors/buttons. HP talks to it only through the
existing mailbox. LP does not own the S3 link and does not participate in
waking the P4.

### P4 HP core assignment

- **Core 0:** `lvgl`, `render`, touch consumer, eyes, S3 link task. A target
  arbiter combines local UI and `robot_link` wheel requests into one wheel
  target stream; the same path dispatches head targets from face/motion.
- **Core 1:** camera capture, motion, face detection/tracking, RTSP
  transmit/server, Wi-Fi/net, robot link.
- Every task is pinned explicitly; no HP task floats between cores. Priorities
  inside each core put interactive timing (render/touch/LVGL) above link
  housekeeping on core 0, and camera/face vision above streaming and network
  on core 1.

### P4 ↔ S3 boundary

- **P4 computes where.** `head.c` shrinks to look-point → pan/tilt degree
  mapping and a cached copy of S3 telemetry for `head_busy()`/`head_state()`.
  Deadband, LPF, rate limit, simulated angles and settle timing leave P4.
  Motion-pause keeps working from S3's busy/settled telemetry.
- **S3 computes how.** Head pan/tilt degrees become head-motor targets through
  differential kinematics; wheel `(linear, yaw-rate)` becomes wheel-motor
  targets. S3 owns calibration signs, limits and encoder loops.
- **Eyes never involve S3.** The eye state machine uses the latest face/motion
  result from P4 core 1 and runs with the UI on core 0.

### UART link and protocol

- Framing: COBS frames with a versioned header (message type, sequence
  number) and CRC-16 over header and payload. Unknown or corrupt frames are
  dropped and counted.
- **P4 → S3:**
  - `SET_HEAD(pan, tilt)` — target head angles in degrees.
  - `SET_WHEEL(linear, yaw_rate)` — body-frame velocity and yaw rate.
  - `HEARTBEAT` / stop request.
- **S3 → P4:**
  - `HEAD_STATE(pan, tilt, busy/settled, fault)`.
  - `WHEEL_STATE(speed, odometry, stall/fault)`.
  - `HEARTBEAT` / status.
  - Future presence/battery/power events.
- Link task on P4 core 0 owns UART1; exact message IDs, byte layouts, rates,
  timeout values and queue depths are left to implementation. Timeouts are a
  few link periods, tuned so one dropped frame does not stop motion but a dead
  link does.
- S3 OTA messages travel over the same UART1 link; UART0 on the S3 remains the
  FTDI recovery console.

### Wake, power and failure behaviour

- S3 is always on whenever the robot is powered. Presence and the power state
  machine are future work on S3 core 0; the source (external radio/IR or the
  S3's own radio) is not decided yet.
- To wake the P4, S3 asserts its low-power IRQ line to P4 GPIO4; a cold boot
  can be forced through the open-drain P4 EN line. Once the P4 is up, the
  UART link comes up and targets/telemetry flow.
- While the P4 is asleep or the link is down, S3 holds motors safe (ramped
  to zero). P4 treats stale telemetry as link-lost and shows that state.
- Future P4 power state: HP cores sleep while LP stays available for slow
  I/O. The exact sleep mode and LP duty cycling are left to the power design.

### Hardware and wiring

**P4 side (carrier schematic)**

| Connector | Signal | Header pin | GPIO | Direction |
| --- | --- | --- | --- | --- |
| UART | TX | J2-1 | 52 | P4 → S3 RX |
| UART | RX | J2-2 | 51 | S3 TX → P4 |
| Control | S3_EN | J2-9 | 50 | P4 → S3 EN (open-drain) |
| Control | S3_BOOT | J2-10 | 49 | P4 → S3 BOOT/GPIO0 (open-drain) |
| Control | IRQ | J2-12 | 4 | S3 → P4 (low-power pin, can wake the P4) |
| Control | P4 EN | J1-4 | board EN | S3 → P4 reset (open-drain) |

**S3 side**

Head motor drive uses GPIO 4–7, head encoders use GPIO 12–15, and the wheel
driver uses GPIO 8–11 (two motors × two H-bridge inputs). The remaining link
and control pins are suggested, not yet fixed on a board:

| Signal | Suggested S3 pin |
| --- | --- |
| UART1 TX (to P4 GPIO51 RX) | GPIO17 |
| UART1 RX (from P4 GPIO52 TX) | GPIO18 |
| IRQ out (to P4 GPIO4) | GPIO16 |
| Drive for P4 EN | GPIO21 (open-drain) |
| S3 EN | the S3 board's EN pin (not a GPIO) |
| S3 BOOT | the S3's GPIO0 (BOOT button pin) |

Wheel encoders, if fitted, need four additional S3 pins; none are allocated
yet.

**Settings and parts**

- **P4:** UART1 on GPIO52/51. UART0 stays on the board's own USB-serial chip.
- **S3:** UART1 for the P4 link. UART0 (GPIO43/44) stays free for the FTDI
  header.
- **Baud rate:** 921600, with 460800 as a fallback.
- **UART:** 100 Ω series resistor on each TX, 10 kΩ pull-up on each RX, and a
  GND pin in the connector.
- **IRQ:** 100 kΩ pull-down on the P4 side, and a GND pin in the control
  connector.
- **S3_EN, S3_BOOT, P4 EN:** open-drain only, never push-pull. Both boards
  have their own pull-ups. Add a 1 kΩ series resistor at the driving end.

### Module changes

**P4**

- New S3 link module on core 0: UART1 driver, COBS/CRC framing, heartbeat,
  command/telemetry queues.
- `head.c`/`head.h`: target generation and telemetry cache only.
- `lvgl_app.c`, `touch.c`, `panel.c` backlight fade: pin to core 0 with
  `render.c`.
- `cam.c`, `face_task.c`, `net.c`, `rtsp_stream.c`, `robot_link.c`: pinned to
  core 1 with priorities ordered vision before streaming/network.
- `main.c` stays orchestration only; robot-link commands are routed through
  the core 0 arbiter rather than touching motors directly.

**S3**

- Core 0: link + management task (later presence/power/battery).
- Core 0/core 1 shared queue interface for targets and telemetry.
- Core 1: motion task covering head differential kinematics and wheel
  differential drive, with safety/failsafe.

## Left to the builder

- Wheel encoder pin allocation and whether wheel encoders are fitted.
- Exact message IDs, byte layouts, sequence/ack policy, publish rates, queue
  depths and timeout values.
- Head differential kinematics calibration, motor/encoder sign table, speed
  and acceleration limits, stall thresholds.
- Stall policy detail (stop only affected axis vs whole body) once mechanics
  are known.
- Presence sensor choice and P4 HP sleep mode; kept out of this rework.
