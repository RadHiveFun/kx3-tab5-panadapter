// See cw_rx_core.h. PORTABLE - test/cw_rx_harness.c links this file.
//
// Method after OZ1JHM's CW Decoder 1.01 (Hjalmar Skovholm Hansen OZ1JHM) and
// JJ1LFO's M5Unified_CW_Decoder (Sho Ikeda, GPL-3.0); written fresh here.

#include "cw_rx_core.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---- level decision ------------------------------------------------------ */
#define THR_HI        0.60f   /* of (sig - noise) above noise: space -> mark */
#define THR_LO        0.40f   /* mark -> space (hysteresis) */
/* Squelch on the 20*log10(sig/noise) of the two level means, averaged over
 * ~2 s. MEASURED in test/cw_rx_harness.c, not reasoned: on pure noise the
 * two decision-directed means sit ~10.7 dB apart by construction (the mark
 * mean is the top of the Rayleigh spread, the space mean the bottom), so the
 * gate has to be ABOVE that; a -8 dB (2500 Hz) 20 WPM signal reads ~13.7,
 * -6 dB ~15. */
#define SQ_OPEN_DB    11.8f   /* noise alone, 600 s: mean 10.8, max 12.2-14.0 by seed - the timing gate (timing_coherent) is what holds noise off the screen */
#define SQ_CLOSE_DB   11.3f
#define SQ_AVG        0.0005f /* per ms, ~2 s. SYMMETRIC: a faster rise than
                               * fall biases the noise reading up (measured:
                               * mean 9.7 -> 11.3 dB, max 14.3) */
/* A strong signal should not wait 2 s - the first word of a fast CQ was lost.
 * A ~0.3 s average of the same measure opens the gate on its own above
 * SQ_FAST_DB, which noise does not reach. */
#define SQ_FAST       0.003f
#define SQ_FAST_DB    18.0f
/* Where the measure starts after init or a retune: just under where noise
 * sits (~10.8), so a real signal opens in ~0.8 s instead of climbing from 0
 * for ~3 s - which on a reply would be the callsign. */
#define SQ_START_DB   10.3f
#define SIG_ATTACK    0.05f   /* per ms, envelope above sig, in a mark */
#define SIG_RELEASE   0.01f
#define NOISE_DOWN    0.02f   /* per ms, in a space */
#define NOISE_UP      0.004f
#define SIG_FORGET_MS 3000u   /* a space this long: let sig drift to noise */
#define SIG_FORGET    0.0008f

/* ---- timing (ms = envelope samples) ------------------------------------- */
#define DIT_MIN       20.0f   /* 60 WPM */
#define DIT_MAX      240.0f   /*  5 WPM */
#define EL_ALPHA      0.20f   /* cluster mean update per element */
#define GAP_ALPHA     0.08f   /* intra-character gap pulls dit too */
#define LONG_MARK     8.0f    /* x dah: a carrier, not Morse */

/* ---- AFC ------------------------------------------------------------------ */
#define AFC_STEP_MAX  10.0f   /* Hz per mark at most (15 + gain 0.3 lost a whole
                               * word at 60 Hz off in the harness - overshoot) */
/* No signal: drift back toward the dial (0 Hz) over ~5 s, so the next
 * station - which the operator tunes onto the dial line - starts there and
 * not wherever the last one, or the noise, left the AFC. Applied every
 * AFC_DECAY_EVERY ms (set_afc() costs a sin/cos). */
#define AFC_DECAY_EVERY 50u
#define AFC_DECAY       0.01f /* per AFC_DECAY_EVERY: 1 - 0.99^100 = 63 % in 5 s */
/* Speed recovery, same cadence: after RECOVER_MS with no Morse-like keying,
 * dit/dah drift to the 20 WPM start (1 - 0.98^50 = 63 % in 2.5 s). */
#define RECOVER_MS      4000u
#define RECOVER_RATE    0.02f
#define DIT_START       60.0f

void cw_rx_reset_level(cw_rx_t *d)
{
    d->primed = false;
    d->open = false;
    d->mark = false;
    d->pending = 0;
    d->run = 0;
    d->ncode = 0;
    d->overflow = false;
    d->char_done = true;
    d->word_done = true;
    d->afc_acc_re = d->afc_acc_im = 0.0f;
}

void cw_rx_resync(cw_rx_t *d)
{
    d->mark = false;
    d->pending = 0;
    d->run = 0;
    d->ncode = 0;
    d->overflow = false;
    d->char_done = true;
    d->word_done = true;
    d->afc_acc_re = d->afc_acc_im = 0.0f;
}

static void set_afc(cw_rx_t *d, float hz)
{
    if (hz >  CW_RX_AFC_MAX_HZ) hz =  CW_RX_AFC_MAX_HZ;
    if (hz < -CW_RX_AFC_MAX_HZ) hz = -CW_RX_AFC_MAX_HZ;
    d->afc_hz = hz;
    /* The mixer multiplies by e^(-j w t): a tone at +afc lands on 0 Hz. */
    float w = -2.0f * (float)M_PI * hz / (float)CW_RX_FS_IN;
    d->step_re = cosf(w);
    d->step_im = sinf(w);
}

void cw_rx_init(cw_rx_t *d)
{
    memset(d, 0, sizeof(*d));
    /* Blackman-windowed sinc, unity DC gain. */
    const int M = CW_RX_TAPS - 1;
    const float fc = (float)CW_RX_BW_HZ / (float)CW_RX_FS_IN;
    float sum = 0.0f;
    for (int n = 0; n < CW_RX_TAPS; n++) {
        float m = (float)n - (float)M / 2.0f;
        float x = 2.0f * fc * m;
        float s = (m == 0.0f) ? 1.0f : sinf((float)M_PI * x) / ((float)M_PI * x);
        float w = 0.42f - 0.5f * cosf(2.0f * (float)M_PI * n / M)
                        + 0.08f * cosf(4.0f * (float)M_PI * n / M);
        d->coeff[n] = 2.0f * fc * s * w;
        sum += d->coeff[n];
    }
    for (int n = 0; n < CW_RX_TAPS; n++) d->coeff[n] /= sum;
    d->nco_re = 1.0f;
    d->nco_im = 0.0f;
    set_afc(d, 0.0f);
    d->dit = DIT_START;        /* 20 WPM until something is heard */
    d->dah = 3.0f * DIT_START;
    cw_rx_reset_level(d);
}

/* ---- Morse table --------------------------------------------------------- */
typedef struct { const char *code; const char *txt; } morse_t;
static const morse_t k_morse[] = {
    {".-", "A"}, {"-...", "B"}, {"-.-.", "C"}, {"-..", "D"}, {".", "E"},
    {"..-.", "F"}, {"--.", "G"}, {"....", "H"}, {"..", "I"}, {".---", "J"},
    {"-.-", "K"}, {".-..", "L"}, {"--", "M"}, {"-.", "N"}, {"---", "O"},
    {".--.", "P"}, {"--.-", "Q"}, {".-.", "R"}, {"...", "S"}, {"-", "T"},
    {"..-", "U"}, {"...-", "V"}, {".--", "W"}, {"-..-", "X"}, {"-.--", "Y"},
    {"--..", "Z"},
    {"-----", "0"}, {".----", "1"}, {"..---", "2"}, {"...--", "3"},
    {"....-", "4"}, {".....", "5"}, {"-....", "6"}, {"--...", "7"},
    {"---..", "8"}, {"----.", "9"},
    {".-.-.-", "."}, {"--..--", ","}, {"..--..", "?"}, {"-..-.", "/"},
    {"-...-", "="},  /* BT */
    {".-.-.", "+"},  /* AR */
    {"-.--.", "("},  /* KN */
    {"-.--.-", ")"}, {"-....-", "-"}, {".----.", "'"}, {"---...", ":"},
    {"-.-.-.", ";"}, {".-..-.", "\""}, {".--.-.", "@"}, {"-.-.--", "!"},
    {"...-.-", "<SK>"},
    {"........", "<HH>"},   /* error: the sender is correcting */
};

static const char *lookup_txt(const char *code)
{
    for (size_t i = 0; i < sizeof(k_morse) / sizeof(k_morse[0]); i++)
        if (strcmp(k_morse[i].code, code) == 0) return k_morse[i].txt;
    return NULL;
}

char cw_rx_lookup(const char *code)
{
    const char *t = lookup_txt(code);
    return (t && t[1] == '\0') ? t[0] : 0;
}

/* ---- output -------------------------------------------------------------- */
typedef struct { char *out; int sz; int n; } sink_t;

static void put(sink_t *s, const char *t)
{
    while (*t && s->n < s->sz) s->out[s->n++] = *t++;
}

static bool timing_coherent(const cw_rx_t *d);

static void finish_char(cw_rx_t *d, sink_t *s)
{
    if (d->ncode == 0 && !d->overflow) return;
    if (d->open && timing_coherent(d)) {
        const char *t = d->overflow ? NULL : lookup_txt(d->code);
        put(s, t ? t : "*");
        d->chars++;
        d->any_out = true;
    }
    d->ncode = 0;
    d->code[0] = '\0';
    d->overflow = false;
}

static void clamp_ratio(cw_rx_t *d, bool moved_dit)
{
    if (d->dit < DIT_MIN) d->dit = DIT_MIN;
    if (d->dit > DIT_MAX) d->dit = DIT_MAX;
    /* A dah is 3 dits; let the two means drift between 2x and 4.5x. The one
     * that just moved wins and drags the other. */
    if (d->dah < 2.0f * d->dit) {
        if (moved_dit) d->dah = 2.0f * d->dit; else d->dit = d->dah / 2.0f;
    } else if (d->dah > 4.5f * d->dit) {
        if (moved_dit) d->dah = 4.5f * d->dit; else d->dit = d->dah / 4.5f;
    }
}

static float unit_ms(const cw_rx_t *d)
{
    return 0.5f * (d->dit + d->dah / 3.0f);
}

/* Re-split the recent marks into two clusters (dits and dahs). Lloyd's
 * k-means from the shortest and longest mark, a few rounds - 16 values.
 * Accepted only when the two are a plausible dah/dit ratio apart; a history
 * of all-dits or all-dahs (EEEE, TTTT, MMMM) has one cluster, and then the
 * gaps decide what the speed is (end_space). */
static void resplit(cw_rx_t *d)
{
    if (d->nhist < 4) return;
    float lo = 1e9f, hi = 0.0f;
    for (int i = 0; i < d->nhist; i++) {
        if (d->hist[i] < lo) lo = d->hist[i];
        if (d->hist[i] > hi) hi = d->hist[i];
    }
    if (hi < 2.0f * lo) return;              /* one cluster */
    float a = lo, b = hi;
    for (int it = 0; it < 6; it++) {
        float t = 0.5f * (a + b), sa = 0, sb = 0;
        int na = 0, nb = 0;
        for (int i = 0; i < d->nhist; i++) {
            if (d->hist[i] < t) { sa += d->hist[i]; na++; }
            else                { sb += d->hist[i]; nb++; }
        }
        if (!na || !nb) return;
        a = sa / na; b = sb / nb;
    }
    if (b < 2.0f * a || b > 4.5f * a) return;
    /* ...and only when the marks really sit in those two clusters. Noise
     * marks split into two groups too, with a plausible ratio - this is what
     * stops the split from learning a speed out of noise. */
    {
        float t = 0.5f * (a + b);
        int fit = 0;
        for (int i = 0; i < d->nhist; i++) {
            float L = d->hist[i], c = L < t ? a : b;
            if (fabsf(L - c) <= CW_RX_FIT_TOL * c) fit++;
        }
        if (fit * 4 < d->nhist * 3) return;
    }
    d->dit += 0.5f * (a - d->dit);
    d->dah += 0.5f * (b - d->dah);
    clamp_ratio(d, true);
}

/* Does the recent keying LOOK like Morse? Real marks fall into one or two
 * tight clusters (dit, dah); noise crossing a threshold gives a smear of
 * lengths. The level squelch alone could not separate a -8 dB signal from
 * noise (their measures overlap by ~1 dB across noise seeds), so a
 * character is printed only when this agrees too. */
static bool timing_coherent(const cw_rx_t *d)
{
    if (d->nhist < 4) return false;
    float t = 0.5f * (d->dit + d->dah);
    int fit = 0;
    for (int i = 0; i < d->nhist; i++) {
        float L = d->hist[i];
        float c = L < t ? d->dit : d->dah;
        if (fabsf(L - c) <= CW_RX_FIT_TOL * c) fit++;
    }
    return fit * 4 >= d->nhist * 3;     /* 75 % */
}

/* A mark of len ms has ended. */
static void end_mark(cw_rx_t *d, uint32_t len)
{
    float L = (float)len;
    if (L > LONG_MARK * d->dah && L > 1500.0f) {   /* carrier / tune */
        d->ncode = 0;
        d->overflow = false;
        d->nhist = 0;
        return;
    }
    d->hist[d->hist_pos] = L;
    d->hist_pos = (d->hist_pos + 1) % CW_RX_HIST;
    if (d->nhist < CW_RX_HIST) d->nhist++;
    if (d->open) resplit(d);
    bool dot = L < 0.5f * (d->dit + d->dah);
    /* ⛔ LEARN SPEED ONLY FROM KEYING THAT LOOKS LIKE MORSE (2026-11-21, on
     * air: the status line read "Copying ~71 wpm, +60 Hz" on a slow station,
     * the text window empty). Learning from every mark while the squelch was
     * open let noise drive the dit to its 20 ms floor; the detector's boxcar
     * is half a dit, so a short dit WIDENED the detector, noise looked more
     * like signal, the squelch stayed open, and it kept learning noise - a
     * trap with no way out. timing_coherent() is the same gate that keeps
     * noise off the screen. */
    const bool learn = d->open && timing_coherent(d);
    if (learn) {
        d->since_coherent = 0;
        if (dot) { d->dit += EL_ALPHA * (L - d->dit); clamp_ratio(d, true); }
        else     { d->dah += EL_ALPHA * (L - d->dah); clamp_ratio(d, false); }
    }
    if (d->ncode < CW_RX_MAXEL) {
        d->code[d->ncode++] = dot ? '.' : '-';
        d->code[d->ncode] = '\0';
    } else {
        d->overflow = true;
    }
    d->char_done = false;
}

/* A space of len ms has ended (a mark starts). */
static void end_space(cw_rx_t *d, uint32_t len)
{
    float L = (float)len;
    /* An intra-character gap is one dit - a second speed measurement that
     * does not depend on the dit/dah split being right. */
    if (d->open && d->ncode > 0 && L < 2.0f * unit_ms(d) && timing_coherent(d)) {
        d->dit += GAP_ALPHA * (L - d->dit);
        clamp_ratio(d, true);
    }
    d->word_done = false;
}

static void env_step(cw_rx_t *d, float e, float zr, float zi, sink_t *s)
{
    if (!d->primed) {
        d->noise = e > 1e-9f ? e : 1e-9f;
        d->sig = d->noise * 2.0f;
        d->sq_db = SQ_START_DB;
        d->sq_fast = SQ_START_DB;
        d->primed = true;
    }
    float range = d->sig - d->noise;
    float thr = d->noise + (d->mark ? THR_LO : THR_HI) * range;
    bool raw = e > thr;

    /* Debounce: a state change must hold for about an eighth of a dit. */
    int deb = (int)(d->dit / 8.0f);
    if (deb < 2) deb = 2;
    if (deb > 8) deb = 8;
    d->run++;
    if (raw != d->mark) {
        if (++d->pending >= deb) {
            uint32_t prev = d->run - (uint32_t)d->pending;
            if (d->mark) end_mark(d, prev);
            else         end_space(d, prev);
            /* AFC: the mark that just ended gave its mean phase step.
             * ⛔ Only from marks that LOOK like Morse, and in small steps. On
             * air (2026-11-21, 7.047) the status line read -70 Hz while the
             * station sat ~5 Hz from the dial line: with the squelch still
             * open on noise, every noise "mark" moved the AFC by 0.3 x a
             * random offset, and it walked off to the clamp - copy turned
             * to garbage. timing_coherent() is the same gate that keeps
             * noise off the screen. */
            if (d->mark && d->open && prev >= 15 && timing_coherent(d) &&
                (d->afc_acc_re != 0.0f || d->afc_acc_im != 0.0f)) {
                float off = atan2f(d->afc_acc_im, d->afc_acc_re)
                          * (float)CW_RX_FS_ENV / (2.0f * (float)M_PI);
                float step = 0.2f * off;
                if (step >  AFC_STEP_MAX) step =  AFC_STEP_MAX;
                if (step < -AFC_STEP_MAX) step = -AFC_STEP_MAX;
                set_afc(d, d->afc_hz + step);
            }
            d->afc_acc_re = d->afc_acc_im = 0.0f;
            d->mark = raw;
            d->run = (uint32_t)d->pending;
            d->pending = 0;
        }
    } else {
        d->pending = 0;
    }

    /* Level means, decision-directed. */
    if (d->mark) {
        float a = e > d->sig ? SIG_ATTACK : SIG_RELEASE;
        d->sig += a * (e - d->sig);
        /* phase step, for the AFC */
        d->afc_acc_re += zr * d->prev_re + zi * d->prev_im;
        d->afc_acc_im += zi * d->prev_re - zr * d->prev_im;
    } else {
        float a = e < d->noise ? NOISE_DOWN : NOISE_UP;
        d->noise += a * (e - d->noise);
        if (d->run > SIG_FORGET_MS) d->sig += SIG_FORGET * (d->noise - d->sig);
    }
    if (d->noise < 1e-9f) d->noise = 1e-9f;
    if (d->sig < d->noise * 1.05f) d->sig = d->noise * 1.05f;
    d->prev_re = zr;
    d->prev_im = zi;

    /* Squelch, with hysteresis. Closing drops a half-received character. */
    float db = 20.0f * log10f(d->sig / d->noise);
    d->sq_db += SQ_AVG * (db - d->sq_db);
    d->sq_fast += SQ_FAST * (db - d->sq_fast);
    if (d->sq_fast > SQ_FAST_DB && d->sq_db <= SQ_OPEN_DB) d->sq_db = SQ_OPEN_DB + 0.5f;
    if (d->open && d->sq_db < SQ_CLOSE_DB) {
        d->open = false;
        d->ncode = 0;
        d->overflow = false;
    } else if (!d->open && d->sq_db > SQ_OPEN_DB) {
        d->open = true;
    }
    /* Nothing Morse-like for a while: drift back to the starting guess (20
     * WPM, on the dial) so a wrong estimate cannot hold the decoder - see
     * end_mark(). A real station re-teaches both within a few characters. */
    if (d->since_coherent < 0xFFFFFFFFu) d->since_coherent++;
    const bool lost = !d->open || d->since_coherent > RECOVER_MS;
    if (lost && (d->run % AFC_DECAY_EVERY) == 0) {
        if (d->afc_hz != 0.0f) {
            float a = d->afc_hz * (1.0f - AFC_DECAY);
            set_afc(d, (a > -0.5f && a < 0.5f) ? 0.0f : a);
        }
        if (d->since_coherent > RECOVER_MS) {
            d->dit += RECOVER_RATE * (DIT_START - d->dit);
            d->dah += RECOVER_RATE * (3.0f * DIT_START - d->dah);
        }
    }

    /* Gaps, while the space is still running. */
    if (!d->mark) {
        float u = unit_ms(d);
        if (!d->char_done && (float)d->run > 2.0f * u) {
            finish_char(d, s);
            d->char_done = true;
        }
        if (!d->word_done && d->any_out && (float)d->run > 5.0f * u) {
            put(s, " ");
            d->word_done = true;
            d->any_out = false;
        }
    }
}

int cw_rx_feed(cw_rx_t *d, const float *re, const float *im, int n,
               char *out, int out_sz)
{
    sink_t s = { out, out_sz, 0 };
    for (int i = 0; i < n; i++) {
        /* AFC mixer */
        float x = re[i], y = im[i];
        float mr = x * d->nco_re - y * d->nco_im;
        float mi = x * d->nco_im + y * d->nco_re;
        float nr = d->nco_re * d->step_re - d->nco_im * d->step_im;
        float ni = d->nco_re * d->step_im + d->nco_im * d->step_re;
        if (++d->nco_count >= 256) {          /* keep |nco| at 1 */
            float g = 1.0f / sqrtf(nr * nr + ni * ni);
            nr *= g; ni *= g;
            d->nco_count = 0;
        }
        d->nco_re = nr;
        d->nco_im = ni;

        /* Delay line, doubled so the dot product never wraps. */
        d->dl_re[d->dl_pos] = d->dl_re[d->dl_pos + CW_RX_TAPS] = mr;
        d->dl_im[d->dl_pos] = d->dl_im[d->dl_pos + CW_RX_TAPS] = mi;
        if (++d->dl_pos >= CW_RX_TAPS) d->dl_pos = 0;

        if (++d->decim_phase < CW_RX_DECIM) continue;
        d->decim_phase = 0;
        const float *br = &d->dl_re[d->dl_pos];
        const float *bi = &d->dl_im[d->dl_pos];
        float zr = 0.0f, zi = 0.0f;
        for (int k = 0; k < CW_RX_TAPS; k++) {
            zr += d->coeff[k] * br[k];
            zi += d->coeff[k] * bi[k];
        }
        /* Detection is a COHERENT boxcar over half a dit - the matched
         * filter for a keyed tone, about 2/dit Hz wide (33 Hz at 20 WPM)
         * against the channel filter's ~180 Hz, which is kept wide for the
         * AFC to see an off-centre tone at all. Coherent needs the AFC to
         * hold the tone within a few Hz of 0, which is what it is for. */
        d->sm_re[d->sm_pos] = zr;
        d->sm_im[d->sm_pos] = zi;
        int w = (int)(d->dit * CW_RX_MATCH);
        if (w < 4) w = 4;
        if (w > CW_RX_SMOOTH_MAX) w = CW_RX_SMOOTH_MAX;
        float ar = 0.0f, ai = 0.0f;
        for (int k = 0, p = d->sm_pos; k < w; k++) {
            ar += d->sm_re[p];
            ai += d->sm_im[p];
            if (--p < 0) p = CW_RX_SMOOTH_MAX - 1;
        }
        if (++d->sm_pos >= CW_RX_SMOOTH_MAX) d->sm_pos = 0;
        env_step(d, sqrtf(ar * ar + ai * ai) / (float)w, zr, zi, &s);
    }
    return s.n;
}

int cw_rx_wpm(const cw_rx_t *d)
{
    float u = unit_ms(d);
    return u > 0.0f ? (int)lroundf(1200.0f / u) : 0;
}

float cw_rx_snr_db(const cw_rx_t *d)
{
    return d->sq_db;
}
