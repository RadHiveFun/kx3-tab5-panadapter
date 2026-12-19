#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// Caller holds the playback claim until this returns. Short fill ends the over.
typedef struct {
    uint32_t dial, lo, hi;
    char ssb;
    const volatile bool *stop;
    bool (*on_page)(void);
    int (*fill)(float *out, int frames);
    volatile int *seconds;
} kx3_media_t;
void kx3_media_run(const kx3_media_t *m, char *err, size_t cap);
