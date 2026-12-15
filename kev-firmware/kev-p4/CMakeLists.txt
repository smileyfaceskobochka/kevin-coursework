# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

# Auto-select the ESP32-P4 silicon-revision profile (v3.x by default; override
# with SDKCONFIG_DEFAULTS for v1.x engineering samples).
include(config/esp32p4_local_defaults.cmake OPTIONAL)

# Shared P4 <-> S3 link protocol component. The Docker compose file mounts
# kev-firmware/components at /kev-components (only the project dir is
# bind-mounted); a native IDF build finds it next to the project.
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../components/s3_proto/CMakeLists.txt")
    set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components")
else()
    set(EXTRA_COMPONENT_DIRS "/kev-components")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(kev-p4)
