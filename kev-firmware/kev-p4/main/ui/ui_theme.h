/* Robot UI theme: palette + LVGL theme declaration (see ui_theme.c).
 *
 * The LVGL theme is lv_theme_default (dark) chained as parent theme, so
 * every widget keeps its base styles; the apply callback adds the robot
 * palette on top. Screens pick up the theme automatically at creation.
 *
 * The palette is expressed twice: the original UI_COL_* names (kept so
 * existing screens do not churn) and an MD3 role layer on top. New code
 * should use the role names - they say what a colour is *for*, which is
 * what makes an MD3 surface hierarchy stay consistent as screens grow. */
#pragma once

#include "lvgl.h"

/* palette - declare all UI colors through these, never inline hex */
#define UI_COL_BG        0x36413E /* main background: muted grey-green   */
#define UI_COL_ACCENT    0xDDFFD9 /* brightest accent: titles, highlights */
#define UI_COL_ACCENT_2  0xA9EFA2 /* mid accent: interactive elements     */
#define UI_COL_ACCENT_3  0x95E88C /* deep accent: details, pressed states */

/* tab bar (screens other than home) */
#define UI_COL_TAB          0x6E8172 /* inactive tab / circle button bg */
#define UI_COL_TAB_PRESSED  0x5D6E61 /* inactive tab, pressed           */
#define UI_COL_TAB_ACTIVE   0xD9E7C3 /* active tab bg (pale, see mock)  */
#define UI_COL_TAB_TX       0xE3EFDA /* inactive tab label              */
#define UI_COL_TAB_TX_ACTIVE 0x2C3833 /* active tab label (dark)        */

/* ---------------------------------------------------------- MD3 roles --
 * Colour roles, mapped onto the robot palette. Elevation in MD3 is a
 * tonal step, not a shadow: higher surfaces get lighter. */
#define UI_COL_SURFACE                  UI_COL_BG
#define UI_COL_SURFACE_CONTAINER        0x3F4B46 /* +1 level            */
#define UI_COL_SURFACE_CONTAINER_HIGH   0x4A5650 /* +2 levels           */
#define UI_COL_SURFACE_CONTAINER_PRESSED 0x47534D /* +1 plus state layer */
#define UI_COL_CAMERA_VIEWPORT          0x2A322F /* camera preview well */

#define UI_COL_ON_SURFACE               UI_COL_ACCENT
#define UI_COL_ON_SURFACE_VARIANT       0xC3D4BC

#define UI_COL_PRIMARY                  UI_COL_ACCENT_2
#define UI_COL_ON_PRIMARY               0x1B3A1A
#define UI_COL_PRIMARY_CONTAINER        UI_COL_TAB_ACTIVE
#define UI_COL_ON_PRIMARY_CONTAINER     UI_COL_TAB_TX_ACTIVE
#define UI_COL_PRIMARY_CONTAINER_PRESSED 0xC9D9B5

#define UI_COL_SECONDARY_CONTAINER      UI_COL_TAB
#define UI_COL_ON_SECONDARY_CONTAINER   UI_COL_TAB_TX
#define UI_COL_SECONDARY_CONTAINER_PRESSED UI_COL_TAB_PRESSED

#define UI_COL_OUTLINE                  0x6B7A70
#define UI_COL_OUTLINE_VARIANT          0x4D5A53
#define UI_COL_ERROR                    0xFFB4AB
#define UI_COL_ON_ERROR                 0x690005

/* ---------------------------------------------------------- MD3 shape --
 * Corner scale. FULL is LV_RADIUS_CIRCLE: a pill or a circle depending
 * on the object's smaller side. */
#define UI_SHAPE_XS      4
#define UI_SHAPE_SM      8
#define UI_SHAPE_MD      12
#define UI_SHAPE_LG      16
#define UI_SHAPE_XL      28
#define UI_SHAPE_FULL    0x7FFF

/* MD3 type scale, mapped to the Montserrat cuts the firmware ships. */
#define UI_FONT_LABEL      (&lv_font_montserrat_12) /* label medium  */
#define UI_FONT_BODY       (&lv_font_montserrat_14) /* body medium   */
#define UI_FONT_TITLE      (&lv_font_montserrat_20) /* title large   */
#define UI_FONT_HEADLINE   (&lv_font_montserrat_28) /* headline      */

/* Build the theme and set it on the default display. Call once after
 * lv_init(), before any screen or widget is created. */
void ui_theme_init(void);
