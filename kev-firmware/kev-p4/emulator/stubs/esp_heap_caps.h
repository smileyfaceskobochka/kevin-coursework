/* Host replacement for the ESP-IDF heap capability allocator.
 *
 * The UI's PSRAM canvases (eye textures, Zzz overlay, halftone tile)
 * become ordinary aligned heap allocations of the same size, so the
 * memory behaviour (and any leak) is still observable in the
 * emulator. */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#define MALLOC_CAP_SPIRAM   (1u << 10)
#define MALLOC_CAP_INTERNAL (1u << 11)
#define MALLOC_CAP_8BIT     (1u << 2)

static inline void *heap_caps_malloc(size_t size, uint32_t caps)
{
    (void)caps;
    return malloc(size);
}

static inline void *heap_caps_calloc(size_t n, size_t size, uint32_t caps)
{
    (void)caps;
    return calloc(n, size);
}

static inline void *heap_caps_aligned_alloc(size_t align, size_t size,
                                            uint32_t caps)
{
    (void)caps;
    return aligned_alloc(align, size);
}

static inline void heap_caps_free(void *p)
{
    free(p);
}
