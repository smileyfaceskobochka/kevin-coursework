#pragma once

#include <stdint.h>
#include <stdbool.h>

/* PPA texture compositor for the robot UI.
 *
 * LVGL renders only the STATIC scene (theme background, pill, static
 * widgets). Every animated element is an ARGB8888 texture registered
 * here; each frame the PPA composites the textures into the back
 * framebuffer (blend: per-pixel alpha over the pristine snapshot;
 * SRM: opaque replace), then the buffer flips. Zero CPU
 * rasterization per frame; texture content is re-rendered by the
 * owner (e.g. the halftone strobe) whenever the animation needs it.
 *
 * Frame integration (see lvgl_app.c):
 *   - flush_cb: after a LVGL pass, the compositor adds its pending
 *     objects into the same buffer before the flip.
 *   - when no LVGL pass ran, the compositor composites pending
 *     objects into the back framebuffer and queues the flip itself.
 * Cache coherency is handled per-op by the PPA driver (C2M of input
 * rows before, M2C invalidate of output rows after). */

void comp_init(void);

/* Scene state machine. on=true when the compositor owns animation on
 * the active screen: the pristine snapshot is invalidated and
 * re-captured from the first committed full render (LVGL flips
 * normally until then). */
void comp_scene_switch(bool on);
bool comp_active(void);
bool comp_pristine_ready(void);

/* Copy the just-committed framebuffer (fully rendered static scene) into
 * the pristine snapshot. Call when comp_active() && !comp_pristine_ready()
 * and no flip is pending for this frame. */
void comp_pristine_capture(const uint8_t *scanned_fb);

/* Register an ARGB8888 texture (stride == w*4) at a fixed screen
 * position. Returns the object id, or -1 when the registry is full. */
int comp_obj_add(const void *data, int w, int h, int x, int y,
                 bool translucent);

/* Register an A8 (alpha-only, 1 byte/px) texture painted in one fixed
 * color - the cheap path for halftone dots, glyphs, masks. Returns the
 * object id, or -1 when the registry is full. */
int comp_obj_add_a8(const void *data, int w, int h, int x, int y,
                    uint8_t r, uint8_t g, uint8_t b);

/* Point an object at new texture content (and/or dimensions) and mark
 * it for repaint - every registered framebuffer gets the new content
 * on its next flip. */
void comp_obj_set_tex(int id, const void *data, int w, int h);

/* Force an object to repaint its current content on the next flip
 * (after a scene switch wiped the framebuffers to the pristine). */
void comp_obj_reshow(int id);

/* Scene visibility: a hidden object is skipped by comp_pending() and by
 * both compositing passes, so objects owned by another screen never
 * paint over the active scene (the scene-switch wipe removes their last
 * pixels). Showing an object marks it for repaint. */
void comp_obj_set_visible(int id, bool visible);

/* Move an object to a new screen position (content unchanged). The old
 * rect is restored from the pristine snapshot before the new one is
 * blended, so moving leaves no ghost. No-op when the position is
 * unchanged. */
void comp_obj_move(int id, int x, int y);

/* Declare the sub-rect of the texture that carries content (0,0,0,0 is
 * invalid - use the full texture by not calling this). Only that rect
 * gets composited, so transparent margins never erase other objects'
 * content underneath, and blends stay as small as possible. */
void comp_obj_set_region(int id, int rx, int ry, int rw, int rh);

/* True when some object's newest content is not on screen in either
 * framebuffer yet (i.e. a composite + flip is due). */
bool comp_pending(void);

/* Compositing wanted on flush_cb (scene active and snapshot valid). */
bool comp_wants_composite(void);

/* Composite all pending objects into the given back framebuffer. bidx
 * selects the per-buffer paint state (0/1 for the two DPI
 * framebuffers). */
void comp_composite(uint8_t *fb, int bidx);
