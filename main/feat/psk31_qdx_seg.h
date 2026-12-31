// PSK31/63 for a QDX. Pure C, no ESP-IDF. Host test: test/psk31_qdx_seg_harness.c
//
// A QDX turns audio into ONE constant-amplitude RF carrier: it measures the
// audio frequency and sets its synthesiser to it, and uses the audio level only
// to key. Amplitude shaping (the nulls of normal PSK31) keys it off, and phase
// is lost. So each phase reversal is sent as a short upward FREQUENCY PULSE
// whose area is half a cycle (180 degrees), in the middle of the symbol, where
// the normal signal has its null. Every reversal steps the same way (+pi);
// alternating the sign decoded worse in the host model.
//
// HYPOTHESIS, host model only (test/psk31_qdx_seg_harness.c, 2026-12-19): our
// decoder reads this through a model of the QDX's zero-crossing measurement.
// Not yet proven on a QDX. Si5351 retune pops and the TX shift threshold are
// not modelled.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "psk31_tx_core.h"

#define PSK31_QDX_RATE_HZ      48000
#define PSK31_QDX_SLICES       10      // segments per reversal pulse
// Pulse width in samples: 20 ms (PSK31), 2.5 ms (PSK63). Host model: PSK31
// reads at the QDX default measurement window up to 24 ms; PSK63 only at
// 2.5 ms or less. 20 ms instead of 10 ms (Test 35) cuts the power beyond
// +-100 Hz from -21 dBc to -43 dBc in the host model (2026-12-20).
#define PSK31_QDX_PULSE_31     960
#define PSK31_QDX_PULSE_63     120
// Peak audio frequency above the carrier during a pulse: (pi/4)/width.
#define PSK31_QDX_PEAK_31_HZ   40
#define PSK31_QDX_PEAK_63_HZ   320

typedef struct {
    psk31_txc_t *core;
    float    tone_hz;
    int      idle_max;
    int      pulse;                 // pulse width, samples
    int      stage;                 // 0 = fetch a symbol, 1 pre, 2..11 slices, 12 post
    int      pre, post;             // samples before / after the pulse
    int      sps;
    bool     reversal;
    uint64_t samples;               // handed out so far
    uint64_t max_samples;
} psk31_qdx_seg_t;

void psk31_qdx_seg_init(psk31_qdx_seg_t *g, psk31_txc_t *core, float tone_hz,
                        int idle_max, uint32_t max_seconds);
// Next segment: false = the over is complete.
bool psk31_qdx_seg_next(psk31_qdx_seg_t *g, psk31_txc_char_cb_t cb, void *user,
                        float *hz, uint32_t *samples);
int  psk31_qdx_peak_hz(bool fast);
