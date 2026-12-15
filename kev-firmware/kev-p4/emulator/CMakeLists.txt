cmake_minimum_required(VERSION 3.16)
project(kev_ui_emulator C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(PROJECT_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(LVGL_DIR ${PROJECT_ROOT}/managed_components/lvgl__lvgl)

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)

# ---- LVGL 9.6 (the exact component the firmware uses) -------------------
set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h"
    CACHE PATH "emulator lv_conf.h" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG OFF CACHE BOOL "" FORCE)
set(LV_BUILD_INSTALL OFF CACHE BOOL "" FORCE)
set(LV_USE_FIND_PACKAGE OFF CACHE BOOL "" FORCE)
set(LV_FETCH_DEPENDENCIES OFF CACHE BOOL "" FORCE)
add_subdirectory(${LVGL_DIR} ${CMAKE_BINARY_DIR}/lvgl)

# ---- firmware UI sources, compiled UNCHANGED ----------------------------
set(UI_SRC
    ${PROJECT_ROOT}/main/ui/app.c
    ${PROJECT_ROOT}/main/ui/ui_theme.c
    ${PROJECT_ROOT}/main/ui/ui_icons.c
    ${PROJECT_ROOT}/main/ui/ui_slider.c
    ${PROJECT_ROOT}/main/ui/fonts/ui_font_icons_24.c
    ${PROJECT_ROOT}/main/ui/fonts/ui_font_icons_filled_24.c
    ${PROJECT_ROOT}/main/ui/screens/home.c
    ${PROJECT_ROOT}/main/ui/screens/eyes.c
    ${PROJECT_ROOT}/main/ui/screens/sleep.c
    ${PROJECT_ROOT}/main/ui/screens/tabs.c
    ${PROJECT_ROOT}/main/ui/screens/menus.c
    ${PROJECT_ROOT}/main/ui/screens/camera.c
    ${PROJECT_ROOT}/main/ui/screens/settings.c
    ${PROJECT_ROOT}/main/ui/screens/sound.c
    ${PROJECT_ROOT}/main/ui/screens/system.c
    ${PROJECT_ROOT}/main/ui/face_ui.c
    ${PROJECT_ROOT}/main/motion.c
    ${PROJECT_ROOT}/main/face_track.c
    ${PROJECT_ROOT}/main/head.c
    ${PROJECT_ROOT}/main/settings.c
)

add_executable(kev-ui-emulator
    main.c
    camera_host.c
    face_sim.c
    settings_file.c
    host_port.c
    ${UI_SRC}
    ${PROJECT_ROOT}/main/comp.c
)

# the compositor keeps its single implementation; COMP_HOST swaps just the
# two PPA ops for the software backend (see main/comp.c)
target_compile_definitions(kev-ui-emulator PRIVATE COMP_HOST=1)

target_include_directories(kev-ui-emulator PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs        # IDF/panel/lvgl_app stubs first
    ${PROJECT_ROOT}/main                    # display_config.h, comp.h, touch.h
    ${PROJECT_ROOT}/main/ui                 # app.h, ui_theme.h, screens/*.h
    ${PROJECT_ROOT}/main/ui/screens
    ${LVGL_DIR}/src                         # lv_display_private.h parity
)

target_link_libraries(kev-ui-emulator PRIVATE
    lvgl
    PkgConfig::SDL2
    m
    pthread
)

target_compile_options(kev-ui-emulator PRIVATE
    -Wall -Wextra -Wno-unused-parameter
)
