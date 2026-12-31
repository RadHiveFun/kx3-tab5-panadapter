#pragma once
/* CW (Morse) receive decoder for the QDX - the QMX decodes CW itself and
 * hands us text over CAT (TB;, cw_decode.c); the QDX has no decoder, so the
 * Tab5 does it from the I/Q it already demodulates.
 *
 * PORTABLE: no ESP dependency, so test/cw_rx_harness.c links this file.
 *
 * Method: the structure of OZ1JHM's "CW Decoder VER 1.01" (Hjalmar Skovholm
 * Hansen OZ1JHM, GPL) as modified by Sho Ikeda JJ1LFO in M5Unified_CW_Decoder
 * (GPL-3.0): tone level -> mark/space decision -> element timing against an
 * adaptive dit length -> character and word gaps -> Morse table. Written
 * fresh for this firmware (no code copied); the differences, each for a
 * reason:
 *   - The tone is not a Goertzel bin on a microphone. The caller hands in
 *     complex baseband with the CW signal at 0 Hz (6 kHz rate); this core
 *     low-passes it to +/-CW_RX_BW_HZ and decimates to 1 kHz, so the level
 *     is a continuous envelope with 1 ms timing resolution.
 *   - The threshold is DECISION-DIRECTED: one average of the envelope while
 *     in a mark (signal), one while in a space (noise), the threshold between
 *     them with hysteresis. OZ1JHM's single follower sits at 0.6-0.7 of the
 *     signal and has no idea where the noise is, which is why it chatters on
 *     a noisy band. The signal/noise ratio of those two averages is also the
 *     squelch.
 *   - Dit/dah are two running means, re-split over the last 16 marks by a
 *     two-cluster k-means, not one dit average with fixed 2x/6x windows, so
 *     a speed change pulls both along.
 *   - A character is printed only when the recent marks LOOK like Morse
 *     (75 % within 35 % of the dit or dah mean). Noise makes a smear of mark
 *     lengths; the level squelch alone let it through.
 *   - Time is counted in samples, not millis().
 *   - A small AFC: during marks the phase step of the baseband gives the
 *     tone's offset, and a mixer ahead of the filter pulls it to 0 Hz
 *     (+/-CW_RX_AFC_MAX_HZ).
 *
 * Output is plain decoded characters, ' ' for a word gap. Prosigns: AR is
 * '+', BT '=', KN '(' (the same codes as those characters); SK, which has no
 * character of its own, is "<SK>". A code that is not in the table is '*',
 * the QMX decoder's own mark for a lost character, so cw_decode's squelch
 * treats it the same way. RX only: nothing here can key. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CW_RX_FS_IN       6000   /* input rate the caller feeds, Hz */
#define CW_RX_DECIM          6   /* -> 1 kHz envelope */
#define CW_RX_FS_ENV      (CW_RX_FS_IN / CW_RX_DECIM)
#define CW_RX_TAPS         121   /* channel filter, at CW_RX_FS_IN */
#define CW_RX_BW_HZ         90   /* channel filter cutoff, each side of 0 Hz */
#define CW_RX_AFC_MAX_HZ    80
#define CW_RX_MAXEL          8   /* longest code kept (error chars are longer) */
#define CW_RX_SMOOTH_MAX   128   /* detection boxcar limit, ms */
#define CW_RX_MATCH       0.5f   /* detection boxcar, in dits */
#define CW_RX_HIST          16   /* marks kept for the dit/dah split */
#define CW_RX_FIT_TOL     0.35f  /* a mark within this of its cluster fits */

typedef struct {
    /* channel filter + decimator */
    float coeff[CW_RX_TAPS];
    float dl_re[2 * CW_RX_TAPS], dl_im[2 * CW_RX_TAPS];   /* doubled: no wrap in the dot product */
    int   dl_pos;
    int   decim_phase;
    /* AFC mixer at the input rate */
    float afc_hz;
    float nco_re, nco_im, step_re, step_im;
    int   nco_count;
    float afc_acc_re, afc_acc_im;   /* sum of z[n]*conj(z[n-1]) over a mark */
    float prev_re, prev_im;
    /* level */
    float sig, noise;               /* envelope means in mark / in space */
    bool  primed;
    bool  open;                     /* squelch */
    float sq_db;                    /* its measure, ~2 s average */
    float sq_fast;                  /* the same, ~0.3 s - strong signals */
    bool  mark;                     /* debounced key state */
    int   pending;                  /* samples the raw decision has disagreed */
    /* timing, in envelope samples (ms) */
    uint32_t run;                   /* length of the current mark or space */
    float dit, dah;                 /* the two cluster means */
    char  code[CW_RX_MAXEL + 1];
    int   ncode;
    bool  overflow;                 /* code got too long: the char is '*' */
    bool  char_done, word_done;
    bool  any_out;                  /* emitted since the last word gap */
    uint32_t since_coherent;        /* ms since the keying last looked like Morse */
    uint32_t chars;                 /* characters emitted */
    /* detection: coherent boxcar of CW_RX_MATCH dits */
    float sm_re[CW_RX_SMOOTH_MAX], sm_im[CW_RX_SMOOTH_MAX];
    int   sm_pos;
    /* recent mark lengths, for the dit/dah split */
    float hist[CW_RX_HIST];
    int   nhist, hist_pos;
} cw_rx_t;

void cw_rx_init(cw_rx_t *d);

/* Forget the signal (level, squelch; the speed is kept as a starting guess) -
 * after a retune, when it is a different signal. */
void cw_rx_reset_level(cw_rx_t *d);

/* Forget only the element in progress, keep the level and squelch - after our
 * own transmission, which the caller did not feed in: the band and the other
 * station are the same, and its reply must not wait for the squelch. */
void cw_rx_resync(cw_rx_t *d);

/* Feed n complex samples at CW_RX_FS_IN with the wanted tone at 0 Hz.
 * Decoded characters are written to out (not NUL-terminated); returns how
 * many. out_sz of 16 is plenty for any n <= 1024. */
int cw_rx_feed(cw_rx_t *d, const float *re, const float *im, int n,
               char *out, int out_sz);

/* Look a dot/dash string up; 0 = not a character. Exposed for the harness. */
char cw_rx_lookup(const char *code);

/* Receive speed, from the dit mean; 0 before anything was heard. */
int cw_rx_wpm(const cw_rx_t *d);

/* The squelch's measure: 20*log10(sig/noise) of the two level means,
 * averaged over ~2 s. */
float cw_rx_snr_db(const cw_rx_t *d);

#ifdef __cplusplus
}
#endif
