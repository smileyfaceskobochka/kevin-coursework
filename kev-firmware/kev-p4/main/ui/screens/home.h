/* Home screen of the robot UI (see home.c). */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Halftone background configuration: ONE corner tile (pill_r x pill_r)
 * is rendered into PSRAM and placed in all four screen corners with
 * 90-degree rotations. Inside the tile balls grow radially from the
 * pill corner arc (smallest at the pill edge) toward the screen corner
 * (largest at 0,0); the pill area stays dot-free. */
typedef struct {
    uint32_t ball_max;    /* ball diameter at the screen corner, px    */
    uint32_t spacing;     /* grid pitch: edge gap at max size, px      */
    int32_t ofs_x, ofs_y; /* grid phase / alignment, px                */
    uint32_t pill_r;      /* pill corner radius = tile size, px        */
    float r_scale;        /* ball radius multiplier (1 = full size)    */
} ui_home_halftone_t;

/* Build (once) and load the Home screen. */
void ui_home_load(void);

/* Regenerate the halftone background with a new configuration. */
void ui_home_halftone(const ui_home_halftone_t *cfg);

/* Strobe the ball radius on/off (timer-driven re-render of the tile). */
void ui_home_strobe(bool on);

/* Scene visibility + return-to-home support: hide the corner tiles and
 * ring strips when leaving home (the compositor skips hidden objects),
 * show + force-repaint them when returning (a scene switch's pristine
 * wipe erases them from the framebuffers). */
void ui_home_show(bool on);
