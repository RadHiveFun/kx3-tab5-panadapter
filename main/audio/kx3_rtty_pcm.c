#include "kx3_rtty_pcm.h"
#include <math.h>

#define RATE 48000
#define TAU 6.2831853071795864769f

bool kx3_rtty_pcm_init(kx3_rtty_pcm_t *p, float baud, float mark, float space)
{
    if (!p || !(baud >= 20 && baud <= 300) ||
        !(mark >= 400 && mark <= 2700) || !(space >= 400 && space <= 2700) ||
        mark == space) return false;
    *p = (kx3_rtty_pcm_t){
        .frames_per_bit = RATE / (double)baud, .boundary = RATE / 2,
        .mark_step = TAU * mark / RATE, .space_step = TAU * space / RATE,
        .step = TAU * mark / RATE, .symbol = -1,
    };
    return true;
}

size_t kx3_rtty_pcm_render(kx3_rtty_pcm_t *p, int (*next_code)(void *), void *ctx,
                           int16_t *stereo, size_t capacity, int *completed)
{
    *completed = -1;
    size_t n = 0;
    while (!p->done && n < capacity && n < KX3_RTTY_BLOCK) {
        if (p->frame >= (uint32_t)(p->boundary + 0.5)) {
            if (p->tail) { p->done = true; break; }
            if (p->symbol < 0 || p->symbol == 6) {
                if (p->symbol == 6) *completed = p->code;
                p->code = next_code(ctx);
                if (p->code < 0) {
                    p->tail = true;
                    p->boundary += RATE / 5;
                    p->step = p->mark_step;
                    continue;
                }
                p->symbol = 0;
            } else {
                ++p->symbol;
            }
            /* One start bit, five data bits LSB first and 1.5 stop bits.
             * The fractional boundary is carried across the entire over. */
            bool mark = p->symbol == 6 ||
                        (p->symbol > 0 && ((p->code >> (p->symbol - 1)) & 1));
            p->step = mark ? p->mark_step : p->space_step;
            p->boundary += (p->symbol == 6 ? 1.5 : 1.0) * p->frames_per_bit;
        }
        float gain = 1.0f;
        if (p->frame < 240) gain = p->frame / 240.0f;
        if (p->tail && p->boundary - p->frame < 240)
            gain = (float)(p->boundary - p->frame) / 240.0f;
        int16_t sample = (int16_t)lrintf(28672.0f * gain * sinf(p->phase));
        stereo[2*n] = stereo[2*n+1] = sample;
        p->phase += p->step;
        if (p->phase >= TAU) p->phase -= TAU;
        ++p->frame;
        ++n;
    }
    return n;
}
