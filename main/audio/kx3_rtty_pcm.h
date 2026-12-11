#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 48 kHz stereo AFSK. The character source supplies ITA2 codes, or -1 to
 * finish. A block is shorter than one character at every supported speed. */
#define KX3_RTTY_BLOCK 480
typedef struct {
    double frames_per_bit, boundary;
    float phase, mark_step, space_step, step;
    uint32_t frame;
    int code, symbol;
    bool tail, done;
} kx3_rtty_pcm_t;

bool kx3_rtty_pcm_init(kx3_rtty_pcm_t *pcm, float baud, float mark_hz, float space_hz);
size_t kx3_rtty_pcm_render(kx3_rtty_pcm_t *pcm, int (*next_code)(void *), void *ctx,
                           int16_t *stereo, size_t capacity, int *completed_code);
