#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Streaming implementation of the canonical FT8/FT4 GFSK waveform and WSPR
 * continuous-phase FSK waveforms for WSPR and JS8. The caller owns the GFSK
 * pulse workspace; rectangular FSK needs none. Runtime uses 48 kHz. */
typedef enum {
    KX3_TX_PCM_FT8 = 0,
    KX3_TX_PCM_FT4 = 1,
    KX3_TX_PCM_WSPR = 2,
    KX3_TX_PCM_JS8 = 3,
    KX3_TX_PCM_JS8_FAST = 4,
    KX3_TX_PCM_JS8_TURBO = 5,
    KX3_TX_PCM_JS8_SLOW = 6,
} kx3_tx_pcm_protocol_t;

typedef struct {
    const uint8_t *tones;
    size_t tone_count;
    uint32_t sample_rate;
    uint32_t samples_per_symbol;
    uint32_t total_frames;
    uint32_t frame_index;
    uint32_t ramp_frames;
    kx3_tx_pcm_protocol_t protocol;
    uint8_t max_tone;
    float base_hz;
    float amplitude;
    float phase;
    float phase_base_step;
    float phase_tone_step;
    uint32_t phase_word;       /* JS8 DDS: no accumulated float phase error */
    uint32_t phase_word_step;
    float *pulse;
    size_t pulse_len;
} kx3_tx_pcm_t;

size_t kx3_tx_pcm_workspace_floats(kx3_tx_pcm_protocol_t protocol,
                                   uint32_t sample_rate);

bool kx3_tx_pcm_init(kx3_tx_pcm_t *ctx,
                     kx3_tx_pcm_protocol_t protocol,
                     const uint8_t *tones,
                     size_t tone_count,
                     float base_hz,
                     float amplitude,
                     uint32_t sample_rate,
                     float *pulse_workspace,
                     size_t pulse_workspace_floats);

/* Render up to max_frames interleaved stereo int16 frames.  Both channels
 * carry the same sample.  Returns zero only when finished or on bad input. */
size_t kx3_tx_pcm_render(kx3_tx_pcm_t *ctx, int16_t *stereo,
                         size_t max_frames);

static inline bool kx3_tx_pcm_done(const kx3_tx_pcm_t *ctx)
{
    return !ctx || ctx->frame_index >= ctx->total_frames;
}

#ifdef __cplusplus
}
#endif
