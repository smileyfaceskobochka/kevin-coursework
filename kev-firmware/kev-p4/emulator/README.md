# kev-p4 UI emulator

SDL2 front end for checking the robot UI on a PC before flashing the
board. It compiles the **same** sources as the firmware:

| firmware source | emulator |
|---|---|
| `main/ui/app.c`, `ui_theme.c`, `screens/*.c` | compiled unchanged |
| `main/comp.c` | compiled with `COMP_HOST=1`: the compositing logic is identical, only the two PPA ops (`SRM` blit, alpha blend over the pristine) are swapped for software equivalents |
| `managed_components/lvgl__lvgl` (9.6.0) | same component, built for the host |
| `main/lvgl_app.c` flip loop | mirrored in `emulator/main.c` (DIRECT double buffer, pristine capture, compositor-owned frames) |
| touch / backlight / tasks / timers | stubs in `emulator/stubs/` + `host_port.c` |

## Constraint parity with the board

The point of this emulator is that the UI is exercised under the same
constraints as the Waveshare ESP32-P4-WIFI6 + 4.3" MIPI-DSI panel:

- **800x480**, RGB888 (`main/display_config.h`)
- **DIRECT render mode with two full framebuffers** (the DPI
  framebuffers are the LVGL buffers on the board)
- **LVGL color format RGB888**, 32-bit color depth, 64-byte draw-buffer
  alignment, 32-byte stride alignment, 10 ms refresh period
- the real **compositor** (pristine snapshot, generation counters,
  pass-2 painter's-algorithm repair, scene-switch full restore,
  per-object scene visibility)
- both animation owners: the halftone strobe timer and the eye tick,
  including sleep/tired timelines and the Zzz overlay
- touch as a single polled point (mouse), including gaze following
- backlight fades simulated at the panel task's pacing (the window
  darkens like the panel does); the LVGL loop can be suspended exactly
  like `lvgl_suspend()` on the board

What is *not* emulated: MIPI-DSI timing, PPA performance, PSRAM/cache
behaviour, the touch controller IC, and the camera. The emulator is for
layout, interaction, compositing regressions and sleep visuals - frame
timing on the board still needs the on-device logs.

## Build & run

Requires `cmake`, a C compiler, `pkg-config` and SDL2 development files
(`libsdl2-dev` / `sdl2`).

```sh
cd emulator
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
./build/kev-ui-emulator                 # 800x480 window
./build/kev-ui-emulator --scale 2       # bigger window, same UI
```

First configure also builds LVGL, so it takes a minute; later builds are
incremental.

## Controls

| input | action |
|---|---|
| mouse | touch (press = finger down; the eyes gaze at it) |
| `1`..`5` | open Apps / Camera / Sound / Settings / System |
| `h`, `0` | back to Home |
| `t` | toggle the tired expression |
| `s` | toggle the sleeping expression + Zzz |
| `F12` | save `emulator-shot.bmp` |
| `q`, `Esc` | quit |

## Scripted checks (headless)

```sh
# home
./build/kev-ui-emulator --headless --seconds 2 --screenshot home.bmp

# tab screen (0..4), checks: top bar layout, no home objects ghosting
./build/kev-ui-emulator --headless --seconds 2 --open 0 --screenshot apps.bmp

# sleep sequence visuals (closed eyes + Zzz, 40/255 backlight)
./build/kev-ui-emulator --headless --seconds 3 --sleep --dim 40 --screenshot sleep.bmp

# wake after 1.5 s: the Zzz box must match the tired frame (no residue)
./build/kev-ui-emulator --headless --seconds 4 --sleep --dim 40 --wake 1.5 --screenshot wake.bmp

# round-trip: apps -> home, home objects must repaint
./build/kev-ui-emulator --headless --seconds 3 --open 0 --home-at 1.5 --screenshot home2.bmp

# tab switch on a quiet screen (exercises the stale-buffer wipe)
./build/kev-ui-emulator --headless --seconds 3 --open 0 --open-at 1 1 --screenshot tab2.bmp
```

`--dim` sets the simulated backlight, `--wake` and `--home-at` trigger
timed actions, and `--screenshot` writes the final 24-bit BMP (BMP's
byte order is LVGL's RGB888 memory order, so no conversion is needed).

## Notes

- LVGL's `LV_COLOR_FORMAT_RGB888` is B,G,R in memory on little-endian;
  the SDL texture uses `SDL_PIXELFORMAT_BGR24` and BMP screenshots copy
  the framebuffer straight through.
- The sleep monitor runs on a real thread (`xTaskCreatePinnedToCore` is
  a detached pthread), so the 30 s/60 s timeline behaves like the board.
  Use `--seconds` to bound headless runs.
- `emulator/build/` is already ignored by the repo's `.gitignore`.
