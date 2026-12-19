// Upstream psk31 encoder with guarded KX3 playback.
#include "psk31_tx.h"
#include "psk31_tx_core.h"
#include "psk31_mode.h"
#include "olivia.h"
#include "olivia_mode.h"
#include "rtty_tx.h"
#include "rtty_rx.h"
#include "tx_band_guard.h"
#include "wspr_rx.h"
#include "cat/cat.h"
#include "storage/settings.h"
#include "audio/audio.h"
#include "audio/kx3_media.h"
#include "ui/ui_mode.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "psk31_tx";

#define CHUNK_MS     10
#define PEAK         0.5f          // -6 dBFS, the level measured in test P2
#define IDLE_SYMS_31 (RTTY_TX_IDLE_S * 3125 / 100)   // 31.25 Bd
#define IDLE_SYMS_63 (RTTY_TX_IDLE_S * 6250 / 100)   // F37: 62.5 Bd (same idle seconds)
#define RATE_DEFAULT 48000

static EXT_RAM_BSS_ATTR psk31_txc_t s_core;     // guarded by s_lock
static EXT_RAM_BSS_ATTR olivia_tx_t s_oliv;     // guarded by s_lock
static bool s_is_oliv;                          // fixed for the whole over
static bool s_is_63;                            // F37: likewise
static olivia_mode_t s_om;
static StaticSemaphore_t s_lock_mem;
static SemaphoreHandle_t s_lock;
static uint8_t s_addr, s_iface;
static volatile bool s_have_tx, s_keyed, s_stop;
static uint32_t s_dial;
static int      s_centre;
static volatile int s_seconds;

void psk31_tx_iface(uint8_t addr, uint8_t iface)
{
    s_addr = addr;
    s_iface = iface;
    s_have_tx = true;
}

bool psk31_tx_audio(uint8_t *addr, uint8_t *iface)
{
    *addr = s_addr;
    *iface = s_iface;
    return s_have_tx && audio_tx_ready();
}

static void lock(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutexStatic(&s_lock_mem);
    xSemaphoreTake(s_lock, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(s_lock); }

static const char *mode_name(void) { return s_is_oliv ? "Olivia TX" : "PSK31 TX"; }
// Half the RF width the band guard must allow round the centre.
static int half_width(void) { return (s_is_oliv ? s_om.bw / 2 : 0) + 40; }

// The modulator of this over. All under s_lock.
static void core_init(void)
{
    s_is_oliv = olivia_mode_active();
    if (s_is_oliv) {
        s_om = olivia_mode_get();
        olivia_tx_init(&s_oliv, RATE_DEFAULT, 1500.0f, s_om.tones, s_om.bw);
    } else {
        s_is_63 = psk31_mode_is_63();
        psk31_txc_init(&s_core, RATE_DEFAULT, 1500.0f);
        psk31_txc_set_fast(&s_core, s_is_63, RATE_DEFAULT, 1500.0f);
    }
}
static bool core_push(const char *text)
{
    return s_is_oliv ? olivia_tx_push(&s_oliv, text) : psk31_txc_push(&s_core, text);
}
static void core_end(void)
{
    if (s_is_oliv) olivia_tx_end(&s_oliv);
    else psk31_txc_end(&s_core);
}
static int core_queued(void)
{
    return s_is_oliv ? olivia_tx_queued(&s_oliv) : psk31_txc_queued(&s_core);
}
static int core_cancel(void)
{
    return s_is_oliv ? olivia_tx_cancel(&s_oliv) : psk31_txc_cancel(&s_core);
}
static void core_set_audio(int rate, float centre)
{
    if (s_is_oliv) olivia_tx_set_audio(&s_oliv, rate, centre);
    else psk31_txc_set_audio(&s_core, rate, centre);   /* keeps .fast */
}

bool psk31_tx_keyed(void) { return s_keyed; }

void psk31_tx_status(int *queued, int *centre_hz, int *seconds)
{
    lock();
    *queued = core_queued();
    unlock();
    *centre_hz = s_centre;
    *seconds = s_seconds;
}

void psk31_tx_stop(void)
{
    if (!s_keyed) return;
    s_stop = true;
    ESP_LOGI(TAG, "stop requested");
}

static void on_char(char ch, void *user) { rtty_tx_echo_put(ch); }

static int core_fill(float *out, int n)
{
    if (!s_is_oliv) return psk31_txc_fill(&s_core, out, n, s_is_63 ? IDLE_SYMS_63 : IDLE_SYMS_31, on_char, NULL);
    // Idle time in whole blocks: a block is 64 symbols of tones / bw seconds.
    const int blk_ms = 64 * 1000 * s_om.tones / s_om.bw;
    return olivia_tx_fill(&s_oliv, out, n, (RTTY_TX_IDLE_S * 1000 + blk_ms - 1) / blk_ms,
                          on_char, NULL);
}

static bool on_page(void)
{
    return ui_mode_get() == UI_MODE_RTTY &&
           rtty_variant() == (s_is_oliv ? RTTY_VAR_OLIVIA : RTTY_VAR_PSK31);
}

static int render(float *out, int n)
{
    lock();
    int got = core_fill(out, n);
    unlock();
    return got;
}

static void over_task(void *arg)
{
    char err[96] = "";
    const char *why = s_stop ? "stopped" : "queue empty";
    lock();
    core_set_audio(48000, s_centre);
    unlock();
    const kx3_media_t tx = {
        .dial = s_dial, .lo = s_dial + s_centre - half_width(),
        .hi = s_dial + s_centre + half_width(), .stop = &s_stop,
        .on_page = on_page, .fill = render, .seconds = &s_seconds
    };
    kx3_media_run(&tx, err, sizeof err);
    audio_tx_release_playback();
    lock();
    int dropped = core_cancel();
    unlock();
    if (err[0]) {
        ESP_LOGW(TAG, "%s", err);
        rtty_tx_set_error(err);
    }
    ESP_LOGI(TAG, "over ended (%s): %d s, %d chars dropped",
             err[0] ? err : why, (int)s_seconds, dropped);
    s_keyed = false;
    vTaskDelete(NULL);
}

// The quick refusals, decided on the caller so it gets the reason at once.
static esp_err_t start_over(char *err, size_t err_len)
{
    char call[16]; settings_get_my_callsign(call, sizeof call);
    if (!call[0])                   { snprintf(err, err_len, "no callsign set"); return ESP_ERR_INVALID_STATE; }
    if (settings_get_sim_mode_en()) { snprintf(err, err_len, "simulation mode is on"); return ESP_ERR_INVALID_STATE; }
    if (!cat_is_ready())            { snprintf(err, err_len, "no radio connected"); return ESP_ERR_INVALID_STATE; }
    if (!s_have_tx || !audio_tx_ready())                 { snprintf(err, err_len, "no USB audio out on the radio"); return ESP_ERR_INVALID_STATE; }
    if (cat_poll_held_by_other(CAT_HOLD_TX_BURST)) {
        snprintf(err, err_len, "another transmission holds the radio"); return ESP_ERR_INVALID_STATE;
    }
    if (wspr_rx_running())          { snprintf(err, err_len, "WSPR is running"); return ESP_ERR_INVALID_STATE; }
    rtty_rx_status_t rs; rtty_rx_status(&rs);
    if (!rs.cfg.on)                 { snprintf(err, err_len, "the digital-text page is not open"); return ESP_ERR_INVALID_STATE; }
    // The AFC offset counts only while it sits on a signal.
    s_centre = rs.cfg.offset_hz + (rs.afc_held ? (int)lroundf(rs.afc_hz) : 0);
    uint32_t dial = cat_get_frequency();
    if (!dial)                      { snprintf(err, err_len, "no dial reading from the radio"); return ESP_ERR_INVALID_STATE; }
    if (!tx_band_guard_allows(dial + (uint32_t)(s_centre - half_width()),
                              dial + (uint32_t)(s_centre + half_width()),
                              mode_name(), err, err_len)) return ESP_ERR_INVALID_STATE;

    if (s_centre - half_width() < 100 || s_centre + half_width() > 4000 ||
        !on_page() || !cat_kx3_data_a_fresh() || !audio_tx_claim_playback()) {
        snprintf(err, err_len, "Check KX3 DATA A, positive audio range and USB playback");
        return ESP_ERR_INVALID_STATE;
    }
    s_dial = dial;
    s_stop = false;
    s_seconds = 0;
    s_keyed = true;
    rtty_tx_echo_reset();
    if (xTaskCreatePinnedToCore(over_task, "psk31_tx", 6144, NULL, 9, NULL, 1) != pdPASS) {
        s_keyed = false;
        audio_tx_release_playback();
        snprintf(err, err_len, "could not start the task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t psk31_tx_send(const char *text, bool end, char *err, size_t err_len)
{
    if (!text) text = "";
    lock();
    bool was_keyed = s_keyed;
    if (!was_keyed) core_init();
    bool ok = core_push(text);
    if (ok && end) core_end();
    unlock();
    if (!ok) { snprintf(err, err_len, "TX buffer full"); return ESP_ERR_NO_MEM; }
    if (was_keyed) return ESP_OK;
    esp_err_t e = start_over(err, err_len);
    if (e != ESP_OK) {
        lock();
        core_cancel();
        unlock();
    }
    return e;
}
