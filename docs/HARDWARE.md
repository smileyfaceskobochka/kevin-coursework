# Hardware and wiring

This page collects the pin tables and electrical notes from
[`DESIGN.md`](DESIGN.md) and the firmware configuration headers. The design
document remains the source of truth for board-level intent.

## P4 side (carrier schematic)

The P4 is a Waveshare ESP32-P4-WIFI6-DEV-KIT with an ESP32-C6 for Wi-Fi and a
Waveshare 4.3" 800×480 MIPI-DSI panel (RGB888, one DSI lane).

### S3 connector / control signals

| Connector | Signal | Header pin | P4 GPIO | Direction |
| --- | --- | --- | --- | --- |
| UART | TX | J2-1 | 52 | P4 → S3 RX |
| UART | RX | J2-2 | 51 | S3 TX → P4 |
| Control | `S3_EN` | J2-9 | 50 | P4 → S3 EN (open-drain) |
| Control | `S3_BOOT` | J2-10 | 49 | P4 → S3 BOOT/GPIO0 (open-drain) |
| Control | `IRQ` | J2-12 | 4 | S3 → P4 (low-power pin, can wake P4) |
| Control | `P4_EN` | J1-4 | board EN | S3 → P4 reset (open-drain) |

The firmware currently uses UART1 on GPIO52 (TX) and GPIO51 (RX). The
S3 enable/boot/reset and IRQ lines are reserved for the future power/wake
design; they are not driven by the current firmware.

### P4 board buses and display

- Panel I²C bus: GPIO7 = SDA, GPIO8 = SCL. Owned on the board by the LP core
  after startup.
  - `0x38` FT5x06 capacitive touch (GT911 fallback on other panels)
  - `0x45` ATtiny88 panel MCU: panel power and backlight PWM
  - `0x18` ES8311 audio codec (on the dev board, unrelated to the panel)
- MIPI-DSI: 1 lane, 700 Mbps/lane, RGB888, 800×480, 27.777 MHz pixel clock
  for the validated Waveshare timing.
- UART0 stays on the board's own USB-serial bridge.

## S3 side

### Link and control pins

| Signal | S3 GPIO | Status / notes |
| --- | --- | --- |
| UART1 TX (to P4 GPIO51 RX) | 17 | Fixed in `s3_config.h` (`PIN_UART_TX`) |
| UART1 RX (from P4 GPIO52 TX) | 18 | Fixed in `s3_config.h` (`PIN_UART_RX`) |
| IRQ out (to P4 GPIO4) | 16 | Suggested, not yet fixed on a board |
| Drive for P4 EN | 21 | Suggested, open-drain |
| S3 EN | board EN pin | Not a GPIO |
| S3 BOOT | S3 GPIO0 | BOOT button pin |
| UART0 | GPIO43/44 | Free for FTDI recovery header |

The S3's native USB is USB Serial/JTAG, used as the default console
(`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`).

### Motor and encoder pins

| Function | S3 GPIO | Notes |
| --- | --- | --- |
| Head motor M1 IN1 / IN2 | 4 / 5 | TC1508A A-channel inputs (LEDC PWM) |
| Head motor M2 IN1 / IN2 | 6 / 7 | TC1508A B-channel inputs (LEDC PWM) |
| M1 encoder A / B | 12 / 13 | Quadrature, hardware PCNT, pull-ups on |
| M2 encoder A / B | 14 / 15 | Quadrature, hardware PCNT, pull-ups on |
| Left wheel driver IN1 / IN2 | 8 / 9 | Wheel H-bridge inputs (LEDC PWM) |
| Right wheel driver IN1 / IN2 | 10 / 11 | Wheel H-bridge inputs (LEDC PWM) |

- Head motors drive a mechanical differential: axis A is the sum of the two
  motor motions and axis B is the difference. Sign/axis mapping for the
  physical mechanism is configured in `kev-s3/main/s3_config.h`
  (`M1_SIGN`, `M2_SIGN`, `E1_SIGN`, `E2_SIGN`, `HEAD_AXIS_A_IS_PAN`).
- Wheel motor direction signs are `WHEEL_L_SIGN` / `WHEEL_R_SIGN`.
- **Wheel encoders are not allocated yet.** Four additional S3 pins would be
  needed if fitted; the current firmware runs the wheels open-loop and
  reports `S3_WHEEL_FLAG_ENC_VALID` clear.
- GPIOs 4–7 and 12–15 avoid the S3 strapping pins, native USB (19/20) and
  UART0 console (43/44).

## Electrical notes

- **UART:** 921600 baud, 8N1, with 460800 as a fallback. Fit a 100 Ω series
  resistor on each TX line, a 10 kΩ pull-up on each RX line, and a GND pin in
  the connector.
- **IRQ:** 100 kΩ pull-down on the P4 side and a GND pin in the control
  connector.
- **S3_EN, S3_BOOT, P4 EN:** open-drain only, never push-pull. Both boards
  provide their own pull-ups. Add a 1 kΩ series resistor at the driving end.
- **Motor power:** power the motor driver supply from a supply rated for the
  motors, never from the devkit 3V3 rail. S3 GND, motor driver GND and motor
  supply GND must be common.
- **Encoders:** power the JGA encoder modules per their spec (3V3 only if
  the module accepts it; check before connecting a 5 V encoder output to a
  3.3 V GPIO).
- **Brownout:** a reset reported as `BROWNOUT` at S3 startup means the motor
  supply sagged under load. Fix the supply, not the firmware thresholds.
- **Presence radio (future):** presence sensing on S3 core 0 must work while
  P4 is asleep. If Wi-Fi CSI is used, the S3 joins the 2.4 GHz access point as
  its own station with separately provisioned credentials, independent of the
  P4/C6 network settings. Budget for continuous Wi-Fi RX current and bench
  test S3 antenna placement and coexistence with the P4's 2.4 GHz radio. CSI
  on one AP↔S3 link is room-scale motion detection, not a hard 5 m radius or
  stationary-person detection. P4 wake wiring remains reserved and is not
  driven by current firmware (S3 GPIO16 → P4 GPIO4 `IRQ`, open-drain P4 EN).

## Network identity

With `CONFIG_P4_WIFI_SSID` configured (or credentials entered on the Settings
tab), the P4 station joins the network and answers as:

- DHCP hostname: `kevin`
- mDNS name: `kevin.local`
- RTSP advertisement: `_rtsp._tcp` on `CONFIG_P4_RTSP_PORT` (default 554),
  TXT `path=CONFIG_P4_RTSP_PATH` (default `/live`)
- Default stream URL: `rtsp://kevin.local:554/live`
