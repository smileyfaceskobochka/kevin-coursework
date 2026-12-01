# kev-p4 — ESP32-P4 + DSI display (800×480)

Bring-up firmware for the **Waveshare ESP32-P4-WIFI6-DEV-KIT** (ESP32-P4 + ESP32-C6)
driving a **Waveshare 4.3inch DSI LCD** (generic Raspberry Pi-compatible 800×480
panel, connected through the 22-pin → 15-pin RPi5 FPC adapter) with capacitive
touch. Everything is done with plain ESP-IDF v6.1 — no Waveshare demo code.

## Hardware / signal chain

```
ESP32-P4 MIPI-DSI (1 lane, 700 Mbps, RGB888)
  → panel FPC
    → ICN6211 DSI→DPI bridge   (configured by the panel's own MCU at power-on)
      → 800×480 LCD glass
I2C bus (GPIO7=SDA, GPIO8=SCL):
  0x38  FT5x06 capacitive touch
  0x45  ATtiny88 panel MCU  — panel power (0x85), backlight PWM (0x86)
  0x18  ES8311 audio codec  (on the dev board, unrelated to the panel)
LDO3 @ 2.5 V powers the DSI PHY; the panel power rail is switched by the ATtiny88.
```

**Panel identity matters**: this panel does **not** contain a TC358762 as the
Pi driver assumed. Per raspberrypi/linux#6414 (6by9), it uses an **ICN6211**
bridge that is fully configured by the panel's ATtiny88 MCU at power-up.
The Pi overlay (`vc4-kms-dsi-waveshare-800x480`, PR #6417) sends **no DSI init
sequence** — it just streams video. Same here.

## What the firmware does

1. Powers the MIPI-DSI PHY from LDO3 (2.5 V)
2. Cuts panel power via the ATtiny88 (clears anything the panel was showing
   from a previous session), opens a **1-lane** DSI bus at **700 Mbps/lane**
   (byte clock 87.5 MHz)
3. Allocates the DPI frame buffers and fills them with the test pattern
   *before* the stream starts — the panel never sees a garbage frame
4. Starts streaming at the RPi reference geometry/timing:
   `800×480, hsync=2 hbp=59 hfp=45, vsync=2 vbp=7 vfp=22, pixel clock 27.777 MHz`
   (RGB888, 2 frame buffers in PSRAM)
5. Powers the panel up (its MCU configures the ICN6211, which locks onto the
   already-running, already-valid stream) and turns on the backlight
   (ATtiny88 `PWM=255`)
6. Reads the FT5x06 touch (GT911 fallback) with the non-deprecated
   `esp_lcd_touch_get_data()` API and prints coordinates (throttled)
7. Runs the M1 benchmarks (`main/bench.c`): PPA fill/SRM/blend throughput,
   tiny-op overhead, CPU PSRAM bandwidth — once with the bus idle, once with
   DSI scanout running, to quantify contention

Boot → lit screen with touch takes well under a second.

## M1 measurements (v6.1, this board, RGB888, 800×480)

Numbers from `bench.c` (idle bus / with scanout):

| What | Idle | +Scanout |
|---|---|---|
| CPU memset PSRAM (write) | 90.7 MB/s | 75.1 MB/s |
| CPU memcpy PSRAM→PSRAM (bus) | 121.6 MB/s | 101.6 MB/s |
| PPA fill, full screen (1.15 MB write) | 1.99 ms | 2.36 ms |
| PPA fill, queued peak | 594 MB/s | 499 MB/s |
| PPA tiny op (16×16 fill) | 0.05 ms/op | 0.05 ms/op |
| PPA SRM copy PSRAM→PSRAM, full screen | 8.88 ms | 10.6 ms |
| PPA SRM ARGB tile SRAM→RGB888 (256²) | 0.72 ms | 0.78 ms |
| PPA blend ARGB8888 over RGB888, full screen | 10.3 ms | 12.4 ms |
| PPA blend A8 glyph path (128²) | 0.41 ms | 0.48 ms |

Board facts confirmed: PSRAM 32 MB (25.5 MB free after boot), L1 cache line
64 B, ~305 KB internal SRAM free (after a 256 KB tile allocation).

Architecture decisions these numbers force:

- **One full-screen alpha blend ≈ 10–12 ms** of the 16.7 ms frame budget:
  at most one full-screen blended layer per frame; page transitions must
  budget for a 2-frame (30 ms) or partial-damage approach.
- **Full-screen SRM restore ≈ 9–11 ms**: damage tracking is not optional;
  restore rects must stay small (the current bounce demo does).
- **Tiny-op overhead ≈ 50 µs**: many small blits waste the PPA — fuse rects.
- Scanout costs ~10–17 % on every path: budget layers accordingly.
- Internal SRAM is too small for full-screen staging: texture cache lives in
  PSRAM; SRAM tiles are for hot paths (SRM from SRAM is ~2.5× faster per
  written byte than from PSRAM).

## Build & flash

ESP-IDF v6.1 via Docker. The easiest way is docker-compose (services defined
in `docker-compose.yml`):

```bash
docker compose run --rm build     # compile
docker compose run --rm flash     # build + flash over /dev/ttyACM0
docker compose run --rm monitor   # idf.py monitor (interactive)

# if the flash port is busy, kill the holder on the host first:
fuser -k /dev/ttyACM0; sleep 2
```

Equivalent plain docker commands:

```bash
# build (no device needed)
docker run --rm -v "$PWD":/project -w /project espressif/idf:v6.1 idf.py build

# flash (kill whatever holds the port first — it is flaky)
fuser -k /dev/ttyACM0; sleep 2
docker run --rm --device /dev/ttyACM0 -v "$PWD":/project -w /project \
  espressif/idf:v6.1 idf.py -p /dev/ttyACM0 flash
```

### UI emulator (no board needed)

`emulator/` builds the same UI sources against LVGL 9.6 and SDL2 on the
PC, with the board's 800x480 RGB888 / DIRECT double-buffer setup, the real
compositor (PPA ops replaced by software), touch-as-mouse, simulated
backlight and the sleep timeline. Use it to check layout, navigation,
compositing regressions and sleep visuals before flashing:

```bash
cd emulator
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
./build/kev-ui-emulator            # window (--scale 2 for a bigger one)
./build/kev-ui-emulator --headless --seconds 2 --open 0 --screenshot apps.bmp
```

See `emulator/README.md` for controls, scripted checks and the exact
constraint mapping.

Chip revision **v3.2**: the DSI PHY PLL reference **must** be
`MIPI_DSI_PHY_PLLREF_CLK_SRC_XTAL` (the legacy `DEFAULT` macro aborts on this
silicon). Already set in `main/main.c`.

## Knobs (`main/main.c`)

| Define | Default | Meaning |
| --- | --- | --- |
| `DISPLAY_DPI_CLK_MHZ` | 27.777 | pixel clock (RPi reference for this panel) |
| `DISPLAY_DSI_LANE_MBPS` | 700 | byte clock = rate/8; must be ≥ dpi_clk·24bpp/lanes |
| `DISPLAY_HFP/HSYNC/HBP` | 59/2/45 | validated Waveshare timing (kernel porch order) |
| `DISPLAY_VFP/VSYNC/VBP` | 22/2/7 | validated Waveshare timing |
| `DISPLAY_NUM_FB` | 2 | DPI frame buffers (allocated in PSRAM) |

Touch orientation (`swap_xy`, `mirror_x`, `mirror_y`) is configured in
`touch_init()` in `main/main.c`.

## Known issue: saturation split in the top rows

**Symptom**: a stable, content-independent saturation change in the top
~96 pixel rows (it sits at fb row ≈96; adding 64 blanking lines before active
video moved it to ≈80, i.e. *not* with the frame).

**What it is not** (all ruled out experimentally):

- Not LCD image sticking — survives a full 2-minute panel power-down
- Not an underrun (no ISR logs), not touch polling, not DMA/LLI sizing
- Not our timing — reproduces with the *exact* RPi reference mode
  (27.777 MHz / validated porches) at multiple lane rates

**What it is**: the ICN6211's own regenerated output timing/FIFO. The chip is
programmed by the panel MCU with its own PLL and DPI timing; the boundary the
split sits at follows the bridge's internal configuration, only loosely
coupled to our input porch changes.

**Why we can't reprogram it from this firmware (yet)**:

- DSI register access is write-only: the bridge never answers a
  Bus Turn-Around (generic read request DT 0x24 hangs forever — the HAL read
  path busy-waits without a timeout, beware)
- I2C scan on the panel bus finds only 0x38 (touch) and 0x45 (ATtiny88) —
  the ICN6211 is not exposed to the host (0x18 is the board's ES8311 codec)
- The ATtiny88 has unused-looking indirect-write registers (0x8C–0x91:
  `WR_ADDRL/H`, `READH/L`, `WRITEH/L`) that may proxy I2C to the ICN, but
  their read semantics on this firmware (rev 0xC3) are unreliable

**Concrete fix paths, in order of promise**:

1. **Trace the ATtiny88's power-up I2C traffic** to the ICN6211 (logic
   analyzer on the panel's internal SDA/SCL, or replay its sequence over the
   indirect-write regs 0x8C–0x91). Then match the ICN's programmed
   PLL/timing using the register map of Linux's `chipone-icn6211.c`
   (BIST regs 0x2a–0x30 and DSI error vector 0x80/0x81 are good smoke tests
   once a write path works).
2. **Sweep the byte-clock-to-pixel-clock ratio.** The ICN's FIFO behavior
   depends on it; we tested 3.0 (640/26.667) and ~3.15 (700/27.777). The
   bridge's known-good configuration from a real Pi (lane rate + DPI clock
   that Waveshare validated) would pinpoint the ratio that avoids the band.
3. **Ask Waveshare** for the ATtiny88 firmware source / ICN register init
   for the 4.3inch DSI LCD — it is their product, and issue #6414 shows they
   actively fixed related artifacts for the Pi.

## Troubleshooting

- **Boot hangs after an "ICN register read" attempt** → never enable DSI reads
  on this panel; the bridge does not answer and the HAL busy-waits forever.
- **Screen stays black, log OK** → backlight: check ATtiny88 PWM write
  (reg 0x86) and `PORTA` orientation bits.
- **Garbage / misaligned image** → adjust porches; the RPi reference timing
  above is the validated starting point.
- **`no memory for frame buffer`** → PSRAM must be enabled in
  `sdkconfig.defaults` (the DPI driver allocates its frame buffers there).
- **Touch not found** → check probe results in the log; GT911 (0x5D/0x14)
  is the fallback for other panels.
- **`/dev/ttyACM0` refuses flash** → `fuser -k /dev/ttyACM0; sleep 2` first.
