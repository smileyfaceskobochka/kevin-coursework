# Tiny shim whose only job is to pull the hardware JPEG driver
# (esp_driver_jpeg) into the build. The main component auto-depends on every
# component in the build, but nothing else here references the JPEG driver, so
# without this shim it would not be compiled in and the RTSP encoder would
# fail to link.
idf_component_register(SRCS "jpeg_support.c" INCLUDE_DIRS "." REQUIRES esp_driver_jpeg)
