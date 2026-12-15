/* PC UI emulator for the ESP32-P4 robot firmware.
 *
 * It compiles the SAME UI sources as the firmware (main/ui/... plus
 * main/comp.c with the host software backend) against LVGL 9.6 with an
 * 800x480 RGB888 DIRECT double-buffered display - the exact framebuffer
 * format and render mode the board uses. The only host-specific pieces
 * are in stubs/ and host_port.c (time, heap, tasks, touch, backlight),
 * plus the compositor scheduling loop below, which mirrors
 * main/lvgl_app.c's flip logic one-to-one.
 *
 * Controls:
 *   mouse             touch (press = finger down, position = gaze)
 *   1..5              open Apps / Camera / Sound / Settings / System
 *   h, 0              back to Home
 *   t                 toggle the "tired" expression
 *   s                 toggle the sleeping expression (Zzz)
 *   F12               save a BMP screenshot
 *   q, Esc            quit
 *
 * CLI: see --help. Useful for scripted checks:
 *   kev-ui-emulator --headless --seconds 5 --open 0 --screenshot apps.bmp
 */

#include <SDL.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lvgl.h"

#include "display_config.h"
#include "comp.h"
#include "app.h"
#include "eyes.h"
#include "home.h"
#include "panel.h"
#include "touch.h"
#include "esp_timer.h"
#include "lvgl_app.h"

#include "host_port.h"
#include "camera_host.h"
#include "camera.h"
#include "motion.h"
#include "face_track.h"
#include "head.h"
#include "face_sim.h"
#include "settings.h"

/* --------------------------------------------------------------- state --- */

static uint8_t *s_fbs[2];
static const uint8_t *s_scanned;
static bool s_have_commit;   /* a full LVGL pass has been presented      */
static unsigned s_lvgl_flips;/* flushes (frames) per loop iteration      */
static unsigned s_frames;    /* presented frames (fps counter)           */

static bool s_headless;
static int s_scale = 1;
static double s_seconds;
static const char *s_shot;
static int s_open = -1;
static bool s_tired;
static bool s_sleeping;
static int s_dim = -1;
static double s_wake_at = -1;
static bool s_woken;
static double s_home_at = -1;
static bool s_homed;
static double s_open_at = -1;
static int s_open_at_idx = -1;
static bool s_opened_at;
static bool s_face;          /* synthetic face feed (no esp-dl on the host) */
static bool s_mirror;        /* force the preview mirrored */
static bool s_no_mirror;     /* force it unmirrored (default is mirrored) */

static SDL_Window *s_win;
static SDL_Renderer *s_ren;
static SDL_Texture *s_tex;

/* ------------------------------------------------------------ helpers --- */

static uint32_t tick_cb(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

/* 24-bit BMP of the current framebuffer (for CI / before-flash checks) */
static bool save_bmp(const char *path, const uint8_t *fb)
{
    if (!fb) {
        return false;
    }
    const int w = DISPLAY_H_RES;
    const int h = DISPLAY_V_RES;
    const int row = (w * 3 + 3) & ~3;
    const uint32_t data_n = (uint32_t)row * h;
    uint8_t hdr[54] = { 0 };

    hdr[0] = 'B';
    hdr[1] = 'M';
    put32(hdr + 2, 54 + data_n);
    put32(hdr + 10, 54);
    put32(hdr + 14, 40);
    put32(hdr + 18, (uint32_t)w);
    put32(hdr + 22, (uint32_t)h);
    put16(hdr + 26, 1);
    put16(hdr + 28, 24);
    put32(hdr + 34, data_n);

    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "screenshot: cannot open %s\n", path);
        return false;
    }
    bool ok = fwrite(hdr, 1, sizeof(hdr), f) == sizeof(hdr);
    uint8_t *line = calloc(1, (size_t)row);
    if (!line) {
        fclose(f);
        return false;
    }
    for (int y = h - 1; y >= 0 && ok; y--) {
        const uint8_t *src = fb + (size_t)y * w * 3;
        /* LVGL RGB888 is B,G,R in memory on little-endian, which is
         * exactly BMP's 24-bit byte order - copy straight through */
        memcpy(line, src, (size_t)w * 3);
        ok = fwrite(line, 1, (size_t)row, f) == (size_t)row;
    }
    free(line);
    fclose(f);
    if (ok) {
        fprintf(stderr, "screenshot: wrote %s (%dx%d)\n", path, w, h);
    }
    return ok;
}

/* ----------------------------------------------------------- present --- */

void host_present(const uint8_t *fb)
{
    static int64_t s_last_warn;

    s_scanned = fb;
    s_have_commit = true;
    s_frames++;

    if (s_headless) {
        return;
    }
    SDL_UpdateTexture(s_tex, NULL, fb, DISPLAY_H_RES * 3);
    SDL_SetRenderDrawColor(s_ren, 0, 0, 0, 255);
    SDL_RenderClear(s_ren);
    SDL_RenderCopy(s_ren, s_tex, NULL, NULL);

    /* the panel backlight is a darkening overlay: PWM 255 = clear,
     * PWM 0 = black. panel_backlight_get() also advances the fade. */
    const int pwm = panel_backlight_get();
    if (pwm < 255) {
        SDL_SetRenderDrawBlendMode(s_ren, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(s_ren, 0, 0, 0, (Uint8)(255 - pwm));
        SDL_RenderFillRect(s_ren, NULL);
    }
    SDL_RenderPresent(s_ren);

    (void)s_last_warn;
}

/* ------------------------------------------------------------- flush --- */

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    if (!lv_display_flush_is_last(disp)) {
        /* direct mode emits one flush per invalidated area; the last
         * one carries the whole committed buffer (see lvgl_app.c) */
        lv_display_flush_ready(disp);
        return;
    }
    (void)area;
    if (comp_wants_composite()) {
        comp_composite(px_map, px_map == s_fbs[0] ? 0 : 1);
    }
    s_lvgl_flips++;
    host_present(px_map);
    lv_display_flush_ready(disp);
}

/* ------------------------------------------------------------- input --- */

static void indev_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    int16_t x = 0, y = 0;
    if (touch_get_point(&x, &y)) {
        data->point.x = x;
        data->point.y = y;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

/* ---------------------------------------------------------- scenarios --- */

static void handle_key(SDL_Keycode k)
{
    switch (k) {
    case SDLK_ESCAPE:
    case SDLK_q:
        exit(0);
    case SDLK_1: ui_app_open_index(0); break;
    case SDLK_2: ui_app_open_index(1); break;
    case SDLK_3: ui_app_open_index(2); break;
    case SDLK_4: ui_app_open_index(3); break;
    case SDLK_5: ui_app_open_index(4); break;
    case SDLK_h:
    case SDLK_0: ui_go_home(); break;
    case SDLK_t:
        s_tired = !s_tired;
        ui_eyes_tired(s_tired);
        break;
    case SDLK_s:
        s_sleeping = !s_sleeping;
        ui_eyes_sleep(s_sleeping);
        if (!s_sleeping) {
            ui_home_strobe(true);
        }
        break;
    case SDLK_F12:
        save_bmp("emulator-shot.bmp", s_scanned);
        break;
    default:
        break;
    }
}

static void apply_scenario(void)
{
    if (s_open >= 0) {
        ui_app_open_index(s_open);
    }
    if (s_tired) {
        ui_eyes_tired(true);
    }
    if (s_sleeping) {
        ui_eyes_sleep(true);
    }
    if (s_dim >= 0) {
        panel_backlight_set((uint8_t)s_dim);
    }
}

/* ------------------------------------------------------------ startup --- */

static void usage(const char *argv0)
{
    fprintf(stderr,
        "usage: %s [options]\n"
        "  --scale N          window scale factor (default 1 = 800x480)\n"
        "  --headless         no window (for CI / screenshots)\n"
        "  --seconds S        quit after S seconds\n"
        "  --screenshot PATH  save the last frame as a 24-bit BMP\n"
        "  --open N           start on tab screen N (0..4)\n"
        "  --tired            start with the tired expression\n"
        "  --sleep            start with the sleeping expression (Zzz)\n"
        "  --dim PWM          set backlight (0..255)\n"
        "  --wake S           wake from the sleep scenario after S seconds\n"
        "  --home-at S        go back to Home after S seconds (round-trip)\n"
        "  --open-at S N      open tab screen N after S seconds\n"
        "  --face             synthetic face tracking feed (head + eyes)\n"
        "  --mirror           force the camera preview mirrored (default)\n"
        "  --no-mirror        force it unmirrored (default settings mirror)\n"
        "keys: 1..5 tabs, h home, t tired, s sleep, F12 shot, q quit\n",
        argv0);
}

static void parse_args(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            exit(0);
        } else if (strcmp(argv[i], "--headless") == 0) {
            s_headless = true;
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            s_scale = atoi(argv[++i]);
            if (s_scale < 1) {
                s_scale = 1;
            }
        } else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            s_seconds = atof(argv[++i]);
        } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            s_shot = argv[++i];
        } else if (strcmp(argv[i], "--open") == 0 && i + 1 < argc) {
            s_open = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--tired") == 0) {
            s_tired = true;
        } else if (strcmp(argv[i], "--sleep") == 0) {
            s_sleeping = true;
        } else if (strcmp(argv[i], "--dim") == 0 && i + 1 < argc) {
            s_dim = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--wake") == 0 && i + 1 < argc) {
            s_wake_at = atof(argv[++i]);
        } else if (strcmp(argv[i], "--home-at") == 0 && i + 1 < argc) {
            s_home_at = atof(argv[++i]);
        } else if (strcmp(argv[i], "--open-at") == 0 && i + 2 < argc) {
            s_open_at = atof(argv[++i]);
            s_open_at_idx = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--face") == 0) {
            s_face = true;
        } else if (strcmp(argv[i], "--mirror") == 0) {
            s_mirror = true;
        } else if (strcmp(argv[i], "--no-mirror") == 0) {
            s_no_mirror = true;
        } else {
            fprintf(stderr, "unknown option: %s\n", argv[i]);
            usage(argv[0]);
            exit(2);
        }
    }
}

/* ---- camera live controls (host implementation) ----
 * The shared Camera screen calls these; the board forwards sensor settings
 * to the LP core, the emulator applies them to the webcam pipeline. Mirror,
 * flip and zoom are done in the scaler, exposure as a gain, and the test
 * pattern is generated locally. */
void ui_camera_ctl_exposure_auto(bool on)
{
    camera_host_set_auto_exposure(on);
}

void ui_camera_ctl_exposure(int target)
{
    camera_host_set_exposure(target);
}

void ui_camera_ctl_brightness(int value)
{
    camera_host_set_brightness(value);
}

void ui_camera_ctl_contrast(int percent)
{
    camera_host_set_contrast(percent);
}

void ui_camera_ctl_saturation(int percent)
{
    camera_host_set_saturation(percent);
}

void ui_camera_ctl_zoom(int percent)
{
    camera_host_set_zoom(percent);
}

void ui_camera_ctl_vflip(bool on)
{
    camera_host_set_flip(on);
}

void ui_camera_ctl_mirror(bool on)
{
    camera_host_set_mirror(on);
}

void ui_camera_ctl_test_pattern(bool on)
{
    camera_host_set_test_pattern(on);
}

/* ---- register lab (host implementation) ----
 * The Settings tab pokes raw sensor registers. A webcam has none, so the
 * host keeps a tiny register file: the OV5647 ID answers as 0x5647, the
 * preset blocks start at 0, and any other address reads back 0. That is
 * enough to check the lab's layout and its read/write path. */
static struct {
    uint16_t reg;
    uint8_t val;
} s_lab_regs[] = {
    { 0x300A, 0x56 }, { 0x300B, 0x47 }, { 0x3000, 0x02 },
    { 0x3010, 0x04 }, { 0x3B00, 0x00 }, { 0x3B08, 0x00 },
    { 0x3503, 0x00 }, { 0x503D, 0x00 },
};
#define LAB_REGS_N (sizeof(s_lab_regs) / sizeof(s_lab_regs[0]))

bool ui_camera_ctl_reg_read(uint16_t reg, uint8_t *val)
{
    *val = 0;
    for (unsigned i = 0; i < LAB_REGS_N; i++) {
        if (s_lab_regs[i].reg == reg) {
            *val = s_lab_regs[i].val;
            break;
        }
    }
    return true;
}

bool ui_camera_ctl_reg_write(uint16_t reg, uint8_t val)
{
    for (unsigned i = 0; i < LAB_REGS_N; i++) {
        if (s_lab_regs[i].reg == reg) {
            s_lab_regs[i].val = val;
            break;
        }
    }
    return true;
}

int main(int argc, char **argv)
{
    parse_args(argc, argv);

    if (s_headless) {
        SDL_Init(0);
    } else {
        if (SDL_Init(SDL_INIT_VIDEO) != 0) {
            fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
            return 1;
        }
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
        s_win = SDL_CreateWindow("kev-p4 UI emulator",
                                 SDL_WINDOWPOS_CENTERED,
                                 SDL_WINDOWPOS_CENTERED,
                                 DISPLAY_H_RES * s_scale,
                                 DISPLAY_V_RES * s_scale,
                                 SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
        if (!s_win) {
            fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
            return 1;
        }
        s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_ACCELERATED);
        if (!s_ren) {
            s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_SOFTWARE);
        }
        if (!s_ren) {
            fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
            return 1;
        }
        SDL_RenderSetLogicalSize(s_ren, DISPLAY_H_RES, DISPLAY_V_RES);
        s_tex = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_BGR24,
                                  SDL_TEXTUREACCESS_STREAMING,
                                  DISPLAY_H_RES, DISPLAY_V_RES);
        if (!s_tex) {
            fprintf(stderr, "SDL_CreateTexture: %s\n", SDL_GetError());
            return 1;
        }
    }

    /* same allocation contract as the DPI buffers: 64-byte aligned,
     * two full RGB888 framebuffers */
    for (int i = 0; i < 2; i++) {
        s_fbs[i] = aligned_alloc(64, DISPLAY_FB_BYTES);
        if (!s_fbs[i]) {
            fprintf(stderr, "framebuffer allocation failed\n");
            return 1;
        }
        memset(s_fbs[i], 0, DISPLAY_FB_BYTES);
    }
    s_scanned = s_fbs[0];

    lv_init();
    lv_tick_set_cb(tick_cb);

    lv_display_t *disp = lv_display_create(DISPLAY_H_RES, DISPLAY_V_RES);
    /* the board renders RGB888 end to end (display_config.h) */
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB888);
    lv_display_set_buffers(disp, s_fbs[0], s_fbs[1], DISPLAY_FB_BYTES,
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flush_cb);

    comp_init();
    /* The shared tracker/head own their own state; initialise them before
     * the UI starts so the face timer can read valid (empty) state. */
    face_track_init(480, 270);
    head_init();
    settings_init();
    ui_start();
    camera_host_open();

    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, indev_read_cb);

    /* Restore the saved camera/motion state (mirror is on by default). The
     * scripted overrides below are for screenshots, not user settings. */
    ui_camera_apply_settings();
    if (s_no_mirror) {
        ui_camera_view_set(false, false);
    } else if (s_mirror) {
        ui_camera_view_set(true, false);
    }
    apply_scenario();

    fprintf(stderr,
            "kev-p4 UI emulator: %dx%d RGB888, DIRECT %d buffers, %s\n",
            DISPLAY_H_RES, DISPLAY_V_RES, 2,
            s_headless ? "headless" : "SDL2");

    const int64_t t_start = esp_timer_get_time();
    int64_t t_report = t_start;
    int64_t t_frame = t_start;
    unsigned report_frames = 0;
    bool running = true;

    while (running) {
        /* ---- input ---- */
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_QUIT:
                running = false;
                break;
            case SDL_KEYDOWN:
                if (ev.key.repeat == 0) {
                    handle_key(ev.key.keysym.sym);
                }
                break;
            case SDL_MOUSEBUTTONDOWN:
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    host_touch_set(true, ev.button.x, ev.button.y);
                }
                break;
            case SDL_MOUSEBUTTONUP:
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    host_touch_set(false, ev.button.x, ev.button.y);
                }
                break;
            case SDL_MOUSEMOTION:
                if (ev.motion.state & SDL_BUTTON_LMASK) {
                    host_touch_set(true, ev.motion.x, ev.motion.y);
                } else {
                    host_touch_set(false, ev.motion.x, ev.motion.y);
                }
                break;
            case SDL_WINDOWEVENT:
                if (ev.window.event == SDL_WINDOWEVENT_LEAVE) {
                    host_touch_set(false, 0, 0);
                }
                break;
            default:
                break;
            }
        }

        /* ---- webcam frame (host-only camera source) ----
         * Poll every iteration so the V4L2 queue keeps draining. Convert
         * every frame so motion detection sees the feed even when the
         * Camera screen is not visible; only push to the UI when it is. */
        const bool cam_visible = strcmp(ui_screen_current(), "camera") == 0;
        const uint8_t *cam_rgb = NULL;
        int cam_w = 0, cam_h = 0;
        if (camera_host_poll(true, &cam_rgb, &cam_w, &cam_h)) {
            if (!s_face) {
                int mgw = 0, mgh = 0;
                const uint8_t *mg = camera_host_motion_grid(&mgw, &mgh);
                if (mg != NULL) {
                    motion_feed_gray(mg, mgw, mgh, cam_w, cam_h,
                                     (uint32_t)(esp_timer_get_time() / 1000));
                }
            }
            if (cam_visible) {
                ui_camera_frame(cam_rgb, cam_w, cam_h);
            }
        }
        if (s_face) {
            face_sim_tick((uint32_t)(esp_timer_get_time() / 1000));
        }

        /* ---- LVGL + compositor (mirrors lvgl_app.c's task loop) ---- */
        if (!host_lvgl_suspended()) {
            const unsigned before = s_lvgl_flips;
            lv_timer_handler();

            if (s_lvgl_flips == before && comp_active()) {
                /* no LVGL pass ran: the compositor owns this frame */
                if (!comp_pristine_ready()) {
                    if (s_have_commit) {
                        comp_pristine_capture(s_scanned);
                    }
                } else if (comp_pending()) {
                    uint8_t *back = s_scanned == s_fbs[0] ? s_fbs[1] : s_fbs[0];
                    comp_composite(back, back == s_fbs[0] ? 0 : 1);
                    host_present(back);
                }
            }
        } else {
            /* DARK: the panel keeps scanning the last frame; re-present
             * it so the simulated backlight fade is visible */
            if (!s_headless) {
                host_present(s_scanned);
            }
        }

        /* ---- 1 Hz report ---- */
        const int64_t now = esp_timer_get_time();
        report_frames++;
        if (now - t_report >= 1000000) {
            const double secs = (double)(now - t_report) / 1e6;
            const int fps = (int)(report_frames / secs);
            if (!s_headless) {
                char title[128];
                snprintf(title, sizeof(title),
                         "kev-p4 UI emulator | %dx%d | %d fps | backlight %u",
                         DISPLAY_H_RES, DISPLAY_V_RES, fps,
                         (unsigned)panel_backlight_get());
                SDL_SetWindowTitle(s_win, title);
            } else {
                fprintf(stderr, "emu: %d fps\n", fps);
            }
            t_report = now;
            report_frames = 0;
        }
        if (s_seconds > 0.0 &&
            (double)(now - t_start) / 1e6 >= s_seconds) {
            running = false;
        }

        /* scripted wake (headless Zzz-residue check) */
        if (s_wake_at >= 0.0 && !s_woken &&
            (double)(now - t_start) / 1e6 >= s_wake_at) {
            s_woken = true;
            s_sleeping = false;
            s_tired = false;
            lvgl_suspend(false);
            panel_backlight_fade(255, 8);
            ui_eyes_sleep(false);
            ui_eyes_tired(false);
            ui_home_strobe(true);
        }

        /* scripted round-trip (headless return-home check) */
        if (s_home_at >= 0.0 && !s_homed &&
            (double)(now - t_start) / 1e6 >= s_home_at) {
            s_homed = true;
            ui_go_home();
        }

        /* scripted tab switch on a quiet screen (stale-buffer check) */
        if (s_open_at >= 0.0 && !s_opened_at &&
            (double)(now - t_start) / 1e6 >= s_open_at) {
            s_opened_at = true;
            ui_app_open_index(s_open_at_idx);
        }

        /* ---- pace to ~60 Hz (the target's flip rate) ---- */
        const int64_t elapsed = esp_timer_get_time() - t_frame;
        const int64_t budget = 16667;
        if (elapsed < budget) {
            const int64_t us = budget - elapsed;
            struct timespec ts = {
                .tv_sec = (time_t)(us / 1000000),
                .tv_nsec = (long)(us % 1000000) * 1000L,
            };
            nanosleep(&ts, NULL);
        }
        t_frame = esp_timer_get_time();
    }

    if (s_shot) {
        save_bmp(s_shot, s_scanned);
    }
    camera_host_close();
    if (!s_headless) {
        SDL_DestroyTexture(s_tex);
        SDL_DestroyRenderer(s_ren);
        SDL_DestroyWindow(s_win);
    }
    SDL_Quit();
    return 0;
}
