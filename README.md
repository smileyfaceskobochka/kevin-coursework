# Kevin — robot firmware and coursework

This repository contains the firmware and supporting design material for
**Kevin**, a small expressive robot built around an ESP32-P4 display/camera
board and an ESP32-S3 body controller.

The firmware is split into two ESP-IDF v6.1 projects that share one small
protocol component:

- `kev-firmware/kev-p4/` — ESP32-P4 + DSI display firmware: LVGL UI, camera,
  face tracking, motion detection, H.264 RTSP streaming, Wi-Fi over the
  on-board ESP32-C6, WebSocket robot link, and the P4 side of the S3 link. A
  host-side SDL2 UI emulator lives in `kev-p4/emulator/`.
- `kev-firmware/kev-s3/` — ESP32-S3 body controller: always-on UART link task
  on core 0 and a real-time four-motor task on core 1 (two head motors through
  the mechanical differential, two wheel motors in a differential drive).
- `kev-firmware/components/s3_proto/` — shared COBS + CRC-16 framing and
  message codec, with a host unit test.

## Architecture at a glance

Each domain has one owner and every task is explicitly pinned:

| Domain | Core | Responsibility |
| --- | --- | --- |
| S3 body controller | Core 0 | UART1 link to P4, heartbeat/timeouts, future presence/power/battery |
| S3 body controller | Core 1 | 4-motor real-time loop, head/wheel kinematics, ramps, stall and failsafe |
| P4 LP core | LP | Slow board I/O: touch, ATtiny88 power/backlight, camera SCCB, panel I²C master |
| P4 interactive/control | Core 0 | LVGL, render, touch consumer, eyes, S3 link, wheel target arbitration |
| P4 media/throughput | Core 1 | Camera capture, motion, face tracking, RTSP/H.264, Wi-Fi/net, robot link |

P4 computes *where* the head and wheels should go and sends targets over a
framed UART link. S3 computes *how*: it owns motor ramps, encoder feedback,
head differential control, wheel mixing, stall detection and the local
failsafe that stops all motors if P4 targets go stale. See `docs/DESIGN.md`
for the authoritative design.

The robot joins Wi-Fi and answers as **`kevin.local`** (mDNS and DHCP
hostname `kevin`), advertising its RTSP stream as `_rtsp._tcp`. Wi-Fi
credentials, display brightness and the other user settings can be changed
on the Settings tab and are persisted in NVS.

## Quick start

```bash
# Build P4 firmware
cd kev-firmware/kev-p4
docker compose run --rm build

# Build S3 firmware
cd ../kev-s3
docker compose run --rm build

# Host test for the shared P4 <-> S3 protocol
cd ../components/s3_proto
gcc -std=c11 -Wall -Wextra -Werror -Iinclude s3_proto.c test/test_s3_proto.c \
  -o /tmp/test_s3_proto && /tmp/test_s3_proto

# Build the P4 UI emulator on the host (needs SDL2)
cd ../../kev-p4/emulator
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
./build/kev-ui-emulator --headless --seconds 2 --open 3 --screenshot settings.bmp
```

Full build, flash, emulator and network instructions are in
[`docs/BUILD.md`](docs/BUILD.md).

## Repository layout

| Path | Contents |
| --- | --- |
| `kev-firmware/kev-p4/` | ESP32-P4 firmware, Kconfig, UI sources, emulator |
| `kev-firmware/kev-s3/` | ESP32-S3 body-controller firmware |
| `kev-firmware/components/s3_proto/` | Shared link protocol component and host test |
| `docs/` | Design, architecture, protocol, hardware and build documentation |
| `content/`, `main.typ` | Coursework document sources |
| `KiCad/`, `SolidCraftParts/` | Mechanical/electrical design assets |

## Documentation

- [`docs/DESIGN.md`](docs/DESIGN.md) — authoritative core-distribution and
  P4–S3 link design
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — domain ownership, pinned
  tasks, data flow and network/mDNS behaviour
- [`docs/PROTOCOL.md`](docs/PROTOCOL.md) — wire format, messages, rates,
  failsafe behaviour and tuning notes
- [`docs/HARDWARE.md`](docs/HARDWARE.md) — pin tables, wiring and electrical
  notes for P4 and S3
- [`docs/BUILD.md`](docs/BUILD.md) — Docker builds, flashing, emulator and
  host tests
- [`kev-firmware/kev-p4/README.md`](kev-firmware/kev-p4/README.md) — display
  bring-up, benchmarks and emulator notes
- [`kev-firmware/kev-s3/README.md`](kev-firmware/kev-s3/README.md) — S3 body
  controller overview and wiring/tuning notes
