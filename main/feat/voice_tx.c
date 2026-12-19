// F17b voice playback uses the KX3 SSB guard.
#include "voice_tx.h"

#include <stdio.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "audio/rx_audio.h"
#include "cat/cat.h"
#include "psk31_tx.h"
#include "rtty_tx.h"
#include "sstv_tx.h"
#include "storage/settings.h"
#include "tx_band_guard.h"
#include "audio/audio.h"
#include "audio/kx3_media.h"
#include "ui/ui_mode.h"
#include "wspr_rx.h"

static const char *TAG = "voice_tx";

#define RATE_MAX 48000
#define AF_LO        200           // audio range the band guard must allow
#define AF_HI        3000

typedef struct { int16_t *s; int n, rate, peak; } clip_t;   // mono, PSRAM

static volatile int  s_slot = -1;
static volatile bool s_stop, s_listening;
static clip_t        s_clip;
#include "voice_resample.inc"
static EXT_RAM_BSS_ATTR float s_vr[VR_PHASES + 1][VR_TAPS];
static char          s_err[96];

const char *voice_tx_name(int slot)
{
    static const char *const n[VOICE_SLOTS] = { "CQ", "Report", "QRZ", "73" };
    return (slot >= 0 && slot < VOICE_SLOTS) ? n[slot] : "?";
}

void voice_tx_path(int slot, char *out, size_t len)
{
    snprintf(out, len, VOICE_DIR "/%d.wav", slot + 1);
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* Finds the fmt and data chunks. Reads from the open file, leaves it at data. */
static bool wav_info(FILE *f, int *rate, int *ch, uint32_t *bytes)
{
    uint8_t h[12], c[8], fmt[16];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return false;
    bool have_fmt = false;
    while (fread(c, 1, 8, f) == 8) {
        uint32_t n = le32(c + 4);
        if (!memcmp(c, "data", 4)) { *bytes = n; return have_fmt; }
        if (!memcmp(c, "fmt ", 4) && n >= 16) {
            if (fread(fmt, 1, 16, f) != 16) return false;
            *ch   = le16(fmt + 2);
            *rate = (int)le32(fmt + 4);
            have_fmt = le16(fmt) == 1 && le16(fmt + 14) == 16 && (*ch == 1 || *ch == 2) &&
                       *rate >= 8000 && *rate <= RATE_MAX;
            n -= 16;
        }
        if (fseek(f, n + (n & 1), SEEK_CUR)) return false;
    }
    return false;
}

int voice_tx_seconds(int slot)
{
    char path[64];
    voice_tx_path(slot, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    int rate = 0, ch = 0, secs = 0;
    uint32_t bytes = 0;
    if (wav_info(f, &rate, &ch, &bytes) && bytes)
        secs = (int)((bytes + (uint32_t)rate * ch * 2 - 1) / ((uint32_t)rate * ch * 2));
    fclose(f);
    return secs;
}

/* The whole message goes to PSRAM before anything is keyed, so a slow card
 * cannot make a gap on the air. */
static bool load(int slot, clip_t *out)
{
    char path[64];
    voice_tx_path(slot, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    int rate = 0, ch = 0;
    uint32_t bytes = 0;
    bool ok = wav_info(f, &rate, &ch, &bytes);
    int frames = ok ? (int)(bytes / (ch * 2)) : 0;
    if (frames > rate * VOICE_MAX_S) frames = rate * VOICE_MAX_S;
    int16_t *s = frames > 0 ? heap_caps_malloc((size_t)frames * ch * 2, MALLOC_CAP_SPIRAM) : NULL;
    ok = s && fread(s, ch * 2, frames, f) == (size_t)frames;
    fclose(f);
    if (!ok) { heap_caps_free(s); return false; }
    int peak = 1;
    for (int i = 0; i < frames; i++) {
        if (ch == 2) s[i] = (int16_t)((s[2 * i] + s[2 * i + 1]) / 2);
        int a = s[i] < 0 ? -s[i] : s[i];
        if (a > peak) peak = a;
    }
    *out = (clip_t){ .s = s, .n = frames, .rate = rate, .peak = peak };
    return true;
}

bool voice_tx_store(int slot, const uint8_t *wav, size_t len)
{
    if (slot < 0 || slot >= VOICE_SLOTS || len < 44 || len > VOICE_MAX_BYTES) return false;
    if (slot == s_slot || memcmp(wav, "RIFF", 4)) return false;
    char path[64], tmp[72];
    voice_tx_path(slot, path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    mkdir("/sdcard/qmx-panadapter", 0777);
    mkdir(VOICE_DIR, 0777);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(wav, 1, len, f) == len;
    ok = fclose(f) == 0 && ok;
    /* Check it before it replaces a good message. */
    if (ok) {
        FILE *r = fopen(tmp, "rb");
        int rate, ch;
        uint32_t bytes = 0;
        ok = r && wav_info(r, &rate, &ch, &bytes) && bytes > 0;
        if (r) fclose(r);
    }
    if (ok) { remove(path); ok = rename(tmp, path) == 0; }
    if (!ok) remove(tmp);
    return ok;
}

/* USB or LSB only: the message is speech, and no other mode may carry it. */
static bool sideband(uint32_t dial, uint32_t *lo, uint32_t *hi, char *err, size_t err_len)
{
    const char *m = cat_get_mode_str();
    if (!dial || !m) return false;
    if (!strcmp(m, "USB"))      { *lo = dial + AF_LO; *hi = dial + AF_HI; return true; }
    if (!strcmp(m, "LSB"))      { *lo = dial - AF_HI; *hi = dial - AF_LO; return true; }
    snprintf(err, err_len, "set the radio to USB or LSB first");
    return false;
}

static uint32_t s_voice_dial;
static char s_voice_side;
static int64_t s_pos;

static bool on_page(void) { return ui_mode_get() == UI_MODE_PANADAPTER && s_slot >= 0; }

static int render(float *out, int n)
{
    int i = 0;
    for (; i < n; ++i, ++s_pos) {
        int64_t x = s_pos * s_clip.rate;
        int k = (int)(x / 48000);
        if (k + 1 >= s_clip.n) break;
        out[i] = vr_at(s_vr, s_clip.s, s_clip.n, k, (float)(x % 48000) / 48000) / s_clip.peak;
    }
    return i;
}

static void over_task(void *arg)
{
    char err[96] = "";
    float step = (float)s_clip.rate / 48000;
    vr_init(s_vr, step > 1.0f ? 0.47f / step : 0.47f);
    s_pos = 0;
    bool lsb = s_voice_side == '1';
    const kx3_media_t tx = {
        .dial = s_voice_dial, .ssb = s_voice_side,
        .lo = lsb ? s_voice_dial - AF_HI : s_voice_dial + AF_LO,
        .hi = lsb ? s_voice_dial - AF_LO : s_voice_dial + AF_HI,
        .stop = &s_stop, .on_page = on_page, .fill = render
    };
    kx3_media_run(&tx, err, sizeof err);
    audio_tx_release_playback();
    heap_caps_free(s_clip.s);
    s_clip.s = NULL;
    snprintf(s_err, sizeof s_err, "%s", err);
    ESP_LOGI(TAG, "over ended (%s)", err[0] ? err : s_stop ? "stopped" : "message sent");
    s_slot = -1;
    vTaskDelete(NULL);
}

esp_err_t voice_tx_send(int slot, char *err, size_t err_len)
{
    if (slot < 0 || slot >= VOICE_SLOTS) return ESP_ERR_INVALID_ARG;
    if (s_slot >= 0)                  { snprintf(err, err_len, "already sending"); return ESP_ERR_INVALID_STATE; }
    char call[16]; settings_get_my_callsign(call, sizeof call);
    if (!call[0])                     { snprintf(err, err_len, "no callsign set"); return ESP_ERR_INVALID_STATE; }
    if (settings_get_sim_mode_en())   { snprintf(err, err_len, "simulation mode is on"); return ESP_ERR_INVALID_STATE; }
    if (!cat_is_ready())              { snprintf(err, err_len, "no radio connected"); return ESP_ERR_INVALID_STATE; }
    uint8_t addr, iface;
    if (!psk31_tx_audio(&addr, &iface)) { snprintf(err, err_len, "no USB audio out on the radio"); return ESP_ERR_INVALID_STATE; }
    if (rtty_tx_keyed() || sstv_tx_keyed() || cat_poll_held_by_other(CAT_HOLD_TX_BURST)) {
        snprintf(err, err_len, "another transmission holds the radio"); return ESP_ERR_INVALID_STATE;
    }
    if (wspr_rx_running())            { snprintf(err, err_len, "WSPR is running"); return ESP_ERR_INVALID_STATE; }
    uint32_t lo, hi;
    const uint32_t dial = cat_get_frequency();
    if (!sideband(dial, &lo, &hi, err, err_len)) return ESP_ERR_INVALID_STATE;
    if (!tx_band_guard_allows(lo, hi, "Voice TX", err, err_len)) return ESP_ERR_INVALID_STATE;
    if (ui_mode_get() != UI_MODE_PANADAPTER || !audio_tx_claim_playback()) {
        snprintf(err, err_len, "Open the panadapter and check USB playback");
        return ESP_ERR_INVALID_STATE;
    }
    s_voice_dial = dial;
    s_voice_side = hi < s_voice_dial ? '1' : '2';
    if (!load(slot, &s_clip)) { audio_tx_release_playback(); snprintf(err, err_len, "no message in this slot"); return ESP_ERR_NOT_FOUND; }
    s_stop = false;
    s_err[0] = 0;
    s_slot = slot;
    if (xTaskCreatePinnedToCore(over_task, "voice_tx", 6144, NULL, 9, NULL, 1) != pdPASS) {
        s_slot = -1;
        heap_caps_free(s_clip.s);
        s_clip.s = NULL;
        audio_tx_release_playback();
        snprintf(err, err_len, "could not start the task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void voice_tx_stop(void)
{
    if (s_slot >= 0) { s_stop = true; ESP_LOGI(TAG, "stop requested"); }
}

int voice_tx_sending(void) { return s_slot; }
const char *voice_tx_error(void) { return s_err; }

static void listen_task(void *arg)
{
    clip_t *c = arg;
    /* The speaker runs at 48 kHz stereo (the DSP rate). */
    int16_t out[480 * 2];
    const float step = (float)c->rate / 48000.0f;
    const long total = (long)((float)c->n / step);
    for (long pos = 0; pos < total && rx_audio_aux_active(); ) {
        int i = 0;
        for (; i < 480 && pos < total; i++, pos++) {
            int k = (int)(pos * step);
            out[2 * i] = out[2 * i + 1] = c->s[k < c->n ? k : c->n - 1];
        }
        if (rx_audio_aux_write(out, i) != i) break;
    }
    rx_audio_aux_claim(false);
    heap_caps_free(c->s);
    heap_caps_free(c);
    s_listening = false;
    vTaskDelete(NULL);
}

bool voice_tx_listen(int slot)
{
    if (s_listening || rx_audio_aux_active()) return false;
    clip_t *c = heap_caps_malloc(sizeof *c, MALLOC_CAP_SPIRAM);
    if (!c || !load(slot, c)) { heap_caps_free(c); return false; }
    s_listening = true;
    if (!rx_audio_aux_claim(true) ||
        xTaskCreatePinnedToCore(listen_task, "voice_play", 6144, c, 5, NULL, 1) != pdPASS) {
        rx_audio_aux_claim(false);
        heap_caps_free(c->s);
        heap_caps_free(c);
        s_listening = false;
        return false;
    }
    return true;
}
