idf_component_register(SRCS "head.c" "face_track.c" "face_ppa.c" "face_task.c" "face_dl.cpp"
                            "settings.c" "settings_nvs.c"
                            "mic.c" "mic_vad.c"
                            "main.c" "panel.c" "display.c" "render.c" "lvgl_app.c" "bench.c" "touch.c" "comp.c" "cam.c" "motion.c" "motion_ppa.c" "lp_link.c"
                            "s3_link.c" "wheel_cmd.c"
                            "net.c" "robot_link.c" "rtsp_stream.c"
                            "ui/app.c" "ui/ui_theme.c" "ui/ui_icons.c" "ui/ui_slider.c"
                            "ui/fonts/ui_font_icons_24.c" "ui/fonts/ui_font_icons_filled_24.c"
                            "ui/screens/home.c"
                            "ui/screens/eyes.c" "ui/screens/sleep.c"
                            "ui/face_ui.c"
                            "ui/screens/tabs.c" "ui/screens/menus.c"
                            "ui/screens/camera.c"
                            "ui/screens/settings.c"
                            "ui/screens/sound.c"
                            "ui/screens/system.c"
                    INCLUDE_DIRS "." "ui" "ui/screens")

# LP-core peripheral controller: sole owner of the panel I2C bus (touch,
# ATtiny88 power/backlight, OV5647 SCCB, ES8311 codec). One module per
# peripheral under lp/periph/. Generates ulp_periph.h/.ld/.bin; HP sources
# access the shared mailbox through the generated header (see lp_periph.h).
ulp_embed_binary(ulp_periph
    "lp/lp_controller.c;lp/lp_bus.c;lp/periph/attiny.c;lp/periph/touch.c;lp/periph/camera.c;lp/periph/audio.c"
    "panel.c;lp_link.c;touch.c;cam.c;lp_periph.h")

# The perf monitor label refreshes every 300 ms by default; each refresh
# lands after the refr timer has already run in that handler call and
# costs a whole extra refr pass + frame (second flip waits for the next
# boundary) - visible as a periodic FPS dip. Refresh once per second.
idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
target_compile_definitions(${lvgl_lib} PRIVATE LV_SYSMON_REFR_PERIOD_DEF=1000)
