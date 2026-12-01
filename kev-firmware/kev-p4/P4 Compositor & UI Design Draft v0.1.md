# P4 Compositor & UI: Design Draft v0.1

Target: ESP32-P4 (Waveshare ESP32-P4-WIFI6) driving an 800×480 DSI panel at 24-bit color, with a smooth, modern, full UI (menus, settings, lists, animations) plus camera and face layers, using the chip's 2D hardware as the main renderer.

Status legend: **\[known\]** from the hardware and what we measured or were told, **\[verify\]** must be confirmed against the IDF version and on hardware before relying on it.

## 1. Goals and non-goals

**Goals**

- Full 800×480, RGB888 on the wire, no color or resolution compromises.
- 60 fps UI interaction: scrolling, page transitions, fades, press feedback.
- Hardware does the per-frame pixel work (PPA, DMA2D, JPEG, ISP); the CPU mostly runs logic and rarely rasterizes.
- Modern look: anti-aliased rounded shapes, soft shadows, gradients, crisp text.
- Apps loadable from SD without reflashing (scripting or declarative UI).
- Camera preview and a face layer can coexist with the UI.

**Non-goals (v1)**

- General vector graphics engine, live blur of changing content, 3D.
- Multiple displays.

## 2. Hardware facts and constraints

- Panel: ESP32-P4 MIPI-DSI, 1 lane at 700 Mbps, RGB888 → ICN6211 DSI→DPI bridge → 800×480 glass. The bridge is configured by the panel's own MCU (ATtiny88 at I2C 0x45: 0x85 power, 0x86 backlight). Touch is FT5x06 at 0x38. **\[known\]**
- LDO3 at 2.5 V powers the DSI PHY. **\[known\]**
- The DSI link is near its limit: 800×480×24 bit at 60 Hz needs about 553 Mbps payload plus overhead. Refresh rate is effectively fixed at about 60 Hz. **\[known, derived\]**
- One RGB888 frame is 1.152 MB. Scanout reads about 69 MB/s from PSRAM continuously. **\[derived\]**
- Measured on another P4 board (1024×600): CPU writes to PSRAM about 87 MB/s, PPA fastest engines about 360 MB/s. Expect similar order of magnitude here. **\[known elsewhere, re-measure\]**
- PPA: fill, alpha blend of two layers, scale/rotate/mirror (SRM), some color conversion. Works with DMA2D for data movement. No vector paths, no gradients, no text. **\[known\]**
- Supported pixel formats, scaling interpolation quality, and alpha modes for each PPA operation: **\[verify\]** in the IDF version used.
- Shared bottlenecks: PSRAM bandwidth and DMA2D bandwidth are shared by scanout, CPU, PPA, camera and JPEG. More parallel hardware does not mean unlimited speed.

## 3. Core idea: retained-mode texture compositor

Separate **when a pixel is drawn** from **when it is moved**.

1. Each UI element renders to an ARGB8888 texture in PSRAM with a good CPU rasterizer. This is slow, so it happens only when the element's content changes.
2. Every frame, the compositor uses the PPA to blend and move cached textures into the back framebuffer: position, alpha, scale, rotation.
3. Scanout (DSI/DPI) reads the front framebuffer with no CPU involvement.

What this implies:

- Rounded corners, shadows, gradients, icons and text are baked into textures (or 9-patch textures), not drawn per frame.
- Animations are free of rasterization: same texture, different transform or alpha.
- Per-frame cost is dominated by how many pixels the PPA must blend, so the design minimizes overlapping full-screen layers.

## 4. Memory budget (PSRAM)

| Item | Size |
| --- | --- |
| 2× RGB888 framebuffers (800×480×3) | 2.30 MB |
| One full-screen ARGB8888 layer | 1.54 MB |
| Texture cache (target) | 8–16 MB, tunable |
| Glyph/atlas pages (8-bit alpha, e.g. 512×512) | 0.26 MB each |
| Camera frames (if used) | per format, 2–3 buffers |
| Assets decoded at load (backgrounds) | as needed |

Total PSRAM size of the board must be confirmed. **\[verify\]** Internal SRAM is kept for line/tile scratch, DMA descriptors, and hot data.

## 5. Display pipeline

- DPI panel with `num_fbs = 2`, RGB888 framebuffers in PSRAM, 64-byte aligned.
- Flip by handing the back buffer's address to the panel draw call on the refresh-done or vsync callback (no copy). **\[verify\]**
- Experiment: RGB565 framebuffer with RGB888 on the wire, if the IDF version supports separate input and output color formats. This halves scanout bandwidth but loses color depth, so it is a fallback only, not the default.
- Always `esp_cache_msync` (C2M) after CPU writes that PPA or DMA will read; always align to cache line size.
- Bring-up order: enable LDO3 → create DSI bus → create DPI panel → power panel via ATtiny (0x85) → backlight (0x86). If blank, try powering before starting DSI. Timings may need empirical tuning because the bridge is fixed by the panel MCU.
- I2C: create one bus on GPIO7/GPIO8 and share the handle between ATtiny, touch, and codec.

## 6. Scene model

A tree of **nodes**. Each node has: transform (x, y, scale, rotation), opacity, clip, visibility, and a content source.

Content sources:

- **Texture node**: a cached ARGB8888 bitmap, with a dirty flag and a render callback.
- **9-patch node**: small texture stretched to any size, corners preserved (panels, buttons, cards).
- **Solid fill node**: opaque or translucent rectangle (PPA fill).
- **Text node**: cached label texture, or glyph run blended from an alpha atlas.
- **Image node**: pre-decoded bitmap (RGB888 or ARGB8888), optionally decoded by the hardware JPEG engine.
- **Live node**: external producer such as the camera or video (writes into its own buffer or region).

Rule of thumb: prefer many small nodes over a few full-screen ones, because the PPA cost scales with area.

## 7. Compositor loop

Per frame:

1. Advance animations (timeline update, spring or easing).
2. Update layout and mark changed nodes dirty.
3. Re-render dirty textures on the CPU (can run on core 1 while the PPA works).
4. Compute the **damage region** (union of changed node bounds, old and new).
5. Build a draw list for the damage region only: background restore, then nodes bottom-to-top.
6. Submit PPA operations asynchronously (fill, blend, SRM); wait on completion callbacks, not polling.
7. Flip buffers on vsync.

Background handling: because the back buffer is two frames stale with double buffering, damage tracking has to include the previous frame's damage as well. **\[design detail to decide: buffer age tracking\]**

## 8. Dirty tracking and damage

- Each node stores its previous bounds and current bounds.
- Per-frame damage = union of (old ∪ new) of changed nodes, merged into a small set of rectangles (limit to about 8 to avoid operation overhead).
- Full-screen redraw is the fallback for large transitions and should be budgeted rather than avoided at all costs: about 3.5 MB of traffic for one full-screen blend, around 10 ms at the measured PPA speed.

## 9. PPA scheduling

- One client per operation type if the API requires it. **\[verify\]**
- Operations are queued in order per frame; consecutive fills and blends within the same region can be fused where possible.
- The CPU never touches pixels the PPA is about to read without a cache sync.
- Completion is handled via the PPA event callback, which signals the frame task.
- Measure early: blend throughput by size and format, and scheduling overhead for many small operations (many tiny blits may be slower than one larger blit).

## 10. Animation

- Property animators on node transform and opacity, driven by a single timeline tick at display refresh.
- Easing curves and spring physics for natural motion. Scroll uses a velocity and friction model with overscroll.
- Page transitions: slide, push, fade, scale-in, all built from texture transforms.
- Press feedback: pre-baked pressed texture or a translucent overlay fill.
- PPA scale quality: **\[verify\]** whether scaling is smooth enough for visible animation. If not, animate by pre-rendered size steps or limit scaling to small elements.

## 11. Text

- Fonts rasterized once into 8-bit alpha atlases, then blended per color, or entire labels cached as textures.
- Unicode coverage needed: Latin and Cyrillic at minimum.
- Rasterizer options: FreeType, stb\_truetype, or Rust `fontdue` / `ab_glyph`; pick on size, speed, and quality.
- Subpixel positioning only if the cost is acceptable. Pixel-aligned text blits are cheapest.
- Label textures are invalidated only when text, size or color changes.

## 12. Texture rasterization (CPU)

Produces ARGB8888 textures for shapes, icons, shadows and gradients.

Options:

- **ThorVG** (C++): vector shapes, gradients, Lottie-style animation sources; embedded-friendly.
- **tiny-skia** (Rust): high-quality anti-aliased paths in pure Rust.
- **LVGL off-screen render**: use LVGL to draw a widget into a buffer, then treat it as a texture in our compositor (useful during migration).

Decision pending benchmark: cost to render typical elements (button, card with shadow, list row) on this CPU.

## 13. Widget layer (thin)

Widgets are state plus layout plus "produce a texture when dirty":

- v1 set: label, button, icon, toggle, slider, list (virtualized), tab/page container, dialog, keyboard.
- Layout: simple stack/flex and anchors. No general CSS-like engine in v1.
- Theming: colors, radii, spacing as tokens; shadow and gradient presets baked into texture generation.
- Virtualized lists: rows are textures; render a couple of rows ahead of the scroll direction off the critical frame.

## 14. Input

- FT5x06 via ESP-IDF touch driver at I2C 0x38; interrupt-driven if the interrupt line is wired. **\[verify\]**
- Gesture layer: tap, long press, drag, fling, pinch (if multi-touch is needed).
- Hit-testing against the node tree; touch events are delivered before layout and animation each frame.

## 15. Live layers: camera, video, face

- Camera: CSI → ISP → PPA scale into a region of the framebuffer or into a texture node. Keep the pipeline in RGB888 or a format the PPA accepts. **\[verify\]**
- Face: a small number of nodes (eyes, mouth, background) animated with the same system, no special path.
- JPEG/H.264: hardware decode directly into pixel buffers for images and video.

## 16. Apps and scripting

- Goal: SD-loaded apps without reflashing.
- Option A: MicroPython or Lua bindings that create nodes and set properties.
- Option B: a declarative UI description file loaded at runtime (JSON or a small DSL) plus scripted logic.
- Option C: WASM or dynamic loading in native code. Highest effort.
- Decision pending: language for the compositor core (C/C++ vs Rust) and the scripting story that fits it.

## 17. LVGL relationship

Three possible stances, to be decided after the milestone 1 benchmark:

1. **Own compositor only.** Highest ceiling, most work.
2. **LVGL 9.4+ with the PPA draw unit and image-heavy assets.** Fastest to a working UI; limited by LVGL's immediate-mode design for shadows, rounded shapes and gradients drawn live.
3. **Hybrid.** Own compositor core, LVGL rendering widgets off-screen into textures during early development.

## 18. Milestones

- **M0: Display bring-up.** LDO, DSI, DPI, ATtiny power and backlight, solid color fills, double-buffer flip without tearing. Find stable timings.
- **M1: Measure.** Benchmarks on the real panel: PPA fill and blend throughput by size and format, SRM quality and speed, CPU raster time for typical elements, PSRAM contention with scanout. These numbers decide the architecture.
- **M2: Compositor skeleton.** Node tree, texture cache, damage tracking, PPA draw list, frame loop at 60 fps with moving test layers.
- **M3: Text and shapes.** Glyph atlas, label textures, 9-patch panels, shadow textures, one animated screen.
- **M4: Input and widgets.** Touch, gestures, scrolling list, buttons, toggle, slider, page navigation.
- **M5: Live layers.** Camera preview and face layer alongside UI.
- **M6: Apps.** Scripting bindings or declarative UI loading from SD.
- **M7: Polish.** Theming, transitions, power and thermal behavior, long-run stability.

## 19. Risks

- PPA scale/blend quality or format support lower than assumed (mitigation: M1 benchmarks, pre-rendered size steps).
- Shared-bandwidth contention causing dropped frames (mitigation: budget layers, damage tracking, texture reuse).
- Panel timing instability because the bridge is configured by an unknown MCU (mitigation: early M0, collect working timings).
- Many small PPA operations having high overhead (mitigation: fuse operations, test batch sizes).
- Scope creep into a general toolkit (mitigation: thin widget set, defined v1 list).

## 20. Open questions

1. Core language: C/C++ or Rust? (Affects PPA/DMA2D bindings, rasterizer choice, and scripting.)
2. Exact PSRAM size and speed on this board.
3. IDF version: which PPA, DMA2D and DPI features exist (separate in/out color format, buffer flip API)?
4. Which scripting approach for SD-loaded apps?
5. Is touch interrupt wired to a usable GPIO?
6. What visual style is targeted (flat, glassy, shadows, motion intensity)? This determines how much baking and how many layers are needed.

---

# Addendum v0.2 — measured on hardware (ESP32-P4, 2026-11)

## A. What shipped

Stance 3 (hybrid) implemented: LVGL 9.6 as substrate (direct mode, 2 DPI
framebuffers, vsync-coalesced flush) + `main/comp.c`, a small direct-PPA
texture compositor for animated elements. No full custom compositor; no
second software draw unit; PPA does all pixel movement.

## B. Verified PPA / LVGL facts (differ from assumptions in v0.1)

1. **LVGL's stock PPA image path is a 1:1 blocking blend-blit** — no SRM,
   no scaling, no async. It is not a compositor; the custom path in
   comp.c is justified.
2. **The PPA driver maintains cache per op**: C2M sync of the input's
   extended window (full pic_w rows) and M2C invalidate of the output's
   extended window, around every operation. Compositor code needs no
   manual cache handling.
3. **Block-offset alignment constraints only apply with flash encryption**
   (in-buffer alignment check is skipped otherwise).
4. **PPA requires stride == pic_w × bpp** — there is no separate stride
   field; texture widths must be multiples of 8 for RGB888.
5. **PPA blend supports A8/A4 foregrounds; L8 is not supported.** SRM
   supports ARGB8888/RGB888/RGB565/YUV (incl. YUV420 — camera path).
6. **`PPA_ALPHA_SCALE` ratio range is exclusive (0,1)** — map opacity as
   `(opa+1)/257.0f`.
7. **LVGL snapshot under `LV_OS_NONE`**: shadow styles spawn a sub-layer
   task the snapshot dispatch loop never drives to completion → the
   snapshot stalls (NULL). Fake shadows with translucent bg + border
   halo instead. Call `lv_obj_update_layout` before `lv_snapshot_take`
   or coords resolve to 0/0.
8. **LVGL allocator is a Kconfig *choice*** — set `CONFIG_LV_USE_CLIB_MALLOC=y`
   (not `LV_USE_STDLIB_MALLOC`, an int). Needed because the built-in
   192 KB internal-RAM pool cannot hold the textures; clib malloc then
   routes large blocks to PSRAM (`SPIRAM_MALLOC_ALWAYSINTERNAL=4096`).
9. **Explicit `PRIV_REQUIRES` on the main component disables IDF's
   "main depends on all components" and breaks the ULP sub-build's
   include dirs** — leave main without explicit REQUIRES.

## C. Measured numbers (this board)

| Path | Result |
|---|---|
| Composite (10 blocking PPA ops/frame: 5 restore + 5 draw) | **4.5–5 ms/frame** |
| Steady-state flip cadence (comp-owned frames) | **59–60 FPS** (vsync-paced) |
| CPU per composited frame | a few dozen µs (op submission only) |
| PPA fill | 578–594 MB/s |
| PPA SRM PSRAM→PSRAM | 220–260 MB/s bus |
| PPA op floor (16×16 fill) | ~50 µs overhead/op |
| CPU PSRAM writes | ~87 MB/s (PPA is 3–7× faster) |
| Scanout | ~69 MB/s |

The earlier "39 FPS" reading was boot+bench pollution in the first
counter window; steady-state is vsync-limited 60 FPS, and the composite
cost (~5 ms) sits well inside the 16.6 ms budget — restoring old∪new
bboxes and blocking mode are *not* the bottleneck. Cache-row-sync of
full pic_w rows costs ~0.5 ms/op but is amortized fine at this op count.

## D. Architecture as built

- **Objects** = LVGL widgets rendered once into ARGB8888 textures
  (`lv_snapshot_take` on a scratch screen, deleted after). Opaque
  textures baked over bg `0x101418` so SRM-replace keeps rounded
  corners; translucent ones keep per-pixel alpha and go through PPA
  blend (bg = pristine rect, fg = texture, animated alpha).
- **Per frame, per object**: one restore (pristine → old+new bbox) + one
  draw; skipped entirely if that buffer already matches. Per-buffer
  last-rect state; full-FB pristine wipe on the first composite after a
  scene switch (kills ghosts).
- **Integration**: `flush_cb` composites the freshly rendered FB before
  commit; frames with no LVGL pass composite straight into the back FB
  and queue their own flip. `comp_animate()` ticks once per loop.
- **Zones**: all object paths are disjoint from each other and from
  static UI (verified in comp.c comments).

## E. Deferred optimizations (not needed at current budget)

- Sliver restore (old∖new only) — saves ~1 ms/frame, irrelevant while
  vsync-paced.
- NON_BLOCKING op batching — CPU is already near-idle; adds complexity.
- PPA SRM queue depth / client priority tuning.

## F. Still open

- Visual confirmation on hardware (smoothness, bench↔comp button, touch).
- Remote URL for the repo (`git remote add origin` + push).
- Camera/WiFi coexistence bandwidth test (M5).
