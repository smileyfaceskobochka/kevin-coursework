# P4 ↔ S3 UART link protocol

The shared codec lives in `kev-firmware/components/s3_proto/` and is compiled
unchanged by both firmware projects and the host test. The header is
`s3_proto.h`; the host test is `test/test_s3_proto.c`.

## Physical link

- P4 UART1: TX GPIO52, RX GPIO51, 921600 baud, 8N1, no flow control.
- S3 UART1: TX GPIO17, RX GPIO18, 921600 baud, 8N1, no flow control.
- Logic level is 3.3 V TTL; TX and RX are cross-connected (P4 TX → S3 RX and
  S3 TX → P4 RX).
- 460800 baud is the planned fallback rate if 921600 proves unreliable on the
  harness. It must be changed consistently on both sides
  (`S3_UART_BAUD` in `kev-p4/main/s3_link.c`, `LINK_BAUD` in
  `kev-s3/main/s3_config.h`).

## Wire format

All multi-byte integer fields and IEEE-754 binary32 floats are
**little-endian**. One message is encoded as:

```
COBS( version | type | seq(2) | payload(N) | crc16(2) ) 0x00
```

- `version`: 1 byte, currently `1` (`S3_PROTO_VERSION`).
- `type`: 1 byte message ID.
- `seq`: 16-bit sequence number, incremented by the sender for every encoded
  frame and wrapping modulo 65536. There is no ACK or retransmission.
- `payload`: 0–24 bytes (`S3_PROTO_MAX_PAYLOAD`).
- `crc16`: CRC-16/CCITT-FALSE (polynomial `0x1021`, initial value `0xFFFF`,
  no reflection, no final XOR) computed over `version` through the end of the
  payload.
- The complete raw frame is COBS-encoded so it contains no `0x00` bytes, then
  a single `0x00` byte is appended as the frame delimiter. Decoding receives
  the COBS bytes with the delimiter already removed.

Maximum frame size is 40 bytes (`S3_PROTO_FRAME_MAX`). The receiver discards
truncated or malformed COBS input, wrong-version frames, bad-CRC frames,
unknown message types and frames with an unexpected payload length; parsing
resumes at the next `0x00` delimiter. Oversized frames are discarded until
the next delimiter. Corrupt frames do not reset or block the UART parser.

## Messages

| ID | Name | Direction | Payload length | Payload |
| --- | --- | --- | --- | --- |
| `0x01` | `HEARTBEAT` | both | 4 | `u32 uptime_ms` |
| `0x02` | `STOP` | P4 → S3 | 0 | — |
| `0x10` | `SET_HEAD` | P4 → S3 | 8 | `f32 pan_deg`, `f32 tilt_deg` |
| `0x11` | `SET_WHEEL` | P4 → S3 | 8 | `f32 linear_mps`, `f32 yaw_rate_radps` |
| `0x20` | `HEAD_STATE` | S3 → P4 | 9 | `f32 pan_deg`, `f32 tilt_deg`, `u8 flags` |
| `0x21` | `WHEEL_STATE` | S3 → P4 | 17 | `f32 linear_mps`, `f32 yaw_rate_radps`, `f32 odom_left_m`, `f32 odom_right_m`, `u8 flags` |

Future presence, battery and power events are reserved for the same link but
are not defined in protocol version 1.

### Flag bits

`HEAD_STATE.flags`:

| Bit | Name | Meaning |
| --- | --- | --- |
| `0x01` | `S3_HEAD_FLAG_BUSY` | Head is moving or inside the settle window |
| `0x02` | `S3_HEAD_FLAG_FAULT` | Stall/fault latched, or targets are stale |

`WHEEL_STATE.flags`:

| Bit | Name | Meaning |
| --- | --- | --- |
| `0x01` | `S3_WHEEL_FLAG_STALL` | Wheels stalled (reserved; current wheel path has no encoder stall check) |
| `0x02` | `S3_WHEEL_FLAG_FAULT` | Wheel fault or targets are stale |
| `0x04` | `S3_WHEEL_FLAG_ENC_VALID` | Wheel encoder feedback is valid; currently always clear because no wheel encoders are allocated |

## Rates and timeouts

| Item | Value | Source |
| --- | --- | --- |
| P4 `SET_HEAD` + `SET_WHEEL` send period | 20 ms | `S3_LINK_PERIOD_MS` in `kev-p4/main/s3_link.c` |
| P4 `HEARTBEAT` period | 100 ms | `S3_HEARTBEAT_MS` in `kev-p4/main/s3_link.c` |
| P4 link-loss timeout | 500 ms without a valid S3 frame | `S3_LINK_TIMEOUT_MS` |
| P4 link task polling delay | 5 ms loop | `vTaskDelay` in `link_task` |
| S3 telemetry send period | 20 ms | `LINK_STATE_PERIOD_MS` in `kev-s3/main/s3_link.c` |
| S3 heartbeat period | 100 ms | `LINK_HEARTBEAT_MS` |
| S3 link task tick | 10 ms | `LINK_TASK_PERIOD_MS` |
| S3 target freshness timeout | 300 ms | `TARGET_TIMEOUT_MS` in `kev-s3/main/s3_config.h` |
| S3 link-state log timeout | 500 ms | `LINK_TIMEOUT_MS` in `kev-s3/main/s3_config.h` |
| S3 motion control tick | 20 ms | `DT_MS` in `kev-s3/main/s3_config.h` |

Any valid frame received from P4 updates the pending target timestamp, so a
stream of heartbeats plus recent `SET_HEAD`/`SET_WHEEL` targets keeps the
targets fresh. `STOP` sets all four targets to zero and keeps them valid,
causing the normal ramps to take the motors to zero. If no valid P4 frame
arrives within 300 ms, S3 treats targets as stale and enters failsafe.

## Safety behaviour

- **S3 target sanitising:** non-finite head or wheel floats are ignored.
  Head targets are clamped to ±35° pan and ±20° tilt; wheel linear speed is
  clamped to ±`WHEEL_MAX_LINEAR_MPS` (0.5 m/s). S3 owns the limits.
- **Failsafe:** when targets become stale, or no target has ever arrived, S3
  clears its motion controller filters, sets `S3_HEAD_FLAG_FAULT` and
  `S3_WHEEL_FLAG_FAULT`, and ramps all four motor PWM outputs to zero at
  `RAMP_STEP` (10 counts per 20 ms tick). Fresh valid targets clear the
  failsafe and resume motion.
- **Ramping:** every motor output ramps toward its desired value by
  `RAMP_STEP` per control tick; outputs are never slammed.
- **Head stall guard:** when applied PWM magnitude is at least `MIN_PWM` (60),
  after a `GRACE_MS` (200 ms) startup grace period, an encoder movement below
  `MIN_COUNTS` (2 counts/tick) for `STALL_MS` (250 ms) latches a head fault.
  The head motors are immediately stopped and `S3_HEAD_FLAG_FAULT` is
  reported. A latched fault is cleared by an explicit zero head target
  (`pan` and `tilt` both near 0°), or by the failsafe reset path.
- **P4 link loss:** after 500 ms without a valid S3 frame, P4 marks the link
  offline, logs the transition, and clears `head_busy()` (telemetry is no
  longer trusted; motion detection is not paused indefinitely). The link
  comes back automatically when valid S3 frames resume.

## Head control and wheel mixing on S3

Head kinematics use the two motor encoder counts:

```
axis A = (count1 + count2) / 2
axis B = (count1 - count2) / 2
axis_angle = axis_count / HEAD_COUNTS_PER_DEG
```

`HEAD_AXIS_A_IS_PAN` maps axis A to pan or tilt. The differential mixing
command is `m1 = axisA + axisB`, `m2 = axisA - axisB`. Head control applies a
deadband (`HEAD_DEADBAND`, 1.5°), low-pass filter (`HEAD_LPF_MS`, 120 ms),
rate limit (`HEAD_MAX_RATE`, 90°/s), proportional gain
(`HEAD_KP_PWM_PER_DEG`, 8 PWM/degree) and settle window (`HEAD_SETTLE_MS`,
300 ms, tolerance `HEAD_SETTLE_TOL_DEG`, 1°). `S3_HEAD_FLAG_BUSY` remains set
until the reference is at rest and the measured error stays within tolerance
for the settle window.

Wheel mixing uses differential drive:

```
v_left  = linear - yaw_rate * (WHEEL_TRACK_M / 2)
v_right = linear + yaw_rate * (WHEEL_TRACK_M / 2)
pwm     = clamp(v / WHEEL_MAX_LINEAR_MPS * 255, -255, 255)
```

Wheel telemetry and odometry are currently **open-loop estimates** from the
applied PWM (`applied_pwm / 255 * WHEEL_MAX_LINEAR_MPS`), because no wheel
encoders are allocated. `S3_WHEEL_FLAG_ENC_VALID` therefore remains clear.

## Remote wheel mapping placeholder

On P4, the core-0 `s3_link` task arbitrates wheel targets:

- `s3_link_set_wheel_target(linear, yaw)` stores a local target. If either
  component is non-zero, that local target is sent as `SET_WHEEL`.
- Otherwise the last `robot_link_movement()` value from the PC WebSocket
  packet is mapped to linear speed:
  - `movement == 0` → linear 0 m/s, yaw 0.
  - otherwise `linear = ((movement - 128) / 128) * 0.5 m/s`, yaw 0.
- `movement` and yaw are placeholders until a local control path and
  closed-loop wheel behaviour are specified.

## Tuning and calibration notes

All S3 pins, signs and tuning constants live in
`kev-s3/main/s3_config.h`:

- Motor/encoder signs: `M1_SIGN`, `M2_SIGN`, `E1_SIGN`, `E2_SIGN`,
  `WHEEL_L_SIGN`, `WHEEL_R_SIGN`.
- Head calibration placeholders: `HEAD_COUNTS_PER_DEG`,
  `HEAD_AXIS_A_IS_PAN`, `HEAD_KP_PWM_PER_DEG`, `HEAD_SETTLE_TOL_DEG`,
  limits, deadband, LPF, rate limit and settle time. These are **not**
  calibrated on the real mechanism yet.
- Wheel placeholders: `WHEEL_MAX_LINEAR_MPS` (0.5 m/s) and `WHEEL_TRACK_M`
  (0.20 m).
- Safety/timing: `PWM_FREQ` (10 kHz), `RAMP_STEP`, `DT_MS`, `MIN_PWM`,
  `MIN_COUNTS`, `STALL_MS`, `GRACE_MS`, `LINK_TIMEOUT_MS`,
  `TARGET_TIMEOUT_MS`.

## Host test

```bash
cd kev-firmware/components/s3_proto
gcc -std=c11 -Wall -Wextra -Werror -Iinclude s3_proto.c test/test_s3_proto.c \
  -o /tmp/test_s3_proto
/tmp/test_s3_proto   # prints "s3_proto tests passed"
```
