/* See CMakeLists.txt: this file exists only so the component has a source and
 * can declare its dependency on esp_driver_jpeg. */
#include "driver/jpeg_encode.h"

void kev_p4_jpeg_support_anchor(void)
{
    /* Reference a real symbol so the linker keeps esp_driver_jpeg linked. */
    (void)&jpeg_new_encoder_engine;
}
