#include "kx3_tx_pcm.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define GFSK_K 5.336446f /* pi * sqrt(2 / log(2)) */

static bool rectangular_fsk(kx3_tx_pcm_protocol_t protocol)
{
    return protocol >= KX3_TX_PCM_WSPR && protocol <= KX3_TX_PCM_JS8_SLOW;
}

static bool valid_protocol(kx3_tx_pcm_protocol_t protocol)
{
    return protocol >= KX3_TX_PCM_FT8 && protocol <= KX3_TX_PCM_JS8_SLOW;
}

static void protocol_params(kx3_tx_pcm_protocol_t protocol,
                            float *symbol_period, float *symbol_bt,
                            uint8_t *max_tone)
{
    if (protocol == KX3_TX_PCM_WSPR) {
        /* WSPR defines 8192 samples/symbol at 12 kHz. This becomes exactly
         * 32768 frames/symbol at the bridge's 48 kHz rate. */
        *symbol_period = 8192.0f / 12000.0f;
        *symbol_bt = 0.0f;
        *max_tone = 3;
    } else if (protocol >= KX3_TX_PCM_JS8 && protocol <= KX3_TX_PCM_JS8_SLOW) {
        /* JS8Call Modulator.cpp / genjs8refsig.f90: rectangular, continuous
         * phase 8-FSK, not FT8 GFSK. NSPS at 12 kHz: 1920/1200/600/3840.
         * https://github.com/js8call/js8call/blob/main/Modulator.cpp */
        *symbol_period = protocol == KX3_TX_PCM_JS8_FAST ? 0.100f :
                         protocol == KX3_TX_PCM_JS8_TURBO ? 0.050f :
                         protocol == KX3_TX_PCM_JS8_SLOW ? 0.320f : 0.160f;
        *symbol_bt = 0.0f;
        *max_tone = 7;
    } else if (protocol == KX3_TX_PCM_FT4) {
        *symbol_period = 0.048f;
        *symbol_bt = 1.0f;
        *max_tone = 3;
    } else {
        *symbol_period = 0.160f;
        *symbol_bt = 2.0f;
        *max_tone = 7;
    }
}

size_t kx3_tx_pcm_workspace_floats(kx3_tx_pcm_protocol_t protocol,
                                   uint32_t sample_rate)
{
    float period, bt;
    uint8_t max_tone;
    if (sample_rate == 0 || !valid_protocol(protocol)) return 0;
    if (rectangular_fsk(protocol)) return 0;
    protocol_params(protocol, &period, &bt, &max_tone);
    (void)bt;
    (void)max_tone;
    uint32_t n = (uint32_t)(0.5f + (float)sample_rate * period);
    return n ? (size_t)3U * n : 0;
}

bool kx3_tx_pcm_init(kx3_tx_pcm_t *ctx,
                     kx3_tx_pcm_protocol_t protocol,
                     const uint8_t *tones,
                     size_t tone_count,
                     float base_hz,
                     float amplitude,
                     uint32_t sample_rate,
                     float *pulse_workspace,
                     size_t pulse_workspace_floats)
{
    if (!ctx || !tones || tone_count == 0 ||
        sample_rate == 0 || !isfinite(amplitude) || !isfinite(base_hz) ||
        amplitude < 0.0f || amplitude > 32767.0f ||
        !valid_protocol(protocol)) return false;

    float period, bt;
    uint8_t max_tone;
    protocol_params(protocol, &period, &bt, &max_tone);
    uint32_t n = (uint32_t)(0.5f + (float)sample_rate * period);
    const bool rectangular = rectangular_fsk(protocol);
    size_t need = rectangular ? 0 : (size_t)3U * n;
    if (n == 0 || (!rectangular && (!pulse_workspace || pulse_workspace_floats < need)) ||
        tone_count > UINT32_MAX / n) return false;

    const float spacing = 1.0f / period;
    if (base_hz <= 0.0f || base_hz + max_tone * spacing >= sample_rate * 0.5f)
        return false;
    for (size_t i = 0; i < tone_count; ++i) {
        if (tones[i] > max_tone) return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->protocol = protocol;
    ctx->tones = tones;
    ctx->tone_count = tone_count;
    ctx->sample_rate = sample_rate;
    ctx->samples_per_symbol = n;
    ctx->total_frames = (uint32_t)tone_count * n;
    ctx->max_tone = max_tone;
    ctx->base_hz = base_hz;
    ctx->amplitude = amplitude;
    /* Keep the canonical one-eighth-symbol FT8/FT4 envelope. WSPR instead
     * uses a short 5 ms burst envelope, rather than attenuating 85 ms of its
     * first and last 683 ms symbols. */
    /* JS8 adds a 5 ms raised-cosine edge envelope to avoid clicks. Symbol
     * phase/frequency follows the reference throughout the frame. */
    ctx->ramp_frames = rectangular ? (sample_rate / 200U) : (n / 8U);
    ctx->phase_base_step = 2.0f * (float)M_PI * base_hz / sample_rate;
    ctx->phase_tone_step = 2.0f * (float)M_PI / n;
    ctx->pulse = pulse_workspace;
    ctx->pulse_len = need;

    for (size_t i = 0; i < need; ++i) {
        float t = (float)i / n - 1.5f;
        float a = GFSK_K * bt * (t + 0.5f);
        float b = GFSK_K * bt * (t - 0.5f);
        pulse_workspace[i] = (erff(a) - erff(b)) * 0.5f;
    }
    return true;
}

static float phase_increment(const kx3_tx_pcm_t *ctx, uint32_t frame)
{
    const uint32_t n = ctx->samples_per_symbol;
    if (rectangular_fsk(ctx->protocol)) {
        /* Rectangular 4-FSK with continuous phase. At 48 kHz, one tone step
         * is exactly 48000/32768 = 1.46484375 Hz. */
        return ctx->phase_base_step +
               ctx->phase_tone_step * ctx->tones[frame / n];
    }
    const uint32_t dphi_index = frame + n;
    const int centre = (int)(dphi_index / n);
    float step = ctx->phase_base_step;

    /* A three-symbol pulse means only these three encoded symbols can
     * contribute to this sample. This is algebraically identical to
     * ft8_lib/demo/gen_ft8.c's full dphi[] convolution. */
    for (int sym = centre - 2; sym <= centre; ++sym) {
        if (sym < 0 || (size_t)sym >= ctx->tone_count) continue;
        uint32_t j = dphi_index - (uint32_t)sym * n;
        if (j < 3U * n)
            step += ctx->phase_tone_step * ctx->tones[sym] * ctx->pulse[j];
    }

    /* Extend the first and last symbols, exactly as the reference generator
     * does, so the instantaneous frequency starts and ends on a valid tone. */
    if (dphi_index < 2U * n)
        step += ctx->phase_tone_step * ctx->tones[0] *
                ctx->pulse[dphi_index + n];
    uint32_t real_end = (uint32_t)ctx->tone_count * n;
    if (dphi_index >= real_end && dphi_index < real_end + 2U * n)
        step += ctx->phase_tone_step * ctx->tones[ctx->tone_count - 1] *
                ctx->pulse[dphi_index - real_end];
    return step;
}

size_t kx3_tx_pcm_render(kx3_tx_pcm_t *ctx, int16_t *stereo,
                         size_t max_frames)
{
    if (!ctx || !stereo || max_frames == 0 ||
        (!rectangular_fsk(ctx->protocol) && !ctx->pulse) ||
        ctx->frame_index >= ctx->total_frames) return 0;

    uint32_t remain = ctx->total_frames - ctx->frame_index;
    size_t count = max_frames < remain ? max_frames : remain;
    uint32_t ramp = ctx->ramp_frames;

    for (size_t i = 0; i < count; ++i) {
        uint32_t frame = ctx->frame_index;
        float env = 1.0f;
        if (ramp && frame < ramp) {
            env = (1.0f - cosf((float)M_PI * frame / ramp)) * 0.5f;
        } else if (ramp && frame >= ctx->total_frames - ramp) {
            uint32_t from_end = ctx->total_frames - 1U - frame;
            env = (1.0f - cosf((float)M_PI * from_end / ramp)) * 0.5f;
        }

        const bool js8 = ctx->protocol >= KX3_TX_PCM_JS8;
        if (js8 && frame % ctx->samples_per_symbol == 0) {
            double hz = ctx->base_hz +
                ctx->tones[frame / ctx->samples_per_symbol] *
                (double)ctx->sample_rate / ctx->samples_per_symbol;
            ctx->phase_word_step = (uint32_t)llround(hz * 4294967296.0 / ctx->sample_rate);
        }
        float phase = js8 ? (float)((double)ctx->phase_word *
                                    (2.0 * M_PI / 4294967296.0)) : ctx->phase;
        float value = sinf(phase) * ctx->amplitude * env;
        long rounded = lroundf(value);
        if (rounded > 32767) rounded = 32767;
        if (rounded < -32768) rounded = -32768;
        stereo[2U * i] = (int16_t)rounded;
        stereo[2U * i + 1U] = (int16_t)rounded;

        if (js8) {
            ctx->phase_word += ctx->phase_word_step;
        } else {
            ctx->phase += phase_increment(ctx, frame);
            if (ctx->phase >= 2.0f * (float)M_PI)
                ctx->phase = fmodf(ctx->phase, 2.0f * (float)M_PI);
        }
        ctx->frame_index++;
    }
    return count;
}
