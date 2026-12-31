#pragma once
/* ssb_image.h - upper sideband only, for the FT8/FT4/JS8/WSPR capture.
 *
 * The capture mixes the +12 kHz IF to DC and decimates to 12 kHz. It kept only
 * the REAL part, so everything 0-3 kHz BELOW the dial folded onto the wanted
 * audio: 0 dB of image rejection. Noise from both sides added, about 3 dB of
 * sensitivity, and any signal below the dial became QRM. Found 2026-12-27:
 * WSPR on 40 m, same four cycles, wsprd made 6 decodes from a direct I/Q
 * recording and 2 from this capture. rx_audio.c had the same fault in the
 * listening path and was fixed there; the capture was missed.
 *
 * Phasing method: usb = I(delayed) - Hilbert(Q). Pure C with no ESP headers so
 * test/ssb_image_harness.c links THIS code.
 *
 * 127 taps at 12 kHz: 60 dB or better from 300 Hz up. The taps are
 * antisymmetric and every second one is zero, so it costs 32 multiplies per
 * output sample. The output is 63 samples (5.25 ms) late, far below what any
 * of these decoders resolve in DT. */
#include <math.h>
#include <string.h>

#define SSB_IMG_N    127
#define SSB_IMG_MID  (SSB_IMG_N / 2)
#define SSB_IMG_K    ((SSB_IMG_MID + 1) / 2)     /* non-zero taps on one side */

typedef struct {
    float tap[SSB_IMG_K];          /* tap[j] is for offsets +-(2j+1) */
    float i_hist[SSB_IMG_N];
    float q_hist[SSB_IMG_N];
    int   pos;                     /* next write */
} ssb_image_t;

static inline void ssb_image_reset(ssb_image_t *s)
{
    const float pi = 3.14159265358979f;
    memset(s, 0, sizeof(*s));
    for (int j = 0; j < SSB_IMG_K; j++) {
        const int k = 2 * j + 1;
        const float w = 0.54f + 0.46f * cosf(pi * (float)k / (float)SSB_IMG_MID);
        s->tap[j] = w * 2.0f / (pi * (float)k);
    }
}

/* n samples of I and Q in, n samples of upper-sideband audio out, written over
 * i[]. A tone keeps the level the old real-part-only path gave it. */
static inline void ssb_image_process(ssb_image_t *s, float *i, const float *q, int n)
{
    for (int x = 0; x < n; x++) {
        s->i_hist[s->pos] = i[x];
        s->q_hist[s->pos] = q[x];
        if (++s->pos == SSB_IMG_N) s->pos = 0;          /* pos = oldest sample */
        int mid = s->pos + SSB_IMG_MID;
        if (mid >= SSB_IMG_N) mid -= SSB_IMG_N;
        float h = 0.0f;
        int newer = mid + 1, older = mid - 1;
        for (int j = 0; j < SSB_IMG_K; j++) {
            if (newer >= SSB_IMG_N) newer -= SSB_IMG_N;
            if (older < 0)          older += SSB_IMG_N;
            h += s->tap[j] * (s->q_hist[older] - s->q_hist[newer]);
            newer += 2;
            older -= 2;
        }
        i[x] = 0.5f * (s->i_hist[mid] - h);
    }
}
