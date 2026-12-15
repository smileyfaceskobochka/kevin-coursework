/* Emulator stub for the P4 <-> S3 link: the host UI has no S3 attached. */
#pragma once

#include <stdbool.h>

static inline bool s3_link_connected(void)
{
    return false;
}
