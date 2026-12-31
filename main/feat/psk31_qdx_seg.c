// See psk31_qdx_seg.h.
#include "psk31_qdx_seg.h"
#include <math.h>

#define SEG_PI 3.14159265358979

int psk31_qdx_peak_hz(bool fast) { return fast ? PSK31_QDX_PEAK_63_HZ : PSK31_QDX_PEAK_31_HZ; }

void psk31_qdx_seg_init(psk31_qdx_seg_t *g, psk31_txc_t *core, float tone_hz,
                        int idle_max, uint32_t max_seconds)
{
    g->core = core;
    g->tone_hz = tone_hz;
    g->idle_max = idle_max;
    g->pulse = core->fast ? PSK31_QDX_PULSE_63 : PSK31_QDX_PULSE_31;
    g->sps = core->sps;
    g->stage = 0;
    g->samples = 0;
    g->max_samples = (uint64_t)max_seconds * PSK31_QDX_RATE_HZ;
}

// Phase of a raised-cosine step of total pi, at position u in 0..1.
static double step_phase(double u) { return SEG_PI * (0.5 - 0.5 * cos(SEG_PI * u)); }

bool psk31_qdx_seg_next(psk31_qdx_seg_t *g, psk31_txc_char_cb_t cb, void *user,
                        float *hz, uint32_t *samples)
{
    if (g->stage == 0) {
        if (g->samples >= g->max_samples) return false;
        int r = psk31_txc_next(g->core, g->idle_max, cb, user);
        if (r < 0) return false;
        g->reversal = r == 1;
        if (!g->reversal) {                        // whole symbol at the carrier
            *hz = g->tone_hz;
            *samples = (uint32_t)g->sps;
            g->samples += *samples;
            return true;
        }
        g->pre = (g->sps - g->pulse) / 2;
        g->post = g->sps - g->pulse - g->pre;
        g->stage = 1;
    }
    if (g->stage == 1) {
        g->stage = 2;
        *hz = g->tone_hz;
        *samples = (uint32_t)g->pre;
    } else if (g->stage <= 1 + PSK31_QDX_SLICES) {
        const int i = g->stage - 2;
        const int sl = g->pulse / PSK31_QDX_SLICES;
        // Frequency that adds exactly the phase this slice owns.
        const double dphi = step_phase((double)(i + 1) / PSK31_QDX_SLICES)
                          - step_phase((double)i / PSK31_QDX_SLICES);
        *hz = (float)(g->tone_hz + dphi / (2.0 * SEG_PI) * PSK31_QDX_RATE_HZ / sl);
        *samples = (uint32_t)sl;
        g->stage++;
    } else {
        *hz = g->tone_hz;
        *samples = (uint32_t)g->post;
        g->stage = 0;
    }
    g->samples += *samples;
    return true;
}
