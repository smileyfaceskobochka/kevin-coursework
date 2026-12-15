# Firmware architecture

This document describes the implemented firmware layout. The authoritative
design intent is in [`DESIGN.md`](DESIGN.md).

## Domain ownership

| Domain | Core | Owns |
| --- | --- | --- |
| **S3 — always-on body** | Core 0 | `s3_link` UART1 protocol task, heartbeat/timeout tracking, telemetry send; future presence, power/wake and battery |
| | Core 1 | `motion` fixed 20 ms loop: head differential controller, wheel differential mixer, motor ramps, stall/safety, target-timeout failsafe, telemetry snapshot |
| **P4 LP — always-on board I/O** | LP | Touch polling, ATtiny88 power/backlight/fade, OV5647 SCCB/telemetry, slow board I/O, sole panel I²C master |
| **P4 interactive/control** | Core 0 | `render`, `lvgl`, touch consumer, eyes/gaze/sleep UI, backlight fade, `s3_link`, wheel target arbitration |
| **P4 media/throughput** | Core 1 | Camera capture, motion, face detection/tracking, RTSP/H.264, Wi-Fi/net, robot link |

HP tasks are created with `xTaskCreatePinnedToCore` (the face task uses
`xTaskCreatePinnedToCoreWithCaps` with a PSRAM stack). There are no floating
HP tasks in `kev-p4/main` or `kev-s3/main`.

### P4 pinned tasks

| Task | Core | Priority | Module |
| --- | --- | --- | --- |
| `render` | 0 | 5 | `render.c` |
| `lvgl` | 0 | 4 | `lvgl_app.c` |
| `touch` | 0 | 4 | `touch.c` |
| `sleep` | 0 | 3 | `ui/screens/sleep.c` |
| `blfade` | 0 | 3 | `panel.c` |
| `s3_link` | 0 | 3 | `s3_link.c` |
| `cam` | 1 | 5 | `cam.c` |
| `face` | 1 | 4 | `face_task.c` |
| `rtsp_tx` / `rtsp_srv` | 1 | 3 | `rtsp_stream.c` |
| `net` | 1 | 2 | `net.c` |
| `link_tx` | 1 | 2 | `robot_link.c` |

### S3 pinned tasks

| Task | Core | Priority | Module |
| --- | --- | --- | --- |
| `motion` | 1 | 5 | `motion.c` |
| `s3_link` | 0 | 3 | `s3_link.c` |

## Head target and telemetry path

1. **P4 core 1** — the face tracker and motion detector produce a look point
   in normalised camera coordinates. `head_look_at(nx, ny)` converts it to
   pan/tilt degrees using the head limits (±35° pan, ±20° tilt; pan positive
   looks right, tilt positive looks down). `head.c` now only stores targets
   and caches S3 telemetry; deadband, low-pass, rate limit, settle/busy timing
   and kinematics live on S3.
2. **P4 cross-core handoff** — `head.c` publishes target and telemetry
   snapshots with sequence counters (seqlock style), so core 1 face work and
   the core-0 link task never read torn floats.
3. **P4 core 0** — `s3_link` sends `SET_HEAD` every 20 ms, sends `SET_WHEEL`
   every 20 ms, and sends `HEARTBEAT` every 100 ms. It parses S3 telemetry
   and heartbeats; if no valid S3 frame arrives for 500 ms it marks the link
   offline and calls `head_link_set(false)`, which clears `head_busy()` so
   motion detection can resume. The System and Settings screens read the same
   link state.
4. **S3 core 0** — `s3_link` receives and validates frames, clamps head and
   wheel targets, stores pending targets and forwards them to `motion` with
   short critical sections. It sends `HEAD_STATE` and `WHEEL_STATE` every
   20 ms and `HEARTBEAT` every 100 ms.
5. **S3 core 1** — `motion` runs a 20 ms tick. If the last valid target is
   older than 300 ms (or no target has arrived), it sets head/wheel fault
   flags and ramps all four motors to zero. Otherwise it runs
   `head_diff_update()` and `wheel_diff_update()`, ramps PWM toward the
   desired values, drives the motors and publishes telemetry for the link
   task.

## Wheel target path

`robot_link` receives the PC's 4-byte control packet over WebSocket and
stores `volume`, `movement`, `action` and `mode`. On P4, `s3_link` arbitrates:

- A non-zero local target set via `s3_link_set_wheel_target(linear, yaw)` has
  priority over the remote command.
- When the local target is zero and `robot_link_movement()` is non-zero, the
  remote movement byte is mapped to linear speed:
  `((movement - 128) / 128) * 0.5 m/s`, yaw rate 0. `movement == 0` means
  stop.
- S3 mixes linear/yaw targets into left/right wheel PWM, ramps the outputs
  and reports open-loop speed and odometry. Wheel encoders are not allocated,
  so `S3_WHEEL_FLAG_ENC_VALID` stays clear.

## Eyes, UI and LP boundary

Eyes, gaze, expression state and the LVGL screens stay entirely on P4. The UI
orchestration is in `main/ui/app.c`; screen modules own their widgets.
Settings persist in a versioned, checksummed NVS blob (`settings.c`).

The LP core remains the sole owner of the panel I²C bus. HP code never
touches panel/touch/ATtiny/SCCB hardware directly after the LP takeover; it
uses the existing mailbox (`lp_link_cmd`). LP is not involved in the S3 link
or in the P4 wake handshake.

## Network and mDNS

Wi-Fi runs on the on-board ESP32-C6 through ESP-Hosted; the P4 uses the
ordinary ESP-IDF station API. `net.c` runs its task on core 1:

- Credentials saved in Settings take precedence. If the saved SSID is empty,
  the build-time `CONFIG_P4_WIFI_SSID` / `CONFIG_P4_WIFI_PASSWORD` values are
  used. An empty password means an open network. `net_apply_settings()`
  makes the network task reload and reconnect without a reboot.
- The station interface hostname is `kevin` (DHCP option 12). Once online,
  mDNS is initialised with hostname `kevin`, so the robot is reachable as
  **`kevin.local`**.
- The RTSP service is advertised as `_rtsp._tcp` on
  `CONFIG_P4_RTSP_PORT`, with TXT item `path=CONFIG_P4_RTSP_PATH`. With the
  defaults this is `rtsp://kevin.local:554/live`.
- RTSP and the WebSocket robot link are started once, after the first IP
  address is obtained; later reconnects reuse those services.
- If mDNS initialisation fails, the firmware logs a warning and the rest of
  networking continues to work by IP address.

## Future work

Reserved but not implemented in this rework:

- Presence sensing, the P4 power/wake state machine, and battery monitoring
  on S3 core 0. See [Presence sensing notes](#presence-sensing-notes) for the
  options and constraints identified so far.
- Wake handshake wiring/control (`IRQ` from S3 to P4 GPIO4, open-drain P4
  EN).
- S3 OTA over the UART1 link (UART0 FTDI header remains the recovery path).
- Wheel encoder pins and closed-loop wheel control.
- Real-time head calibration constants and final stall policy tuning.

### Presence sensing notes

Presence is assigned to S3 core 0 because it must keep working while the P4
and its camera are powered down. The intended coverage is someone near Kevin
(roughly a 5 m radius), reported as a debounced `present` / `motion` state
with calibration support.

Radio-only approaches considered:

- **BLE phone or beacon proximity** — passively scan advertisements and use
  RSSI with hysteresis and a hold timeout. Works without S3 joining a network
  and costs less idle power than continuous Wi-Fi RX, but only detects
  someone carrying a suitable device. RSSI is noisy, so 5 m is a calibrated
  near/far boundary rather than precise ranging.
- **Wi-Fi CSI motion sensing** — monitor channel-state variation on a link to
  a 2.4 GHz access point. This is the only radio-only option that can react
  to a person with no phone, but a single AP↔S3 link provides room-scale
  motion detection, not a hard 5 m radius or stationary-person detection.
  Movement beyond 5 m or behind a wall can still trigger it, and a still
  person disappears from the signal.

Reference projects reviewed:

- `wifi-radar` — desktop tool that scans RSSI fluctuations across several
  nearby access points and flags movement in the room. Treated as a concept
  reference only; it detects movement anywhere in the room, not proximity to
  Kevin.
- `WaveSight` — ESP-IDF project built on Espressif's `espressif/esp-radar`
  (ESP-CSI) component, with prebuilt libraries for ESP32-S3 among others. Its
  detection core is small and reasonable: `radar_start()` configures CSI on
  the AP BSSID and `radar_cb()` receives `waveform_jitter`, keeps a
  moving-window of samples, flags movement when enough samples exceed
  `move_threshold`, holds presence for `someone_timeout`, and learns empty-room
  thresholds during a ~60 s calibration. The rest of the project is a
  single ~3,200-line `app_main.c` carrying an embedded HTML/JS dashboard,
  cookie auth, SoftAP and LED effects; it also has logic bugs, for example
  `someone_status` is overwritten on every callback by the move-timeout
  check. Only the structure (`waveform_jitter` → filtered moving-window
  threshold → calibration baseline → debounced state) and the `esp-radar`
  component are worth reusing.

Constraints and proposed first pass:

- S3 needs its own STA connection and credentials for the 2.4 GHz network,
  provisioned separately from the P4/C6 network settings, because S3 must
  sense while P4 is asleep.
- Continuous Wi-Fi RX has a higher idle power cost than BLE scanning. Antenna
  placement inside Kevin and RF coexistence with the P4's 2.4 GHz radio need
  bench testing.
- First pass: a `presence` module on S3 core 0 wrapping `esp-radar`, exposing
  debounced present/motion state and calibration commands through the
  existing UART1 link protocol, with thresholds stored in NVS. Document
  "~5 m" as calibration and placement guidance, not a guaranteed radius.
- Actual P4 wake/power control still waits for the reserved IRQ/P4 EN wiring
  and power state machine.
