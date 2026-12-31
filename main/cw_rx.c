// See cw_rx.h. The decoder itself is cw_rx_core.c (portable, host-tested in
// test/cw_rx_harness.c); this file is the front end and the plumbing.

#include "cw_rx.h"
#include "cw_rx_core.h"
#include "cw_decode.h"

#include <math.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "dsps_fir.h"

#include "cat.h"
#include "dsp.h"          // DSP_FFT_SIZE, DSP_SAMPLE_RATE_HZ
#include "ui.h"           // ui_get_if_offset_hz() - the display's dial mapping
#include "ui_mode.h"      // ui_mode_get() - panadapter or CW page
#include "storage/settings.h"  // settings_get_cw_decode_en()

static const char *TAG = "cw_rx";

#define FE_D          (DSP_SAMPLE_RATE_HZ / CW_RX_FS_IN)   /* 8: 48 kHz -> 6 kHz */
#define FE_TAPS       63
/* After the QDX unkeys, the receive path comes back from exact zeros
 * (cat_qdx_key_down) - give it this long before the decoder listens. The TX
 * time is never fed in, so the level and squelch carry over (cw_rx_resync). */
#define TX_HOLDOFF_US 400000

_Static_assert(DSP_SAMPLE_RATE_HZ % CW_RX_FS_IN == 0, "front end decimates by an integer");

static cw_rx_t   *s_d;
static float     *s_mix_re, *s_mix_im;       /* [DSP_FFT_SIZE] */
static float     *s_out_re, *s_out_im;       /* [DSP_FFT_SIZE / FE_D] */
static float     *s_coeff, *s_dl_re, *s_dl_im;
static fir_f32_t  s_fir_re, s_fir_im;
static float      s_nre = 1.0f, s_nim = 0.0f, s_sre = 1.0f, s_sim = 0.0f;
static int        s_iq_hz = 0x7fffffff;
static int        s_state;                   /* 0 not tried, 1 ready, -1 no memory */
static int64_t    s_hold_until_us;
static bool       s_was_keyed;
static bool       s_last_open;
static int64_t    s_last_tick_us;

bool cw_rx_wanted(void)
{
    if (!cat_is_qdx()) return false;
    if (cat_cw_page_active()) return true;
    /* The panadapter draws a "CW ~??wpm" strip along the bottom in CW mode
     * ("Show decoded CW"). On a QDX it used to stay empty there, because the
     * decoder ran on the CW page only (Mark N8MH, 2026-12-18: "it SHOULD be
     * decoding"). Same condition as the strip itself (ui.c, cw_strip tick). */
    if (ui_mode_get() != UI_MODE_PANADAPTER || !settings_get_cw_decode_en()) return false;
    const char *m = ui_demod_mode_str();
    return m && (strcmp(m, "CW") == 0 || strcmp(m, "CW-R") == 0);
}

static bool fe_init(void)
{
    if (s_state) return s_state > 0;
    const uint32_t caps = MALLOC_CAP_SPIRAM;
    s_d      = heap_caps_calloc(1, sizeof(*s_d), caps);
    s_mix_re = heap_caps_malloc(DSP_FFT_SIZE * sizeof(float), caps);
    s_mix_im = heap_caps_malloc(DSP_FFT_SIZE * sizeof(float), caps);
    s_out_re = heap_caps_malloc((DSP_FFT_SIZE / FE_D) * sizeof(float), caps);
    s_out_im = heap_caps_malloc((DSP_FFT_SIZE / FE_D) * sizeof(float), caps);
    s_coeff  = heap_caps_malloc(FE_TAPS * sizeof(float), caps);
    s_dl_re  = heap_caps_calloc(FE_TAPS, sizeof(float), caps);
    s_dl_im  = heap_caps_calloc(FE_TAPS, sizeof(float), caps);
    if (!s_d || !s_mix_re || !s_mix_im || !s_out_re || !s_out_im ||
        !s_coeff || !s_dl_re || !s_dl_im) {
        ESP_LOGE(TAG, "no PSRAM - CW decoder off");
        s_state = -1;
        return false;
    }
    /* Anti-alias for the 6 kHz rate: Hamming sinc, cutoff 0.45/D (2.7 kHz) -
     * the same design as rx_audio's RTTY front end. Only +/-90 Hz survives
     * cw_rx_core's own channel filter, so this only has to stop aliasing. */
    const float fc = 0.45f / (float)FE_D;
    const int M = FE_TAPS - 1;
    float sum = 0.0f;
    for (int n = 0; n < FE_TAPS; n++) {
        float m = (float)n - M / 2.0f;
        float x = 2.0f * fc * m;
        float s = (m == 0.0f) ? 1.0f : sinf((float)M_PI * x) / ((float)M_PI * x);
        s_coeff[n] = 2.0f * fc * s * (0.54f - 0.46f * cosf(2.0f * (float)M_PI * n / M));
        sum += s_coeff[n];
    }
    for (int n = 0; n < FE_TAPS; n++) s_coeff[n] /= sum;
    dsps_fird_init_f32(&s_fir_re, s_coeff, s_dl_re, FE_TAPS, FE_D);
    dsps_fird_init_f32(&s_fir_im, s_coeff, s_dl_im, FE_TAPS, FE_D);
    cw_rx_init(s_d);
    s_state = 1;
    ESP_LOGI(TAG, "QDX CW decoder ready (%d Hz, filter +/-%d Hz, AFC +/-%d Hz)",
             CW_RX_FS_IN, CW_RX_BW_HZ, CW_RX_AFC_MAX_HZ);
    return true;
}

/* Where the signal ON THE DIAL sits in the raw I/Q - the display's own
 * mapping, ui_get_if_offset_hz(), so the decoder listens to exactly what the
 * waterfall draws on the dial line (the one the speaker plays at the pitch,
 * and where QDX CW TX puts its RF).
 * ⛔ NOT IF + pitch: that is the QMX, which offsets its own LO by the pitch in
 * CW. A QDX does not, and the first build of this file listened 700 Hz above
 * the dial - a signal drawn in the passband was never decoded (2026-11-21). */
static int tone_iq_hz(void)
{
    return ui_get_if_offset_hz();
}

void cw_rx_fe_run(const int16_t *iq, int pairs)
{
    if (pairs <= 0 || !fe_init()) return;
    int64_t now = esp_timer_get_time();

    /* Our own transmission: the QDX sends exact zeros while keyed
     * (cat_qdx_keyed, Mark's QDX TX). cat_radio_transmitting() stays for a
     * radio keyed by anything else. */
    if (cat_qdx_keyed() || cat_radio_transmitting()) {
        s_was_keyed = true;
        s_hold_until_us = now + TX_HOLDOFF_US;
        return;
    }
    if (now < s_hold_until_us) return;
    if (s_was_keyed) {
        s_was_keyed = false;
        cw_rx_resync(s_d);
    }

    int iq_hz = tone_iq_hz();
    if (iq_hz != s_iq_hz) {
        float w = 2.0f * (float)M_PI * (float)iq_hz / (float)DSP_SAMPLE_RATE_HZ;
        s_sre = cosf(w);
        s_sim = sinf(w);
        if (s_iq_hz != 0x7fffffff) cw_rx_reset_level(s_d);   /* pitch moved: new signal */
        s_iq_hz = iq_hz;
    }
    if (pairs > DSP_FFT_SIZE) pairs = DSP_FFT_SIZE;
    for (int i = 0; i < pairs; i++) {
        float co = s_nre, si = s_nim;
        float nre = s_nre * s_sre - s_nim * s_sim;
        float nim = s_nre * s_sim + s_nim * s_sre;
        s_nre = nre; s_nim = nim;
        float I = (float)iq[2 * i], Q = (float)iq[2 * i + 1];
        s_mix_re[i] = I * co + Q * si;           /* (I + jQ) * e^-jwt */
        s_mix_im[i] = Q * co - I * si;
    }
    float g = 1.0f / sqrtf(s_nre * s_nre + s_nim * s_nim);   /* once a block */
    s_nre *= g; s_nim *= g;

    int n = pairs / FE_D;
    if (n <= 0) return;
    dsps_fird_f32(&s_fir_re, s_mix_re, s_out_re, n);
    dsps_fird_f32(&s_fir_im, s_mix_im, s_out_im, n);

    char txt[32];
    int k = cw_rx_feed(s_d, s_out_re, s_out_im, n, txt, sizeof(txt));
    if (k > 0) cw_decode_feed_text(txt, k, false);

    if (s_d->open != s_last_open) {
        s_last_open = s_d->open;
        ESP_LOGI(TAG, "%s: ~%d wpm, %.1f dB, AFC %+.0f Hz", s_d->open ? "signal" : "quiet",
                 cw_rx_wpm(s_d), cw_rx_snr_db(s_d), s_d->afc_hz);
    }
    /* The QMX path releases squelch-held text on its idle TB; poll; the QDX
     * has no TB, so this is the clock instead. */
    if (now - s_last_tick_us >= 1000000) {
        s_last_tick_us = now;
        cw_decode_idle_tick();
    }
}

bool cw_rx_status(int *wpm, float *snr_db, float *afc_hz, bool *open)
{
    if (s_state <= 0 || !s_d) return false;
    if (wpm)    *wpm = cw_rx_wpm(s_d);
    if (snr_db) *snr_db = cw_rx_snr_db(s_d);
    if (afc_hz) *afc_hz = s_d->afc_hz;
    if (open)   *open = s_d->open;
    return true;
}
