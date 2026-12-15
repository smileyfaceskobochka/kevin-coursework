# Building, flashing and testing

Both firmware projects build with ESP-IDF v6.1 inside the official
`espressif/idf:v6.1` Docker image using the `docker-compose.yml` helpers in
their directories. The compose helpers also mount the shared
`kev-firmware/components` directory at `/kev-components:ro` so both projects
see the `s3_proto` component. Native ESP-IDF builds discover the same
component as a sibling directory (`../components`).

The UI emulator and host protocol test build directly on the host and do not
need Docker.

## P4 firmware (`kev-p4`)

```bash
cd kev-firmware/kev-p4
docker compose run --rm build     # compile
docker compose run --rm flash     # build + flash over /dev/ttyACM0
docker compose run --rm monitor   # serial console (interactive)
```

If the flash port is busy, kill the holder on the host first:

```bash
fuser -k /dev/ttyACM0; sleep 2
```

The P4's own USB-serial bridge exposes UART0 through `/dev/ttyACM0`.

### Wi-Fi, mDNS and RTSP

The robot uses the on-board ESP32-C6 as a Wi-Fi co-processor over SDIO and
answers as `kevin.local` (DHCP hostname and mDNS hostname both `kevin`). The
Settings tab on the device can change the network at runtime: credentials are
stored in the versioned settings blob in NVS and applied without
rebuilding.

If no network is saved in Settings, the build-time fallback is the Kconfig
value under **P4 network + RTSP** (`CONFIG_P4_WIFI_SSID` /
`CONFIG_P4_WIFI_PASSWORD`, defaults in `sdkconfig.defaults`). An empty SSID
skips Wi-Fi; an empty password means an open network. Once connected, mDNS
advertises the RTSP service and the stream is available at:

```
rtsp://kevin.local:<CONFIG_P4_RTSP_PORT><CONFIG_P4_RTSP_PATH>
# defaults: rtsp://kevin.local:554/live
```

If mDNS fails to initialise, the firmware logs a warning and the rest of
networking still runs by IP address.

## S3 firmware (`kev-s3`)

```bash
cd kev-firmware/kev-s3
docker compose run --rm build     # compile
docker compose run --rm flash     # build + flash
docker compose run --rm monitor   # serial console (interactive)
```

The S3 serial port defaults to `/dev/ttyACM0` (native USB Serial/JTAG). For a
board with a USB-UART bridge, point `KEV_S3_PORT` at the right device:

```bash
KEV_S3_PORT=/dev/ttyUSB0 docker compose run --rm flash
KEV_S3_PORT=/dev/ttyUSB0 docker compose run --rm monitor
```

Kill a busy port on the host first:

```bash
fuser -k /dev/ttyACM0; sleep 2
```

The S3 console is native **USB Serial/JTAG** (`303a:1001`), which is why
`sdkconfig.defaults` sets `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`. A stale
`sdkconfig` overrides `sdkconfig.defaults`; delete it when switching console
settings. Boot logs and link status (`P4 link up` / `P4 link down`, target
timeout and stall messages) appear on this console.

S3 OTA over the UART1 link is future work; the UART0 FTDI header remains the
recovery path.

## UI emulator (`kev-p4/emulator`)

The emulator compiles the real UI sources and LVGL 9.6 against SDL2 on the
host, using the same 800×480 RGB888 double-buffer layout, compositor,
backlight simulation and sleep timeline as the board. It needs `cmake`, a C/C++
compiler, `pkg-config` and SDL2 development files (`libsdl2-dev` or `sdl2`).

```bash
cd kev-firmware/kev-p4/emulator
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
./build/kev-ui-emulator                 # windowed
./build/kev-ui-emulator --scale 2       # larger window
```

Headless scripted checks (tabs: 0 Apps, 1 Camera, 2 Sound, 3 Settings,
4 System):

```bash
./build/kev-ui-emulator --headless --seconds 2 --open 3 \
  --screenshot /tmp/settings.bmp
./build/kev-ui-emulator --headless --seconds 2 --open 2 \
  --screenshot /tmp/sound.bmp
./build/kev-ui-emulator --headless --seconds 2 --open 4 \
  --screenshot /tmp/system.bmp
```

See `kev-firmware/kev-p4/emulator/README.md` for mouse/keyboard controls,
timed actions and compositor constraints.

## Host protocol test (`components/s3_proto`)

The shared COBS/CRC codec has a host unit test that builds without ESP-IDF:

```bash
cd kev-firmware/components/s3_proto
gcc -std=c11 -Wall -Wextra -Werror -Iinclude s3_proto.c test/test_s3_proto.c \
  -o /tmp/test_s3_proto
/tmp/test_s3_proto
```

Expected output: `s3_proto tests passed`.

## Safe bring-up checklist

1. Flash S3 first, with the motors lifted/off the ground and the motor supply
   current-limited.
2. Confirm the S3 console reports the configured pins and UART1 link.
3. Power/flash P4, confirm the System tab reports the P4–S3 link online and
   the S3 console logs `P4 link up`.
4. Verify Wi-Fi/mDNS from another machine (`ping kevin.local`) and check the
   RTSP URL with a player or `ffprobe`.
5. Verify head and wheel directions and tune signs/calibration constants in
   `kev-s3/main/s3_config.h` before enabling normal operation.
