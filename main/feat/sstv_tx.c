// Upstream sstv encoder with guarded KX3 playback.
#include "voice_tx.h"
#include "sstv_tx.h"
#include "sstv_enc.h"
#include "sstv_rx.h"
#include "olivia_mode.h"
#include "psk31_tx.h"
#include "rtty_tx.h"
#include "rtty_rx.h"
#include "tx_band_guard.h"
#include "wspr_rx.h"
#include "cat/cat.h"
#include "storage/settings.h"
#include "audio/audio.h"
#include "audio/kx3_media.h"
#include "ui/ui_mode.h"

#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "sstv_tx";

#define RATE_MAX     48000
#define RF_LO        1100           // audio range the band guard must allow
#define RF_HI        2400
#define MIN_DIAL     14000000       // upstream transmit floor for this port

static EXT_RAM_BSS_ATTR uint8_t s_card[SSTV_W * SSTV_H * 3];
static EXT_RAM_BSS_ATTR sstv_enc_t s_enc;
static volatile bool s_keyed, s_stop;
static volatile int s_seconds;
static uint32_t s_dial;
static char s_err[96];

bool sstv_tx_keyed(void) { return s_keyed; }
int  sstv_tx_seconds(void) { return s_seconds; }
const char *sstv_tx_error(void) { return s_err; }

void sstv_tx_stop(void)
{
    if (!s_keyed) return;
    s_stop = true;
    ESP_LOGI(TAG, "stop requested");
}

static bool on_page(void)
{
    return s_keyed && ui_mode_get() == UI_MODE_RTTY && rtty_variant() == RTTY_VAR_SSTV;
}
static int render(float *out, int n) { return sstv_enc_fill(&s_enc, out, n); }

static void over_task(void *arg)
{
    const kx3_media_t tx = {
        .dial = s_dial, .lo = s_dial + RF_LO, .hi = s_dial + RF_HI,
        .stop = &s_stop, .on_page = on_page, .fill = render, .seconds = &s_seconds
    };
    kx3_media_run(&tx, s_err, sizeof s_err);
    ESP_LOGI(TAG, "SSTV ended (%s)", s_err[0] ? s_err : "picture sent");
    audio_tx_release_playback();
    s_keyed = false;
    vTaskDelete(NULL);
}

bool sstv_tx_compose(const char *name, int mode, uint8_t *rgb)
{
    if (mode < 0 || mode >= SSTV_NMODES || !sstv_rx_name_ok(name)) return false;
    char call[16]; settings_get_my_callsign(call, sizeof call);
    char grid[12]; settings_get_my_grid(grid, sizeof grid);
    const int lines = sstv_modes[mode].lines;
    if (!strcmp(name, "card")) { sstv_card_draw(rgb, lines, call, grid); return true; }
    uint16_t *pix = heap_caps_calloc(SSTV_W * SSTV_H, 2, MALLOC_CAP_SPIRAM);
    int rows = 0;
    const bool ok = pix && sstv_rx_load(name, pix, &rows);
    // A Robot 36 picture is 240 lines high, the others 256: fit to the mode.
    const int high = rows > 240 ? 256 : 240;
    for (int y = 0; ok && y < lines; y++) {
        const uint16_t *s = pix + (size_t)(y * high / lines) * SSTV_W;
        for (int x = 0; x < SSTV_W; x++, rgb += 3) {
            rgb[0] = (uint8_t)((s[x] >> 11) * 255 / 31);
            rgb[1] = (uint8_t)(((s[x] >> 5) & 63) * 255 / 63);
            rgb[2] = (uint8_t)((s[x] & 31) * 255 / 31);
        }
    }
    if (ok) sstv_card_stamp(rgb - (size_t)lines * SSTV_W * 3, lines, call);   // our call on it
    free(pix);
    return ok;
}

esp_err_t sstv_tx_send(const char *name, int mode, char *err, size_t err_len)
{
    if (mode != SSTV_R36 && mode != SSTV_M1 && mode != SSTV_S1) {
        snprintf(err, err_len, "Unsupported SSTV transmit mode");
        return ESP_ERR_INVALID_ARG;
    }
    if (s_keyed)                    { snprintf(err, err_len, "already sending"); return ESP_ERR_INVALID_STATE; }
    char call[16]; settings_get_my_callsign(call, sizeof call);
    if (!call[0])                   { snprintf(err, err_len, "no callsign set"); return ESP_ERR_INVALID_STATE; }
    if (settings_get_sim_mode_en()) { snprintf(err, err_len, "simulation mode is on"); return ESP_ERR_INVALID_STATE; }
    if (!cat_is_ready())            { snprintf(err, err_len, "no radio connected"); return ESP_ERR_INVALID_STATE; }
    uint8_t addr, iface;
    if (!psk31_tx_audio(&addr, &iface)) { snprintf(err, err_len, "no USB audio out on the radio"); return ESP_ERR_INVALID_STATE; }
    if (rtty_tx_keyed() || voice_tx_sending() >= 0 || cat_poll_held_by_other(CAT_HOLD_TX_BURST)) {
        snprintf(err, err_len, "another transmission holds the radio"); return ESP_ERR_INVALID_STATE;
    }
    if (wspr_rx_running())          { snprintf(err, err_len, "WSPR is running"); return ESP_ERR_INVALID_STATE; }
    if (ui_mode_get() != UI_MODE_RTTY || rtty_variant() != RTTY_VAR_SSTV || !cat_kx3_data_a_fresh()) {
        snprintf(err, err_len, "Open SSTV with the KX3 in DATA A");
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t dial = cat_get_frequency();
    if (dial < MIN_DIAL)            { snprintf(err, err_len, "SSTV transmit is 14 MHz and up"); return ESP_ERR_INVALID_STATE; }
    if (!tx_band_guard_allows(dial + RF_LO, dial + RF_HI, "SSTV TX", err, err_len))
        return ESP_ERR_INVALID_STATE;

    if (!audio_tx_claim_playback()) {
        snprintf(err, err_len, "USB audio busy");
        return ESP_ERR_INVALID_STATE;
    }
    s_dial = dial;
    if (!sstv_tx_compose(name, mode, s_card)) {
        audio_tx_release_playback();
        snprintf(err, err_len, "could not read the picture");
        return ESP_ERR_NOT_FOUND;
    }
    sstv_enc_init(&s_enc, mode, s_card, RATE_MAX);
    s_stop = false;
    s_seconds = 0;
    s_err[0] = 0;
    s_keyed = true;
    if (xTaskCreatePinnedToCore(over_task, "sstv_tx", 6144, NULL, 9, NULL, 1) != pdPASS) {
        s_keyed = false;
        audio_tx_release_playback();
        snprintf(err, err_len, "could not start the task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
