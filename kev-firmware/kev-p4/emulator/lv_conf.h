/* LVGL configuration for the PC UI emulator.
 *
 * Mirrors the target's display constraints (see main/display_config.h
 * and the board README): 800x480, RGB888 output, 32-bit color depth,
 * 64-byte draw-buffer alignment, 10 ms refresh period. Widgets/fonts
 * use LVGL's defaults, exactly like the firmware (sdkconfig keeps the
 * LVGL defaults for fonts/theme). Only host-specific choices differ:
 * CLIB malloc (no 64 KB pool), no OS, no PPA (the emulator uses the
 * software compositor backend in main/comp.c). */
#pragma once

#define LV_CONF_H 1

/* ---- color / display ------------------------------------------------ */
#define LV_COLOR_DEPTH 32

/* ---- memory / OS ---------------------------------------------------- */
#define LV_USE_OS LV_OS_NONE
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB

/* match sdkconfig: CONFIG_LV_DEF_REFR_PERIOD=10 */
#define LV_DEF_REFR_PERIOD 10

/* match sdkconfig buffer alignment so the same RGB888 stride is used */
#define LV_DRAW_BUF_ALIGN 64
#define LV_DRAW_BUF_STRIDE_ALIGN 32

/* ---- logging -------------------------------------------------------- */
#define LV_USE_LOG 1
#define LV_LOG_LEVEL LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF 1

/* ---- drawing -------------------------------------------------------- */
#define LV_USE_DRAW_SW 1
#define LV_DRAW_SW_SUPPORT_RGB888 1
#define LV_DRAW_SW_SUPPORT_ARGB8888 1
#define LV_DRAW_SW_SUPPORT_XRGB8888 1
#define LV_DRAW_SW_SUPPORT_RGB565 1

/* no hardware accelerators on the host */
#define LV_USE_PPA 0

/* ---- theme / fonts -------------------------------------------------- */
/* ui_font_icons_*.c are generated compressed (lv_font_conv default);
 * without this the glyph decoder is not compiled in and every icon
 * silently renders as nothing. */
#define LV_USE_FONT_COMPRESSED 1
#define LV_USE_THEME_DEFAULT 1
#define LV_THEME_DEFAULT_DARK 1
#define LV_FONT_MONTSERRAT_12 1
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_28 1
#define LV_FONT_DEFAULT LV_FONT_DEFAULT_MONTSERRAT_14

/* ---- diagnostics ---------------------------------------------------- */
#define LV_USE_SYSMON 0
#define LV_USE_PERF_MONITOR 0
#define LV_USE_MEM_MONITOR 0
#define LV_USE_OBSERVER 1

/* the emulator does not use files/decoders/images from LVGL */
#define LV_USE_FS_STDIO 0
#define LV_USE_PNG 0
#define LV_USE_BMP 0
#define LV_USE_SJPG 0
#define LV_USE_GIF 0
