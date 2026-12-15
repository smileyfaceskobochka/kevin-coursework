/* Compact Material 3 slider shared by the robot screens.
 *
 * The widget stays a normal lv_slider for value/drag handling; its built-in
 * track and knob are transparent and the MD3 visuals (thick track, thin tall
 * handle, gap around the handle) are painted in ui_slider.c. The default
 * variant is 22 px handle, 8 px track and 4 px gap so several slider blocks
 * fit inside a card without scrolling. */
#pragma once

#include <stdint.h>

#include "lvgl.h"

typedef struct {
    int track_h;
    int handle_w;
    int handle_h;
    int gap;

    lv_obj_t *slider;
    lv_obj_t *value_lb;
    const char *fmt;
    void (*apply)(int);
} ui_slider_t;

/* Create a slider inside parent, filling its width. The configuration's
 * apply callback is called on every value change, after value_lb (if any)
 * has been updated using fmt. */
lv_obj_t *ui_slider_create(lv_obj_t *parent, ui_slider_t *cfg, int min,
                           int max, int value);

/* Set a slider and its formatted value label without firing apply. */
void ui_slider_set(ui_slider_t *cfg, int value);

/* Slider block: icon + name + live formatted value on top, MD3 slider
 * underneath. Returns the block object (for hiding in a flex column). */
lv_obj_t *ui_slider_block(lv_obj_t *parent, uint32_t icon, const char *name,
                          ui_slider_t *cfg, int min, int max, int value);
