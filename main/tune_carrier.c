// A DiGi carrier at low power for Antenna Tune and the SWR sweep.
// See tune_carrier.h for why and for the measurement.

#include "tune_carrier.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "adif/adif_log.h"
#include "cat/cat.h"
#include "feat/psk31_tx.h"
#include "feat/sstv_tx.h"
#include "ft8_tx.h"
#include "rtty_tx.h"
#include "storage/settings.h"
#include "tx_band_guard.h"
#include "ui/power_cal_modal.h"
#include "ui/ui.h"
#include "util/psram_task.h"
#include "wspr_rx.h"
#include "wspr_tx.h"

static const char *TAG = "tunecar";

#define TARGET_W_X100    100     /* aim for 1.0 W: PC; still reads it to 5 % */
#define UNCAL_V_X10       60     /* band not calibrated: 6.0 V, 1 W on the bench */
#define TA_RESEND_MS     500     /* 1_05_001 holds one TA for 5 s; older ones drop it */
#define REKEY_MS        1500     /* no power this long: the SWR protection tripped */
#define CONFIRM_MS      3500
#define TICK_MS           20

static volatile tune_carrier_state_t s_state = TUNE_CAR_OFF;
static volatile bool s_stop, s_want_key;
static bool          s_key_now;
static uint32_t      s_max_key_ms, s_band_hz;
static volatile int64_t s_key_ms;           /* 0 = not keyed */
static char          s_what[24];
static char          s_err[160];
static char          s_prior_mode[8];
static uint16_t      s_restore_x10;      /* 0 = the voltage was not changed */
static portMUX_TYPE  s_mux = portMUX_INITIALIZER_UNLOCKED;

/* MD8; is proven on 1_04_004 to 1_04_010 and stays in use there. It gives no
 * RF on 1_05_001 (measured) and on 1_04_017 (issue 39). 1_04_012 to 1_04_016
 * are not tested; the radio's own change list has Tune faults in 012 and 015,
 * so they use this carrier too. Not 1_04_011: TX; + TA gives no RF there
 * (measured 2026-09-20, docs/qmx-1_04-cat-comparison.md). */
bool tune_carrier_needed(void)
{
    return !cat_is_qdx() && cat_qmx_fw_at_least(1, 4, 12);
}

tune_carrier_state_t tune_carrier_state(void) { return s_state; }
bool tune_carrier_active(void)                { return s_state != TUNE_CAR_OFF; }
const char *tune_carrier_error(void)          { return s_err; }

bool tune_carrier_tuning(void)
{
    return s_key_now && !s_stop && s_state != TUNE_CAR_OFF && s_state != TUNE_CAR_CLOSING;
}

int tune_carrier_left_s(void)
{
    const int64_t t0 = s_key_ms;
    int64_t left = s_max_key_ms;
    if (t0) left -= esp_timer_get_time() / 1000 - t0;
    return left > 0 ? (int)((left + 999) / 1000) : 0;
}

void tune_carrier_key(bool down)              { s_want_key = down; }
void tune_carrier_stop(void)                  { s_stop = true; }

static const char *blocked(void)
{
    if (!cat_is_ready())         return "The radio is not connected.";
    if (cat_user_pause_active()) return "Radio released - take it back first.";
    if (ft8_tx_get_status(NULL, 0, NULL) != FT8_TX_IDLE ||
        wspr_tx_get_status(NULL, 0, NULL) != WSPR_TX_IDLE ||
        rtty_tx_keyed() || psk31_tx_keyed() || sstv_tx_keyed())
        return "A transmission is armed or running.";
    if (power_cal_sweep_active()) return "Calibrate Power is running.";
    return NULL;
}

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

/* ---- PA voltage --------------------------------------------------------- */

static uint16_t pick_voltage(void)
{
    static uint16_t w[PWRCAL_STEPS], v[PWRCAL_STEPS];
    const char *band = adif_log_band_for_freq(s_band_hz);
    const int n = (band && band[0]) ? power_cal_list_watts(band, w, v, PWRCAL_STEPS) : 0;
    uint16_t best = UNCAL_V_X10;
    int best_d = 1 << 30;
    for (int i = 0; i < n; i++) {
        const int d = w[i] > TARGET_W_X100 ? w[i] - TARGET_W_X100 : TARGET_W_X100 - w[i];
        if (w[i] > 0 && d < best_d) { best_d = d; best = v[i]; }
    }
    const uint16_t cap = settings_get_pa_ceiling_x10();
    return (cap && best > cap) ? cap : best;
}

/* An MM write is sometimes refused, so send it again until it reads back. */
static bool write_voltage(uint16_t x10, int tries, bool until_stop)
{
    for (int i = 0; i < tries; i++) {
        cat_request_pa_voltage_x10(x10);
        const int64_t t0 = now_ms();
        while (now_ms() - t0 < CONFIRM_MS) {
            vTaskDelay(pdMS_TO_TICKS(50));
            if (until_stop && s_stop) return false;
            if (!cat_is_ready()) return false;
            /* Until the read-back lands, the cache is the value before the write. */
            if (cat_pa_voltage_settled() && cat_get_pa_voltage_x10() == (int16_t)x10) return true;
        }
    }
    return false;
}

static bool lower_voltage(void)
{
    /* On the WSPR page the declared power is set already, and WSPR owns it. */
    if (wspr_rx_owns_pa()) return true;

    int16_t cur = cat_get_pa_voltage_x10();
    if (cur < 0) {
        cat_query_pa_voltage();
        for (int i = 0; i < 40 && !s_stop && (cur = cat_get_pa_voltage_x10()) < 0; i++)
            vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (s_stop) return false;
    if (cur < 0) {
        /* Without the old value it cannot be put back. */
        snprintf(s_err, sizeof s_err, "The radio did not report its Max. PA voltage.");
        return false;
    }
    const uint16_t low = pick_voltage();
    if (cur <= (int16_t)low) return true;

    /* The WSPR restore record serves here too: it is in NVS, and
     * wspr_pa_decl_restore_check() acts on it after a reset. An older record
     * that still applies holds the true original value. */
    uint16_t before = (uint16_t)cur, owed, ours;
    if (settings_get_wspr_decl_restore(&owed, &ours) && ours == (uint16_t)cur) before = owed;
    settings_set_wspr_decl_restore(before, low);
    (void)settings_urgent_sync(500);
    s_restore_x10 = before;
    ESP_LOGI(TAG, "Max. PA voltage %d.%d -> %u.%u V for %s", cur / 10, cur % 10,
             low / 10, low % 10, s_what);
    if (write_voltage(low, 2, true)) return true;
    if (!s_stop) snprintf(s_err, sizeof s_err, "The radio did not take the low power setting.");
    return false;
}

static void restore_voltage(void)
{
    if (!s_restore_x10) return;
    /* WSPR started meanwhile: it set its own voltage and keeps the record. */
    if (wspr_rx_owns_pa()) { s_restore_x10 = 0; return; }
    if (write_voltage(s_restore_x10, 3, false)) {
        settings_set_wspr_decl_restore(0, 0);
        ESP_LOGI(TAG, "Max. PA voltage %u.%u V restored", s_restore_x10 / 10, s_restore_x10 % 10);
    } else {
        /* The record stays, so the restore check tries again on its own. */
        ESP_LOGE(TAG, "Max. PA voltage %u.%u V NOT confirmed restored",
                 s_restore_x10 / 10, s_restore_x10 % 10);
        ui_toast_alert_ms("Tune: the transmit power is not restored yet. Check Output power.", 15000);
    }
    s_restore_x10 = 0;
}

/* ---- the key ------------------------------------------------------------ */

static void send_tone(void)
{
    cat_send_raw_cmd("TA%u;", (unsigned)TUNE_CARRIER_TONE_HZ);
}

static bool key_down(void)
{
    /* ⛔ BAND GUARD (T48): the RF is dial + tone. */
    const uint32_t rf = cat_get_frequency() + TUNE_CARRIER_TONE_HZ;
    if (!tx_band_guard_allows(rf, rf, s_what, s_err, sizeof s_err)) return false;
    if (cat_send_raw_cmd("TX;") != ESP_OK) {
        snprintf(s_err, sizeof s_err, "The radio did not take the transmit command.");
        return false;
    }
    send_tone();       /* TX; alone gives no RF in DiGi */
    return true;
}

/* Safe to send when nothing is keyed. */
static void key_up(void)
{
    for (int i = 0; i < 3 && cat_send_raw_cmd("TA0;") != ESP_OK; i++) vTaskDelay(pdMS_TO_TICKS(30));
    for (int i = 0; i < 5; i++) {
        if (cat_send_raw_cmd("RX;") == ESP_OK) return;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    cat_request_force_rx();
}

static bool enter_digi(void)
{
    cat_request_mode("DiGi");
    const int64_t t0 = now_ms();
    while (strcmp(cat_get_mode_str(), "DiGi") != 0) {
        if (s_stop) return false;
        if (now_ms() - t0 > CONFIRM_MS) {
            snprintf(s_err, sizeof s_err, "The radio did not confirm DiGi mode.");
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
    }
    return true;
}

static void run(void)
{
    bool    keyed = false;
    int64_t t_key = 0, t_ta = 0, t_power = 0;
    uint32_t dial = 0;

    s_state = TUNE_CAR_READY;
    if (s_key_now) s_want_key = true;

    while (!s_stop) {
        const char *why = blocked();
        if (why) { snprintf(s_err, sizeof s_err, "%s", why); break; }
        const int64_t t = now_ms();

        if (s_want_key && !keyed) {
            dial = cat_get_frequency();
            keyed = true;                  /* before TX;, so every exit unkeys */
            if (!key_down()) break;
            t_key = t_ta = t_power = t;
            s_key_ms = t;
            if (s_key_now) {
                cat_tune_poll_set_active(true);
                ui_update_mode("TUNE");    /* tell the room that it transmits */
            }
            s_state = TUNE_CAR_KEYED;
        } else if (!s_want_key && keyed) {
            key_up();
            keyed = false;
            s_state = TUNE_CAR_READY;
        }

        if (keyed) {
            if (t - t_key > (int64_t)s_max_key_ms) {
                snprintf(s_err, sizeof s_err, "Tune timed out - exited automatically");
                break;
            }
            if (cat_get_frequency() != dial) {
                snprintf(s_err, sizeof s_err, "The dial moved - the carrier is off.");
                break;
            }
            if (t - t_ta >= TA_RESEND_MS) { send_tone(); t_ta = t; }
            /* A bad antenna can trip the radio's SWR protection, which stops
             * the RF until the next key-down. Tuning needs the carrier. */
            if (s_key_now && t - t_power >= REKEY_MS) {
                float pw = -1.0f, swr = -1.0f;
                t_power = t;
                if (cat_pwr_swr_async_read(&pw, &swr) == ESP_OK && pw <= 0.0f) {
                    ESP_LOGW(TAG, "no power (SWR %.2f) - keying again", (double)swr);
                    key_up();
                    vTaskDelay(pdMS_TO_TICKS(100));
                    if (s_stop) break;
                    if (!key_down()) break;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
    }
    if (keyed) key_up();
    s_key_ms = 0;
}

static void tune_carrier_task(void *arg)
{
    (void)arg;
    const bool ok = lower_voltage() && enter_digi();
    if (ok) run();
    s_state = TUNE_CAR_CLOSING;
    if (s_key_now) cat_tune_poll_set_active(false);
    cat_request_mode(s_prior_mode);
    if (s_key_now) ui_update_mode(s_prior_mode);
    restore_voltage();
    ESP_LOGW(TAG, "%s: session ended%s%s", s_what, s_err[0] ? ": " : "", s_err);
    if (s_key_now && s_err[0]) ui_tune_report(s_err);   /* a sweep reports its own */
    s_state = TUNE_CAR_OFF;
    psram_task_park();
}

bool tune_carrier_start(const char *what, uint32_t band_hz, bool key_now,
                        uint32_t max_key_ms, char *err, size_t err_len)
{
    if (err && err_len) err[0] = 0;
    const char *why = blocked();
    bool mine = false;
    if (!why) {
        portENTER_CRITICAL(&s_mux);
        if (s_state == TUNE_CAR_OFF) { s_state = TUNE_CAR_PREPARING; mine = true; }
        portEXIT_CRITICAL(&s_mux);
        if (!mine) why = tune_carrier_tuning() ? "Antenna Tune is running already."
                       : "The last tune is still ending - try again in a moment.";
    }
    if (why) {
        if (err && err_len) snprintf(err, err_len, "%s", why);
        return false;
    }
    const char *cur = cat_get_mode_str();
    snprintf(s_prior_mode, sizeof s_prior_mode, "%s",
             (cur[0] && strcmp(cur, "TUNE") != 0) ? cur : "USB");
    snprintf(s_what, sizeof s_what, "%s", what);
    s_err[0]      = 0;
    s_stop        = false;
    s_want_key    = false;
    s_key_now     = key_now;
    s_max_key_ms  = max_key_ms;
    s_band_hz     = band_hz;
    s_key_ms      = 0;
    s_restore_x10 = 0;
    (void)psram_task_reap();
    if (!psram_task_create_reapable(tune_carrier_task, "tune_car", 6144, NULL, 4, 1)) {
        s_state = TUNE_CAR_OFF;
        if (err && err_len) snprintf(err, err_len, "Not enough memory to start.");
        return false;
    }
    return true;
}
