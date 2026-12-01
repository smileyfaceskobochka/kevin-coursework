# P4 App Loader & VM — Design Draft v0.2

Status: proposal, not implemented. Targets the Waveshare ESP32-P4-WIFI6
(ESP32-P4NRW32, 32 MB PSRAM, 768 KB HP SRAM, 32 MB NOR flash) and the
existing 800x480 LVGL/PPA UI.

Changes from v0.1: the **app store moved from SD to USB**. The TF slot sits
underneath the board and is awkward to reach; the 4-pin USB OTG HS header is
accessible. SD is repurposed as bulk storage for the whole project.

## 1. Goal

Let the robot run **UI apps installed on a removable USB stick**, hot-pluggable
from a PC, without reflashing and **without copying an app image into
PSRAM**. Apps are untrusted input: they must not be able to crash the
supervisor, touch memory outside their own, or reach hardware they did
not declare.

Non-goals for v1: background apps, multiple foreground apps, native code
from removable media (never), camera/audio inside apps, app-to-app IPC, JIT.

## 2. Hardware baseline

### 2.1 Removable media

- **USB OTG 2.0 High-Speed** on a dedicated 4-pin header (`P1`, MX1.25
  1.25 mm pitch; MX1.25-to-USB cable included). Internal HS PHY,
  480 Mbit/s bus. This is the *app store*: reachable, hot-pluggable, no
  disassembly. Pinout confirmed from the schematic, pin 1 to pin 4:

  | pin | net | signal |
  |---|---|---|
  | 1 | `VCC_5V` | +5 V, hard-wired to the board 5 V rail |
  | 2 | `USBD_N` | USB D− |
  | 3 | `USBD_P` | USB D+ |
  | 4 | `GND` | ground |

  Notes from the same schematic: there is **no VBUS switch** (5 V is
  present whenever the board is powered, even with the host stack off),
  **no `ID`/CC pin** (host mode must be forced in software), and **no ESD
  array on these data lines** (the `ESD5451N` parts are on the debug USB).
  Add a `USBLC6-2SC6` when soldering the connector if the port will be
  touched. Never use this port in device mode: pin 1 would back-feed the
  board's 5 V rail.
- **USB Type-C** is power / program / debug only (the port `ttyACM0`
  enumerates on). It is *not* available for host storage, and it is a
  different peripheral from the OTG controller, so flashing keeps working
  while a stick is mounted.
- **TF slot**: 4-wire SDIO 3.0 on SDMMC **slot 1** (GPIO-matrix)
  `CLK=43 CMD=44 D0=39 D1=40 D2=41 D3=42`, internal pull-ups. 20 MHz
  default, 40 MHz high-speed. Physically underneath the board, so treated
  as fixed bulk storage rather than a user-accessible port.
- SDMMC **slot 0** (dedicated UHS-I pins, needs the internal LDO) is what
  the ESP32-C6 uses for its SDIO link. Slot 1 and slot 0 are independent,
  so the C6 link does not contend for the TF pins. DMA/PSRAM bandwidth is
  still shared and must be measured.
- Both mounts are FAT (FAT32 for the stick). exFAT is out of scope unless
  a large-file need appears.

### 2.2 Access model

| device | mount | role | writable | reachable |
|---|---|---|---|---|
| USB stick | `/usb` | app code, assets, manifests | no (host only) | front panel |
| microSD | `/sdcard` | app data, logs, caches, exports | yes | underneath |

- The stick is the **source**; the card is the **sink**. App data never
  lives on the stick, so yanking it cannot corrupt state.
- A robot is a hostile place for a USB connector: expect the stick to
  disappear mid-run. Every read must tolerate `ENODEV`.
- No execute-in-place from either device. No per-app MMU. The P4 MMU only
  maps flash/PSRAM; it cannot back an address range with USB/SD sectors.

### 2.3 Header soldering and bring-up

The `P1` footprint is unpopulated on this unit. Order of work, so a
mistake costs a re-solder rather than a board:

1. **Solder unpowered.** MX1.25 4-pin (1.25 mm) or a USB-A female
   breakout; pin 1 is the +5 V end. If the footprint has no `1` marking,
   the square pad is pin 1. Add a `USBLC6-2SC6` across D+/D−/GND if there
   is room.
2. **Inspect.** No bridge between pin 1 and pin 4. That is the one
   mistake that damages the board.
3. **Continuity, still unpowered.** Pin 4 to board GND: short. Pin 1 to
   Type-C VBUS: short. Pin 1 to pin 4: open.
4. **Power.** Type-C connected, no stick: 5.0 V ±5 % between pin 1 and
   pin 4. Pins 2 and 3 sit near 0 V and are not shorted to each other.
5. **Enumerate only.** Start `usb_host`, force port power, poll for a
   device, log VID/PID and negotiated speed. Do not mount a file system
   in this step.
6. **Mount read-only.** List the root, read one 4 KB file, log the time.
7. **Hot-plug loop.** Ten unplug/replug cycles with no panic, no leaked
   device handle, no stale mount.
8. **Brown-out.** Full backlight plus a stick write; scope pin 1. If the
   5 V rail droops more than ~300 mV, add bulk capacitance at the header.

Symptom to cause, for the first bring-up:

| symptom | likely cause |
|---|---|
| no 5 V on pin 1 | header not connected to `VCC_5V`; check the pin-1 end |
| nothing enumerates, D+ stays low | D+/D− swapped (harmless, re-solder) |
| enumerates then disappears | 5 V droop under load, or a bad cable |
| enumerates at full speed only | D+/D− swapped or one line open |
| BOT timeouts after enumeration | cable/contact resistance, not firmware |

## 3. Storage topology

### 3.1 Why the split matters

Putting app code on USB and app data on SD turns two hard problems into
easy ones:

1. **Eviction safety.** The stick is read-only to the firmware. No
   fsync-on-yank, no journal, no lost-write recovery. Worst case the app
   dies; its saved state is intact on the card.
2. **Device lifetime.** Cheap sticks have poor small-write endurance and
   no wear levelling worth the name. Logs and app data would destroy
   them. The SD card is a better home for churn, and it is already paid
   for.

### 3.2 Catalog precedence

- Scan `/usb/apps/*/` first; that is the authoritative list.
- Optionally also scan `/sdcard/apps/*/` as a fallback mirror for a robot
  that ships without a stick. Duplicate `app_id` resolves to USB and the
  SD copy is marked `shadowed` in the catalog.
- Mount changes are events, not boot-time polling: `usb_mount`,
  `usb_unmount`, `sd_mount`, `sd_unmount`. The Apps screen refreshes from
  the event, never blocks the UI thread on enumeration.
- No stick and no card: the Apps tab shows "insert USB stick" and the
  built-in screens keep working. Never auto-format, never panic.

### 3.3 What goes where

```
/usb/apps/notes/
    app.kvm              code, read-only
    manifest.json        optional long names/icons (or header only)
    assets/              images, sounds, fonts
/sdcard/kev/apps/notes/
    data/                app-writable files (quota enforced by host)
    cache/               decoded images, regenerable
/sdcard/kev/logs/        ring of text logs, size-capped
/sdcard/kev/crash/       last N traps with app id + pc
/sdcard/kev/exports/     screenshots, app packages copied off the stick
```

Short 8.3 paths where FAT requires it; long display names live in the
header/manifest as UTF-8.

## 4. What "run from removable media" can actually mean

Per-instruction USB reads are not viable: a 4 KB random read costs
hundreds of microseconds to milliseconds, so direct bytecode fetch would
land in the low thousands of instructions per second. USB wins bandwidth,
not small-read latency — a cheap stick can be *worse* than SD at 4 KB.

The workable model is **demand paging**:

- App code is stored in 4 KB pages in one contiguous file on the stick.
- A small **code page cache** in SRAM holds the pages currently being
  executed. Only pages, never the whole app image, are ever copied.
- The interpreter keeps a *current page window* and only consults the
  cache when execution crosses a page boundary. Branches inside a page
  cost nothing.
- Installed apps consume **zero RAM** until launched. Many apps can live
  on the stick; the RAM cost is constant (one cache, one running app).

Practical sweet spot: keep app code at or below the cache size (for
example <= 64–128 KB). After first execution the working set is resident
and the app runs with no further reads, but the cache remains shared and
evictable. This satisfies the intent (no app image copied, constant RAM)
without pretending removable media is RAM.

Transport stays behind a three-function interface so SD, USB, and the PC
emulator are interchangeable:

```c
typedef struct {
    int  (*open)(const char *path);
    int  (*read)(int fd, uint32_t off, void *dst, uint32_t len);
    void (*close)(int fd);
} app_source_t;
```

Runtime memory for the app (stack, heap, linear memory) is separate and
unavoidable. Default it to a capped SRAM allocation; a PSRAM opt-in can
raise the cap for data-heavy apps.

## 5. Runtime choice

| | WAMR / wasm3 on device | Custom KVM + offline WASM→KVM |
|---|---|---|
| Time to first app | days | weeks |
| Toolchain | mature (Rust/C/Zig → wasm) | reuse the same wasm toolchain, add a translator |
| App image in RAM | yes: module is parsed/compiled into RAM (often 2–4× code size) | no: 4 KB code pages in a shared cache |
| Paging from removable media | not supported; module must be resident | designed for it |
| Validation / safety | mature runtime | own interpreter; must be fuzzed |
| Speed | good | good; fixed-width ops, resolved branches |
| RAM floor | runtime + module | cache + interpreter state |

**Recommendation: custom KVM bytecode, produced offline from a WASM
subset** (`wasm2kvm`). Apps are still written in Rust / C / Zig /
AssemblyScript and compiled to `wasm32`, so the developer experience is
normal WASM; the device never parses or validates WASM. The offline step
does validation, optimization, control-flow resolution, page layout and
package generation.

Use WAMR on-device only if shipping an app in days matters more than the
no-copy constraint; in that case a 100 KB module costs a few hundred KB
of PSRAM and cannot be paged.

Why not Lua/MicroPython: both copy/compile bytecode into heap structures
and rely on a GC; neither gives page-granular execution from the stick.

Why not native `.elf` from removable media: it is not executable, there
is no MMU isolation between apps, and a bad pointer would take down the UI.

## 6. Package format

One read-only file per app plus optional asset and data directories:

```
/usb/apps/notes/
    app.kvm          header + code pages (contiguous, 4 KB aligned)
    assets/          images, sounds (normal files, optional)
```

`app.kvm`:

```
0x0000  header, 4 KB (page 0 of the file, not executable)
          magic "KEVAPP01"
          abi_version, flags
          app_id[16], display_name[64] (UTF-8)
          app_version, sdk_min
          code_off (=4096), code_len, page_size (=4096), page_count
          entry_pc, hot_pages[], hot_page_count
          memory_kb, stack_kb
          capabilities (bitmask)
          asset_count
          code_sha256[32]        (full-image integrity, optional check)
          page_crc32[page_count] (cheap per-page corruption check)
0x1000  code page 0
0x2000  code page 1
...
```

Design rules:

- Every instruction lies entirely inside one page. The translator pads at
  page ends; the interpreter therefore never needs a two-page fetch.
- Branches are resolved to absolute code offsets; indirect calls go
  through a validated function table.
- Code pages are read with a single 4 KB read at
  `code_off + page*4096`; no FAT metadata traversal per instruction.
- The header is fully validated against the file size before any page is
  fetched: `code_off + page_count*4096 == file_size`.
- Assets are separate files and are never paged as code. Large assets are
  streamed in chunks, not mapped.
- Install on the PC: write a directory to the stick. No in-place update on
  the robot; the stick is the build artifact carrier.
- Optional offline "pack" image (one preallocated file) if FAT
  fragmentation of `app.kvm` proves painful on real sticks.

## 7. KVM

### 7.1 Machine

- 32-bit code space (page-cache backed), separate linear memory
  (heap + stack), fixed 16-bit base instruction word with 32-bit
  extension words for immediates/far branches.
- 16 general registers, separate PC/SP/FP; args in r0–r7, result r0.
- Ops: integer arithmetic/logic/shift/compare, branches, load/store
  (8/16/32), direct and indirect calls, syscall, trap.
- 32-bit integer and fixed-point first; float can be soft-float or
  omitted for v1.
- Linear memory: bounds-checked on every load/store; stack grows down
  from the top, heap grows up, host enforces a hard cap.
- Fuel: an instruction budget per callback (for example 500k
  instructions). Exceeding it traps to the host, which kills the app with
  a visible "app stopped" message. No preemption inside the interpreter;
  the UI runs on the other core and stays responsive.

### 7.2 Code page cache

- 4 KB pages. Start with 64 KB (16 pages) in internal SRAM: one page is
  the execution window, the rest LRU; `hot_pages[]` from the header is
  pinned.
- On page enter: cache lookup, else read 4 KB through the storage I/O
  task, verify the page CRC, then switch the window pointer. Read ahead
  the next 1–3 pages on sequential transitions.
- Cache key is `(app_id, page)`. On app exit the app's entries are
  dropped.
- Stats: hits, misses, bytes read, worst fault latency, source (usb/sd).
  Exposed over the log, `/sdcard/kev/logs/`, and to the PC emulator.

### 7.3 Task model

```
core 0:  storage_io task (priority high, page reads first, assets second)
core 0:  kvm task (interpreter, app events)
core 1:  existing LVGL/compositor task (never does blocking I/O)
```

Shared state: an input event ring, a UI command ring, and a small control
mailbox. Page-fault reads block only the VM task; the UI keeps its 60 fps
compositor animation.

USB host runs its own IDF task; the storage task only issues file reads
through VFS. Do not call VFS from the LVGL task, ever.

## 8. App ABI

### 8.1 UI

Retained widget tree owned by the host, handles owned by the app:

- At launch the host creates a root container for the content area
  `(0, 50, 800, 480)` - the shared tab bar stays on top and is not
  app-owned.
- The app calls `ui_create(type, parent, props)`, `ui_set(handle, prop,
  value)`, `ui_on(handle, event, handler)`, `ui_destroy(handle)`.
- Calls append compact commands to a ring; the LVGL task applies them at
  a safe point. No LVGL call is ever made from the VM task.
- Widget set for v1: container, label, button, image, slider, switch,
  list/row, progress. Styles are **semantic roles** (`bg`, `text`,
  `accent`, `card`, `muted`, `danger`), mapped by the host to
  `UI_COL_*`; apps cannot set arbitrary hex colors.
- Events delivered to the app as `app_event(handle, event, a, b)`.
  Touch-move events are coalesced; if the VM is behind, old moves are
  dropped rather than queued without bound.
- Optional `app_frame(dt_ms)` at 30 Hz for animations; the app opts in.
  Static apps get no tick and cost no VM time.
- The top bar, home button, navigation and sleep policy stay native.

### 8.2 Host services and capabilities

Syscalls are capability-checked against the header:

| capability | services |
|---|---|
| `ui` | widget create/set/destroy, command ring |
| `input` | pointer/key events |
| `storage` | read/write/list/delete under `/sdcard/kev/apps/<id>/data` only |
| `assets` | open/read image/audio assets from the package |
| `time` | monotonic ms, timers, RNG |
| `audio` | play/stop PCM/OGG via the host mixer |
| `net` | HTTP/socket through the C6, later |
| `camera` | frame grab, later |
| `notify` | toasts/badges |

`SYS_EXIT(code)`, `SYS_LOG(ptr,len)`, `SYS_YIELD`, and a small
`SYS_INFO` (screen size, theme roles, locale) are always available.
Unknown syscalls trap; undeclared capabilities return `EPERM`.

### 8.3 Lifecycle

```
mount events -> scan /usb/apps/*/app.kvm -> parse 4 KB headers -> catalog
launch  -> open package, verify header, allocate VM, pin hot pages,
           run app_init(), mount UI commands
events  -> app_event(...) under budget
exit    -> app_deinit(), destroy widgets, close file, drop cache pages
```

The existing sleep rule stays: 30 s idle on a non-home screen returns to
Home. Leaving an app stops the VM and drops its widgets; relaunch is
fresh (state belongs in `data/`).

## 9. Launcher

The native Apps tab lists installed packages with name and icon, plus a
source badge (`usb` / `sd`). Icons are decoded on demand (64x64) and
cached under `/sdcard/kev/apps/<id>/cache/`; a missing or broken package
is skipped with a visible error, never executed.

- Stick absent: "insert USB stick", built-in screens still work.
- Carton corrupt: package row shows a warning; other apps unaffected.
- Unplug while running: app aborts, "storage removed", returns Home, data
  on SD untouched.
- Unplug while idle: catalog drops USB entries, screen refreshes, no
  crash and no modal loop.

## 10. Security and robustness

- **The VM, not the AOT step, is the security boundary.** Even a
  hand-crafted or corrupted `.kvm` must only be able to kill itself:
  validate opcode, branch target, memory bounds, stack bounds and syscall
  capability at runtime.
- Header and code sizes are checked against the file size; all offsets
  are bounds-checked. Per-page CRC catches accidental corruption.
- A USB stick is a file system written by an untrusted PC. Treat FAT
  metadata as hostile: no path traversal out of `apps/<id>/`, reject
  `..`, reject absolute paths, cap directory entries, cap name length,
  and never trust `asset_count` without bounds-checking against the
  directory listing.
- Optional Ed25519 signature over the header+code, with a pinned key, for
  "trusted app" status. Unsigned apps still run under the sandbox (dev
  mode), or can be rejected in a locked build. Signature is for trust and
  integrity, not for memory safety.
- Watchdog: per-event fuel limit plus a wall-clock cap on `app_init` and
  event handlers. Repeated faults disable the app for the session.
- Storage errors (`ENODEV`, `EIO`, CRC mismatch): abort the app, show
  "storage error", return Home, log to `/sdcard/kev/crash/`. Never panic,
  never spin on retry.
- The SD card is writable state; a corrupt card directory must not brick
  boot. Missing `/sdcard/kev/` is recreated; failure to create it only
  disables app data, not the UI.
- Fuzz targets: interpreter decode, branch targets, pager, package
  parser, UI command decoder, and a FAT image generator for the
  directory walker. Run in CI on the PC, and reuse the UI emulator for
  end-to-end runs.
- Do not auto-format on mount failure: it would erase the store.

## 11. Budgets and acceptance targets

| item | target |
|---|---|
| SRAM for VM + pager + rings | <= 96 KB (64 KB cache + 16 KB stack + rings) |
| code cache | 64 KB default, configurable 32/96/128 KB |
| app heap/linear memory | 128 KB default, 1 MB max, SRAM or PSRAM |
| app code | <= 512 KB; hot working set <= cache |
| USB host stack + MSC buffers | <= 32 KB internal RAM, measured |
| launch, 128 KB app, warm FAT | p95 < 250 ms |
| page fault, USB stick | p95 < 2 ms; no more than ~2 per frame during normal UI |
| page fault, SD card | p95 < 1.5 ms |
| app tick | <= 2 ms per 16 ms on core 0 |
| UI impact | no frame drops > 1% during navigation; compositor untouched |

Measure with an instrumented page cache and at least three physical
sticks, including one cheap slow stick. Small-read latency is the number
that decides cache size, not sequential throughput. If a stick's 4 KB
read is worse than 2 ms, prefer keeping apps under the cache size rather
than enlarging the cache.

## 12. Toolchain

- `kev-sdk` (Rust crate + C header): UI builder, events, storage, assets,
  logging; exports `app_init`, `app_event`, `app_frame`, `app_deinit`.
- Apps: `cargo build --target wasm32-unknown-unknown` /
  `clang --target=wasm32` / AssemblyScript.
- `kev-pkg`: validate (wasmparser), restrict to the supported subset (no
  SIMD/threads/GC/exceptions/WASI), `wasm-opt -Oz`, translate to KVM,
  resolve branches, lay out pages (no instruction crosses a page), pad,
  hash, optionally sign, emit `app.kvm`.
- `kev-pkg run --emulator` launches the same `.kvm` in the PC UI
  emulator with `--usb DIR` and `--sdcard DIR` mapped to host
  directories and simulated read latency, so app logic and layout are
  testable before touching a stick.
- The translator is the only place that needs deep WASM knowledge; the
  device stays small.

## 13. Firmware integration

New modules, keeping the current structure:

```
main/storage/storage.c      mount events, mount table, status for the UI
main/storage/sd.c           SDMMC slot 1 mount, 40 MHz with 20 MHz fallback
main/storage/usb_msc.c      USB host task, MSC hot-plug, FAT mount at /usb
main/storage/io_task.c      request queue: page reads first, assets second
main/apps/app_source.c      app_source_t backends (usb, sd, host)
main/apps/apps.c            catalog, launch/stop, lifecycle
main/apps/app_ui.c          UI command ring -> LVGL widgets
main/apps/app_store.c       /sdcard/kev/apps/<id>/data, quotas
main/vm/kvm.c               interpreter, memory, traps
main/vm/kvm_cache.c         4 KB page cache + CRC + prefetch
main/vm/kvm_syscall.c       capability table and dispatch
main/ui/screens/apps.c      replaces the Apps stub with the catalog
```

- Components: `fatfs`, `sdmmc`, `usb_host`, `usb_host_msc`.
- `CONFIG_FATFS_VOLUME_COUNT` must be >= 2 for `/usb` + `/sdcard`.
- USB host requires DMA-capable buffers in internal RAM; allocate them
  explicitly (`MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA`), not via PSRAM.
- VBUS is hard-wired to `VCC_5V` with no switch: force host mode
  (`usb_host_install` then port power always on), and budget the stick's
  500 mA worst case against the Type-C supply plus backlight. The board
  is powered from Type-C, so a stick cannot be used without that supply.
- Bring-up order: mount SD first (always present), then start USB host
  and react to connect/disconnect events. Boot must not block on USB
  enumeration.
- Sleep: add `ui_apps_leave()` next to `ui_go_home()` in the idle path.
- Emulator: build `kvm.c` + host shims, add `--usb DIR`, `--sdcard DIR`,
  `--app ID`, and `--read-latency-us` to expose paging jank on the PC.

## 14. Phases

0. **Storage + catalog (no VM):** SD mount, USB host MSC mount, mount
   events, header scan, Apps tab lists packages from `/usb` with `/sdcard`
   fallback, launch placeholder screens. Validates VBUS, enumeration,
   FAT, hot-plug/unplug and the UI shell. Small, and every later phase
   depends on it.
1. **KVM core:** interpreter, memory, syscalls, page cache, CRC; a tiny
   hand-written `.kvm` test app; host-side unit tests + fuzz.
2. **Translator + SDK:** WASM subset → KVM, Rust/C sample, packaging;
   emulator support.
3. **UI/storage ABI:** widget tree, events, data dir on SD, launcher,
   error UI, unplug handling.
4. **Hardening:** budgets, watchdog, signature option, cache stats,
   stick/card latency matrix, Wi-Fi contention test.
5. **Optional:** assets/fonts pipeline, audio, camera, app updates over
   network, USB device mode to expose SD to a PC (conflicts with host
   mode, so mutually exclusive build/runtime option).

## 15. Measures to take before committing to numbers

- 4 KB random read latency on the actual sticks, cold and warm, FAT32,
  fragmented and freshly written.
- USB enumeration time and whether the stick survives a robot power
  cycle while inserted.
- 5 V rail droop on the header with a stick attached while the panel
  backlight is at full brightness (scope the header pin 1 and ground).
- Whether `/usb` + `/sdcard` + C6 SDIO + RGB panel DMA coexist without
  frame drops: run the compositor at 60 fps while faulting pages.
- `CONFIG_FATFS_VOLUME_COUNT` interaction with the C6 SDIO VFS usage.

## 16. Open decisions

1. Runtime path: custom KVM (recommended) vs WAMR on-device first.
2. UI ABI: retained widget tree (recommended) vs immediate-mode command
   buffer vs declarative layout file + handlers.
3. App authoring: WASM subset from Rust/C (recommended) vs a bespoke
   language.
4. Trust: sandbox-only for a personal robot (recommended) vs signed
   packages required.
5. Cache size and placement: 64 KB SRAM default; consider a two-tier
   SRAM+PSRAM cache only if measurements demand it.
6. SD fallback: whether `/sdcard/apps` should mirror the stick at all, or
   stay data-only (simpler, recommended).

## 17. Decision log

- **2026-11-18** — App store = USB stick at `/usb`; SD at `/sdcard` is
  bulk storage (data, logs, caches, exports). Rationale: the TF slot is
  underneath the board, the OTG header is accessible, and code/data
  separation makes surprise removal safe.
- **2026-11-18** — Transport behind `app_source_t`; SD, USB and host
  emulator are interchangeable and the pager never names a device.
- **2026-11-18** — No app image in PSRAM; paging only, cache-bounded.
- **2026-11-18** — 4-pin USB header pinout confirmed from the board
  schematic: `1=VCC_5V, 2=USBD_N, 3=USBD_P, 4=GND`; no VBUS switch, no
  ID pin, no ESD on the data pair. Header is unpopulated on this unit and
  must be soldered (optionally with a USBLC6-2SC6).
