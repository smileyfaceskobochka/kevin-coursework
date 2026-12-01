/* Material Symbols Rounded icon set (subset, 24 px).
 *
 * Generated with lv_font_conv from
 *   MaterialSymbolsRounded[FILL,GRAD,opsz,wght].ttf
 * instantiated at GRAD=0, opsz=24, wght=400 with FILL=0 (outlined) and
 * FILL=1 (filled). MD3 navigation uses the outlined font for idle
 * destinations and the filled font for the selected one.
 *
 * The subset keeps the codepoints the UI needs now plus the obvious
 * next screens (media, storage, status). To add a glyph: add its
 * codepoint to the lv_font_conv command, regenerate the two fonts in
 * ui/fonts/, and add a UI_ICON_* name here. Never hardcode a codepoint
 * in a screen.
 */
#pragma once

#include <stdint.h>

#include "lvgl.h"

LV_FONT_DECLARE(ui_font_icons_24);
LV_FONT_DECLARE(ui_font_icons_filled_24);

#define UI_ICON_FONT         (&ui_font_icons_24)
#define UI_ICON_FONT_FILLED  (&ui_font_icons_filled_24)
#define UI_ICON_SIZE         24

/* navigation */
#define UI_ICON_HOME         0xE9B2
#define UI_ICON_APPS         0xE5C3
#define UI_ICON_GRID         0xE9B0
#define UI_ICON_CAMERA       0xE412
#define UI_ICON_SOUND        0xE405
#define UI_ICON_EQUALIZER    0xE1B8
#define UI_ICON_SETTINGS     0xE8B8
#define UI_ICON_SYSTEM       0xE322
#define UI_ICON_TUNE         0xE429

/* status */
#define UI_ICON_WIFI         0xE63E
#define UI_ICON_BATTERY      0xE1A5
#define UI_ICON_BLUETOOTH    0xE1A7
#define UI_ICON_VOLUME       0xE050
#define UI_ICON_USB          0xE1E0
#define UI_ICON_SD_CARD      0xE623
#define UI_ICON_SENSORS      0xE51E
#define UI_ICON_SPEED        0xE9E4
#define UI_ICON_CLOUD        0xF15C

/* light / sleep */
#define UI_ICON_DARK_MODE    0xE51C
#define UI_ICON_BEDTIME      0xF159
#define UI_ICON_LIGHT_MODE   0xE518
#define UI_ICON_BRIGHTNESS   0xE3AB
#define UI_ICON_NIGHTLIGHT   0xF03D
#define UI_ICON_SUNNY        0xE81A

/* media */
#define UI_ICON_PLAY         0xE037
#define UI_ICON_PAUSE        0xE034
#define UI_ICON_NEXT         0xE044
#define UI_ICON_PREV         0xE045
#define UI_ICON_MIC          0xE31D
#define UI_ICON_VIDEOCAM     0xE04B
#define UI_ICON_IMAGE        0xE3F4

/* actions */
#define UI_ICON_ADD          0xE145
#define UI_ICON_CLOSE        0xE5CD
#define UI_ICON_CHECK        0xE668
#define UI_ICON_BACK         0xE5C4
#define UI_ICON_CHEVRON_L    0xE5CB
#define UI_ICON_CHEVRON_R    0xE5CC
#define UI_ICON_SEARCH       0xEF7A
#define UI_ICON_MORE         0xE5D4
#define UI_ICON_REFRESH      0xE5D5
#define UI_ICON_POWER        0xF8C7
#define UI_ICON_DOWNLOAD     0xF090
#define UI_ICON_UPLOAD       0xF09B
#define UI_ICON_DELETE       0xE92E
#define UI_ICON_EDIT         0xF097
#define UI_ICON_SAVE         0xE161
#define UI_ICON_FOLDER       0xE2C7

/* misc */
#define UI_ICON_INFO         0xE88E
#define UI_ICON_WARNING      0xF083
#define UI_ICON_STAR         0xF09A
#define UI_ICON_FAVORITE     0xE87E
#define UI_ICON_NOTIFY       0xE7F5
#define UI_ICON_PERSON       0xF0D3
#define UI_ICON_LOCK         0xE899
#define UI_ICON_VISIBLE      0xE8F4
#define UI_ICON_HIDDEN       0xE8F5
#define UI_ICON_CALL         0xF0D4

/* Set a label's text to a single icon. The codepoint is encoded as UTF-8
 * (all Material Symbols live in the BMP private use area, so this is
 * three bytes). The label font is left alone: pass UI_ICON_FONT or
 * UI_ICON_FONT_FILLED at creation. */
void ui_icon_set(lv_obj_t *label, uint32_t codepoint);

/* Create an icon label with the given font and colour. */
lv_obj_t *ui_icon_create(lv_obj_t *parent, uint32_t codepoint,
                         const lv_font_t *font, uint32_t color);
