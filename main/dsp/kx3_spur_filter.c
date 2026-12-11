#include "kx3_spur_filter.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>

static atomic_bool s_enabled = false;
static atomic_uint s_epoch = 0;
void kx3_spur_set_enabled(bool enabled) { atomic_store(&s_enabled, enabled); }
bool kx3_spur_enabled(void) { return atomic_load(&s_enabled); }
void kx3_spur_source_reset(void) { atomic_fetch_add(&s_epoch, 1); }
uint32_t kx3_spur_source_epoch(void) { return atomic_load(&s_epoch); }

void kx3_spur_reset(kx3_spur_filter_t *f) { memset(f, 0, sizeof(*f)); }

/* Trapezoidal SVF, Andrew Simper: cytomic.com/files/dsp/SvfLinearTrapOptimised2.pdf.
 * Coefficient design uses double; all sample processing uses float32.
 * Bench evidence: uac_capture/bringup/2026-11-08/spur-filter-offline/.
 */
static void design(kx3_spur_filter_t *f)
{
    const double pi = 3.14159265358979323846;
    for (unsigned n = 0; n < KX3_SPUR_SECTIONS; ++n) {
        const double g = tan(pi * (2*n+1) / 1024.0);
        const double k = tan(pi * 2.0 / KX3_SPUR_RATE) * (1+g*g) / g;
        const double a1 = 1 / (1+g*(g+k));
        f->section[n].a1 = (float)a1;
        f->section[n].a2 = (float)(g*a1);
        f->section[n].a3 = (float)(g*g*a1);
        f->section[n].k = (float)k;
    }
    f->designed = true;
}

void kx3_spur_prepare(kx3_spur_filter_t *f, bool enabled, uint32_t epoch)
{
    if (f->epoch != epoch) {
        kx3_spur_reset(f);
        f->epoch = epoch;
    }
    f->wanted = enabled;
    if (enabled && !f->designed) design(f);
}

bool kx3_spur_fractional(const kx3_spur_filter_t *f)
{
    return f->wanted || f->wet > 0;
}

void kx3_spur_pair(kx3_spur_filter_t *f, float *i, float *q)
{
    if (!f->wanted && f->wet == 0) {
        f->primed = false;
        return;  // OFF is exact passthrough; no filter arithmetic.
    }
    if (!f->primed) {
        f->origin[0] = *i; f->origin[1] = *q;
        for (unsigned n=0; n<KX3_SPUR_SECTIONS; ++n) {
            memset(f->section[n].ic1, 0, sizeof(f->section[n].ic1));
            memset(f->section[n].ic2, 0, sizeof(f->section[n].ic2));
        }
        f->warmup = KX3_SPUR_RATE; // settle 1 s while still passing original samples
        f->primed = true;
    }
    if (f->warmup) --f->warmup;
    else if (f->wanted) f->wet = fminf(1, f->wet + 1.0f/2400); // 50 ms fade
    if (!f->wanted) f->wet = fmaxf(0, f->wet - 1.0f/2400);
    float in[2] = {*i, *q};
    for (unsigned ch=0; ch<2; ++ch) {
        float x = in[ch] - f->origin[ch];
        for (unsigned n=0; n<KX3_SPUR_SECTIONS; ++n) {
            kx3_spur_section_t *b = &f->section[n];
            float v3 = x - b->ic2[ch];
            float v1 = b->a1*b->ic1[ch] + b->a2*v3;
            float v2 = b->ic2[ch] + b->a2*b->ic1[ch] + b->a3*v3;
            b->ic1[ch] = 2*v1-b->ic1[ch];
            b->ic2[ch] = 2*v2-b->ic2[ch];
            x -= b->k*v1;
        }
        float out = in[ch] + f->wet*(x+f->origin[ch]-in[ch]);
        if (ch == 0) *i = out; else *q = out;
    }
}

void kx3_spur_process_i16(kx3_spur_filter_t *f, const int16_t *input,
                         float *output, size_t pairs)
{
    for (size_t n=0; n<pairs; ++n) {
        float i = input[2*n], q = input[2*n+1];
        kx3_spur_pair(f, &i, &q);
        output[2*n] = i; output[2*n+1] = q;
    }
}
