#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* KX3-only receive mitigation; independent of the upstream QMX spur map.
 * Five real notches at fs/1024 * {1,3,5,7,9}, fs=48000, 2 Hz 3 dB width.
 * Each consumer owns one state. Input/output use float PCM counts. Never
 * requantize the result before FFT/NCO/decoding: the spur is sub-LSB.
 */
#define KX3_SPUR_SECTIONS 5
#define KX3_SPUR_RATE 48000
typedef struct {
    float a1, a2, a3, k, ic1[2], ic2[2];
} kx3_spur_section_t;
typedef struct {
    kx3_spur_section_t section[KX3_SPUR_SECTIONS];
    float origin[2], wet;
    uint32_t epoch, warmup;
    bool designed, primed, wanted;
} kx3_spur_filter_t;

/* Thread-safe control; state itself belongs to its processing task only. */
void kx3_spur_set_enabled(bool enabled);
bool kx3_spur_enabled(void);
void kx3_spur_source_reset(void);
uint32_t kx3_spur_source_epoch(void);
void kx3_spur_reset(kx3_spur_filter_t *filter);
void kx3_spur_prepare(kx3_spur_filter_t *filter, bool enabled, uint32_t epoch);
bool kx3_spur_fractional(const kx3_spur_filter_t *filter);
void kx3_spur_pair(kx3_spur_filter_t *filter, float *i, float *q);
void kx3_spur_process_i16(kx3_spur_filter_t *filter, const int16_t *input,
                         float *output, size_t pairs);
