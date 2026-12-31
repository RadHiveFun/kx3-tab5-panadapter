// SWR against frequency (F47). See swr_sweep.h.
//
// MEASURED 2026-12-25 (QMX 1_04_004, dummy load, over CAT from a PC):
//  - FA is ignored while the radio is in Tune. So every point is: set the dial
//    in receive, read it back, key, read, unkey.
//  - the first PC;SW; answer after MD8 is junk (PC00); valid from ~150 ms.
//  - on newer firmware MD8 gives no RF. tune_carrier.c makes the carrier there:
//    one low-power session for the whole sweep, the dial 1500 Hz below the point.
//  - SWR 1.20 on the load read 1.07..1.35 sample by sample. Take a median.

#include "swr_sweep.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "lvgl.h"

#include "audio/rx_audio.h"
#include "cat/cat.h"
#include "ft8_tx.h"
#include "net/webserver.h"
#include "rtty_tx.h"
#include "feat/sstv_tx.h"
#include "wspr_tx.h"
#include "storage/settings.h"
#include "tune_carrier.h"
#include "tx_band_guard.h"
#include "ui/ui.h"
#include "util/bandplan.h"

static const char *TAG = "swrsweep";

#define EDGE_INSET_HZ   1000u
#define SAMPLES         5
#define QSY_WAIT_MS     500     /* dial write to read-back: a few poll rounds */
#define QSY_GIVE_UP_MS  2000
#define KEY_SETTLE_MS   250
#define KEY_MAX_MS      1500    /* one point never holds the key longer */
#define UNKEY_WAIT_MS   500     /* FA is ignored until the radio is out of Tune */
#define MAX_EMPTY       3       /* points with no reading before giving up */
#define SAFETY_US       3000000

typedef enum { P_IDLE, P_PREP, P_SET, P_VERIFY, P_SAMPLE, P_UNKEY } phase_t;

static portMUX_TYPE       s_mux = portMUX_INITIALIZER_UNLOCKED;
static swr_sweep_t        s_pub;            /* what the screens read */
static volatile bool      s_start_req, s_stop_req;
static phase_t            s_phase = P_IDLE;
static int64_t            s_t_us;           /* start of the current phase */
static float              s_smp[SAMPLES];
static int                s_nsmp, s_empty;
static bool               s_asked;          /* PC;SW; sent for this key-down */
static uint32_t           s_orig_hz;
static bool               s_carrier;        /* tune_carrier.c, not MD8; */
static bool               s_was_muted;      /* speaker, before the sweep */
static char               s_prior_mode[8] = "USB";
static swr_sweep_state_t  s_end_state;
static esp_timer_handle_t s_safety;

static const uint32_t STEPS[] = { 1000, 2000, 5000, 10000, 25000, 50000, 100000, 200000 };
#define NSTEPS ((int)(sizeof(STEPS) / sizeof(STEPS[0])))

/* ---- bands and steps ---------------------------------------------------- */

static bool region_now(bandplan_region_t *out)
{
    struct { uint8_t region; char grid[8]; } c;
    settings_get_bandplan(&c.region, c.grid);
    if (!bandplan_region_is_known((bandplan_region_t)c.region, c.grid)) return false;
    *out = bandplan_effective_region((bandplan_region_t)c.region, c.grid);
    return true;
}

static const char *band_name(uint32_t lo)
{
    static const struct { uint32_t lo; const char *name; } N[] = {
        { 1800000, "160 m" }, { 3500000, "80 m" }, { 5250000, "60 m" },
        { 7000000, "40 m" }, { 10100000, "30 m" }, { 14000000, "20 m" },
        { 18068000, "17 m" }, { 21000000, "15 m" }, { 24890000, "12 m" },
        { 26900000, "11 m" }, { 28000000, "10 m" }, { 50000000, "6 m" }, { 70000000, "4 m" },
        { 144000000, "2 m" },
    };
    const char *name = "band";
    for (size_t i = 0; i < sizeof(N) / sizeof(N[0]); i++)
        if (lo + 100000u >= N[i].lo) name = N[i].name;
    return name;
}

/* A licensed band the RADIO does not have is not offered. Until CAT has
 * reported the radio's list, cat_radio_has_band() allows everything. */
static bool radio_has(uint32_t lo_hz)
{
    char num[8];
    snprintf(num, sizeof num, "%d", atoi(band_name(lo_hz)));
    return cat_radio_has_band(num);
}

/* The i:th band that is both in the region's plan and in the radio. */
static bool offered_band(bandplan_region_t reg, int i, uint32_t *lo, uint32_t *hi)
{
    for (int k = 0; k < bandplan_band_count(reg); k++)
        if (bandplan_band_at(reg, k, lo, hi) && radio_has(*lo) && i-- == 0) return true;
    return false;
}

int swr_sweep_band_count(void)
{
    bandplan_region_t reg;
    if (!region_now(&reg)) return 0;
    uint32_t lo, hi;
    int n = 0;
    while (offered_band(reg, n, &lo, &hi)) n++;
    return n;
}

int swr_sweep_band(int idx, uint32_t *lo_hz, uint32_t *hi_hz, const char **name)
{
    bandplan_region_t reg;
    if (!region_now(&reg)) return -1;
    uint32_t lo = 0, hi = 0;
    if (idx < 0) {
        const uint32_t d = cat_get_frequency();
        for (idx = 0; offered_band(reg, idx, &lo, &hi); idx++)
            if (d >= lo && d <= hi) break;
    }
    if (!offered_band(reg, idx, &lo, &hi)) return -1;
    if (lo_hz) *lo_hz = lo;
    if (hi_hz) *hi_hz = hi;
    if (name)  *name = band_name(lo);
    return idx;
}

int swr_sweep_band_of(uint32_t freq_hz)
{
    const int n = swr_sweep_band_count();
    for (int i = 0; i < n; i++) {
        uint32_t lo, hi;
        if (swr_sweep_band(i, &lo, &hi, NULL) >= 0 && freq_hz >= lo && freq_hz <= hi) return i;
    }
    return -1;
}

/* The widest block of one kind in a band (6 m has two Phone blocks). */
static bool segment_of(uint32_t lo, uint32_t hi, swr_range_t range, uint32_t *a, uint32_t *b)
{
    bandplan_region_t reg;
    if (!region_now(&reg)) return false;
    const bp_seg_t *seg = NULL;
    const int n = bandplan_get_segments((lo + hi) / 2, reg, &seg);
    const bp_seg_type_t want = range == SWR_RANGE_CW ? BP_CW
                             : range == SWR_RANGE_DIGI ? BP_DIGI : BP_PHONE;
    uint32_t widest = 0;
    for (int i = 0; i < n; i++) {
        if (seg[i].type != want || seg[i].hi_hz - seg[i].lo_hz <= widest) continue;
        widest = seg[i].hi_hz - seg[i].lo_hz;
        *a = seg[i].lo_hz;
        *b = seg[i].hi_hz;
    }
    return widest > 2 * EDGE_INSET_HZ;
}

bool swr_sweep_has_range(int band, swr_range_t range)
{
    uint32_t lo, hi, a, b;
    if (swr_sweep_band(band, &lo, &hi, NULL) < 0) return false;
    return range == SWR_RANGE_ALL || range == SWR_RANGE_CUSTOM
        || segment_of(lo, hi, range, &a, &b);
}

int swr_sweep_resolve(int band, swr_range_t range, uint32_t from_hz, uint32_t to_hz,
                      uint32_t *first_hz, uint32_t *last_hz)
{
    uint32_t lo, hi;
    band = swr_sweep_band(band, &lo, &hi, NULL);
    if (band < 0) return -1;
    const uint32_t min = lo + EDGE_INSET_HZ, max = hi - EDGE_INSET_HZ;
    uint32_t a = min, b = max;
    if (range == SWR_RANGE_CUSTOM) {
        if (from_hz) a = from_hz;
        if (to_hz)   b = to_hz;
        if (a > b) { const uint32_t x = a; a = b; b = x; }
    } else if (range != SWR_RANGE_ALL) {
        if (!segment_of(lo, hi, range, &a, &b)) return -1;
        a += EDGE_INSET_HZ;
        b -= EDGE_INSET_HZ;
    }
    if (a < min) a = min;
    if (a > max) a = max;
    if (b > max) b = max;
    if (b < a + EDGE_INSET_HZ) {                 /* never less than 1 kHz wide */
        if (a + EDGE_INSET_HZ <= max) b = a + EDGE_INSET_HZ;
        else { b = max; a = max - EDGE_INSET_HZ; }
    }
    if (first_hz) *first_hz = a;
    if (last_hz)  *last_hz = b;
    return band;
}

int swr_sweep_points(uint32_t first_hz, uint32_t last_hz, uint32_t step_hz)
{
    if (step_hz == 0 || last_hz <= first_hz) return 0;
    return (int)((last_hz - first_hz + step_hz - 1) / step_hz) + 1;
}

static bool step_fits(uint32_t first, uint32_t last, uint32_t step)
{
    const int n = swr_sweep_points(first, last, step);
    /* A step wider than the range would only measure its two ends. */
    return n >= 2 && n <= SWR_SWEEP_MAX_PTS && (step < last - first || step == STEPS[0]);
}

uint32_t swr_sweep_default_step(uint32_t first_hz, uint32_t last_hz)
{
    /* The finest step that needs no more than 21 points (about half a minute). */
    for (int i = 0; i < NSTEPS; i++)
        if (step_fits(first_hz, last_hz, STEPS[i])
            && swr_sweep_points(first_hz, last_hz, STEPS[i]) <= 21) return STEPS[i];
    return STEPS[NSTEPS - 1];
}

uint32_t swr_sweep_next_step(uint32_t first_hz, uint32_t last_hz, uint32_t step_hz)
{
    int i = 0;
    if (step_hz) while (i < NSTEPS && STEPS[i] <= step_hz) i++;
    for (; i < NSTEPS; i++)
        if (step_fits(first_hz, last_hz, STEPS[i])) return STEPS[i];
    return 0;                                    /* back to automatic */
}

uint32_t swr_sweep_freq_at(const swr_sweep_t *s, int i)
{
    const uint32_t f = s->lo_hz + (uint32_t)i * s->step_hz;
    return f > s->hi_hz ? s->hi_hz : f;
}

/* ---- the sweep ---------------------------------------------------------- */

static bool other_tx_busy(void)
{
    return ft8_tx_get_status(NULL, 0, NULL) != FT8_TX_IDLE
        || wspr_tx_get_status(NULL, 0, NULL) != WSPR_TX_IDLE
        || rtty_tx_keyed() || sstv_tx_keyed();
}

/* Why the radio may not be used for a sweep right now, or NULL. */
static const char *blocked_reason(void)
{
    if (KX3_PORT_RECEIVE_ONLY) return "SWR sweep is unavailable on the KX3.";
    if (!cat_is_ready())              return "The radio is not connected.";
    /* A QDX has no TUNE mode and does not report SWR over CAT. */
    if (cat_is_qdx())                 return "A sweep is not available on a QDX.";
    if (!cat_qmx_fw_at_least(1, 4, 0)) return "A sweep needs QMX firmware 1.04 or newer.";
    if (cat_user_pause_active())      return "Radio released - take it back first.";
    if (other_tx_busy())              return "A transmission is armed or running.";
    if (webserver_tune_active())      return "Antenna Tune is running (web).";
    return NULL;
}

bool swr_sweep_start(uint32_t first_hz, uint32_t last_hz, uint32_t step_hz,
                     char *err, size_t err_len)
{
    if (err && err_len) err[0] = 0;
    const char *why = blocked_reason();
    if (!why && swr_sweep_running()) why = "A sweep is already running.";
    bandplan_region_t reg;
    if (!why && !region_now(&reg))
        why = "Set the IARU region first (Settings), or let the GPS set your grid.";
    if (!step_hz) step_hz = swr_sweep_default_step(first_hz, last_hz);
    const int n = swr_sweep_points(first_hz, last_hz, step_hz);
    if (!why && (n < 2 || n > SWR_SWEEP_MAX_PTS)) why = "That step does not fit the range.";
    if (why) {
        if (err && err_len) snprintf(err, err_len, "%s", why);
        return false;
    }
    if (!tx_band_guard_allows(first_hz, last_hz, "SWR sweep", err, err_len))
        return false;
    const bool carrier = tune_carrier_needed();
    if (carrier && !tune_carrier_start("SWR sweep", first_hz, false, SAFETY_US / 1000, err, err_len))
        return false;
    s_carrier = carrier;

    portENTER_CRITICAL(&s_mux);
    const uint32_t seq = s_pub.seq + 1;
    memset(&s_pub, 0, sizeof s_pub);
    s_pub.state   = SWR_SWEEP_RUNNING;
    s_pub.seq     = seq;
    s_pub.lo_hz   = first_hz;
    s_pub.hi_hz   = last_hz;
    s_pub.step_hz = step_hz;
    s_pub.n       = n;
    s_stop_req    = false;
    s_start_req   = true;
    portEXIT_CRITICAL(&s_mux);
    ESP_LOGW(TAG, "sweep requested: %lu-%lu Hz, step %lu, %d points",
             (unsigned long)first_hz, (unsigned long)last_hz, (unsigned long)step_hz, n);
    return true;
}

void swr_sweep_stop(void)
{
    if (swr_sweep_running()) s_stop_req = true;
}

bool swr_sweep_running(void) { return s_pub.state == SWR_SWEEP_RUNNING; }

void swr_sweep_get(swr_sweep_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_pub;
    portEXIT_CRITICAL(&s_mux);
}

bool swr_sweep_tune_to(uint32_t freq_hz)
{
    if (swr_sweep_running() || !cat_is_ready() || cat_user_pause_active()) return false;
    return cat_set_frequency_forced(freq_hz) == ESP_OK;
}

static void unkey(void)
{
    if (s_carrier) {
        tune_carrier_key(false);
        esp_timer_stop(s_safety);
        s_pub.keyed = false;
        return;
    }
    cat_request_mode(s_prior_mode);
    esp_timer_stop(s_safety);
    ui_update_mode(s_prior_mode);
    s_pub.keyed = false;
}

/* The key must not depend on the UI task staying alive. */
static void safety_cb(void *arg)
{
    (void)arg;
    ESP_LOGE(TAG, "safety timeout - unkeying");
    if (s_carrier) tune_carrier_stop();
    else cat_request_mode(s_prior_mode);
    s_stop_req = true;
}

static void enter(phase_t p)
{
    s_phase = p;
    s_t_us = esp_timer_get_time();
}

/* Unkey if needed, then go through P_UNKEY so the dial can be put back. */
static void finish(swr_sweep_state_t end, const char *msg)
{
    if (s_pub.keyed) unkey();
    s_end_state = end;
    if (msg) snprintf(s_pub.msg, sizeof s_pub.msg, "%s", msg);
    enter(P_UNKEY);
}

static float median(float *v, int n)
{
    for (int i = 1; i < n; i++) {
        const float x = v[i];
        int j = i - 1;
        for (; j >= 0 && v[j] > x; j--) v[j + 1] = v[j];
        v[j + 1] = x;
    }
    return (n & 1) ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0f;
}

static void tick(lv_timer_t *t)
{
    (void)t;
    if (s_start_req) {
        s_start_req = false;
        const char *cur = cat_get_mode_str();
        snprintf(s_prior_mode, sizeof s_prior_mode, "%s",
                 (cur && cur[0] && strcmp(cur, "TUNE") != 0) ? cur : "USB");
        s_orig_hz = cat_get_frequency();
        s_end_state = SWR_SWEEP_DONE;
        s_empty = 0;
        /* The receiver between two carriers is only bursts of noise. */
        s_was_muted = rx_audio_is_muted();
        rx_audio_set_muted(true);
        enter(s_carrier ? P_PREP : P_SET);
    }
    if (s_phase == P_IDLE) return;

    const int64_t ms = (esp_timer_get_time() - s_t_us) / 1000;
    const uint32_t f = swr_sweep_freq_at(&s_pub, s_pub.done);

    if (s_phase == P_UNKEY) {
        if (ms < UNKEY_WAIT_MS) return;
        if (s_end_state == SWR_SWEEP_DONE && !s_stop_req && s_pub.done < s_pub.n) {
            enter(P_SET);
            return;
        }
        /* The mode and the PA voltage go back before the dial does. */
        if (s_carrier && tune_carrier_active()) { tune_carrier_stop(); return; }
        if (s_orig_hz && cat_is_ready() && !cat_user_pause_active())
            cat_set_frequency_forced(s_orig_hz);
        rx_audio_set_muted(s_was_muted);
        s_phase = P_IDLE;
        s_pub.state = (s_end_state == SWR_SWEEP_DONE && s_stop_req)
                          ? SWR_SWEEP_STOPPED : s_end_state;
        ESP_LOGW(TAG, "sweep ended: state %d, %d/%d points %s",
                 (int)s_pub.state, s_pub.done, s_pub.n, s_pub.msg);
        return;
    }

    if (s_stop_req) { finish(SWR_SWEEP_STOPPED, NULL); return; }
    const char *why = blocked_reason();
    if (why) { finish(SWR_SWEEP_FAILED, why); return; }
    const tune_carrier_state_t car = tune_carrier_state();
    if (s_carrier && (car == TUNE_CAR_OFF || car == TUNE_CAR_CLOSING)) {
        const char *cerr = tune_carrier_error();
        finish(SWR_SWEEP_FAILED, cerr[0] ? cerr : "The tune carrier stopped.");
        return;
    }
    /* The carrier is on the point itself: MD8 on the dial, DiGi above it. */
    const uint32_t offs = s_carrier ? TUNE_CARRIER_TONE_HZ : 0;

    switch (s_phase) {
    case P_PREP:
        if (car == TUNE_CAR_READY) enter(P_SET);
        break;

    case P_SET:
        cat_set_frequency_forced(f - offs);
        enter(P_VERIFY);
        break;

    case P_VERIFY: {
        if (ms < QSY_WAIT_MS) break;
        const uint32_t d = cat_get_frequency();
        if (d != f - offs) {
            if (ms > QSY_GIVE_UP_MS)
                finish(SWR_SWEEP_FAILED, "The radio did not take the frequency.");
            break;
        }
        char gerr[sizeof s_pub.msg];
        if (!tx_band_guard_allows(d + offs, d + offs, "SWR sweep", gerr, sizeof gerr)) {
            finish(SWR_SWEEP_FAILED, gerr);
            break;
        }
        s_nsmp = 0;
        s_asked = false;
        s_pub.keyed = true;
        esp_timer_start_once(s_safety, SAFETY_US);
        if (s_carrier) {
            tune_carrier_key(true);
        } else {
            cat_request_mode("TUNE");
            ui_update_mode("TUNE");
        }
        enter(P_SAMPLE);
        break;
    }

    case P_SAMPLE: {
        if (ms < KEY_SETTLE_MS) break;
        float pw = -1.0f, swr = -1.0f;
        /* Read only an answer to OUR question: before the first send the
         * buffers still hold the previous point's reading. */
        if (s_asked && cat_pwr_swr_async_read(&pw, &swr) == ESP_OK && pw > 0.0f && swr >= 1.0f
            && s_nsmp < SAMPLES)
            s_smp[s_nsmp++] = swr;
        if (s_nsmp < SAMPLES && ms < KEY_MAX_MS) {
            cat_pwr_swr_async_send();
            s_asked = true;
            break;
        }
        unkey();
        float v = s_nsmp ? median(s_smp, s_nsmp) : 0.0f;
        if (v > 99.0f) v = 99.0f;
        s_pub.swr_x100[s_pub.done] = (uint16_t)(v * 100.0f + 0.5f);
        ESP_LOGI(TAG, "%lu Hz: SWR %.2f (%d samples)",
                 (unsigned long)f, (double)v, s_nsmp);
        s_empty = s_nsmp ? 0 : s_empty + 1;
        s_pub.done++;
        if (s_empty >= MAX_EMPTY)
            finish(SWR_SWEEP_FAILED, "No power reading. Is this a band your radio covers?");
        else
            enter(P_UNKEY);
        break;
    }

    default:
        break;
    }
}

void swr_sweep_init(void)
{
    if (s_safety) return;
    const esp_timer_create_args_t a = { .callback = safety_cb, .name = "swr_sweep" };
    if (esp_timer_create(&a, &s_safety) != ESP_OK) return;
    lv_timer_create(tick, 100, NULL);
}
