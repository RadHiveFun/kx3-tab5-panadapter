#include "qdx_usb_tx.h"
#include "cat.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_attr.h"   // EXT_RAM_BSS_ATTR
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <math.h>
#include <string.h>

static const char *TAG = "qdx_usb_tx";

/* Mini-FT8's proven sizes: a small driver ring (about 14 ms of audio) keeps
 * the tone timing tight, and 288-frame (6 ms) writes keep it fed. */
/* 24 KB = about 83 ms of audio (2026-11-18): the 4 KB (14 ms) ring still
 * ran dry during WiFi/USB-task stalls. The driver takes it with
 * malloc(), which is PSRAM here (see sdkconfig.defaults). */
#define SPK_BUFFER_SIZE      24000u
#define SPK_BUFFER_THRESHOLD   600u
#define SPK_FRAME_BYTES          6u   /* L + R, 24-bit little-endian each */
#define SPK_BLOCK_FRAMES       288u
#define SPK_WRITE_TIMEOUT_MS   200u
#define SPK_MAX_SYMBOLS        256
/* The writer must outrun the display and FFT on its core, or the 14 ms ring
 * runs dry and the QDX gets gaps: on the bench at the FT8 task's priority 1
 * a 12.64 s frame took 16.24 s (2026-11-18). Mini-FT8's writer runs at 5. */
#define SPK_WRITER_PRIORITY      5
/* The USB UAC Host task while a TX stream plays (build 13). Above the
 * priority 6-7 that taskLVGL and audio_task were measured at in the stalls,
 * below usb_lib's 10. See uac_host_tx_task_boost(). */
#define SPK_UAC_TASK_TX_PRIORITY 8
/* Hard stop: nominal frame length plus this, so a slow stream can never run
 * the transmission into the next slot. */
#define SPK_OVERRUN_LIMIT_MS   700
/* Tone level, percent of 24-bit full scale - runtime A/B (2026-11-18):
 * 89 % gave a steady 3.0 W (6eae826b); full scale with Tune gave 0.1 W
 * (b3fd62b9, together with the RX suspension). Default 100: every QDX
 * guide says drive it at full level (Pwr slider and OS volume at 100 %). */
static volatile int s_amp_pct = 100;   /* full scale: the QDX guidance (user, 2026-11-18) */
static int s_sine_amp_pct = -1;   /* level the table was built for */
/* The QDX's playback VOLUME control (UAC feature unit), 0..100 - not the
 * sample level above (2026-11-18). On a PC this is the OS output volume,
 * and the advice for a QDX is 100 %: the radio scales its input by it.
 * The Tab5 never set it, so the QDX ran at its power-up volume. Applied at
 * claim time and again before every frame; -1 = leave it alone. */
static volatile int s_vol_pct = 100;
/* A control the QDX answered ESP_ERR_NOT_SUPPORTED for is not asked again
 * until the next claim (2026-11-19). The QDX has a mute control but no
 * volume control, and every volume call made the UAC component log two
 * E-lines - six per frame. Reset at claim: a different device may have one. */
static bool s_vol_unsupported;
static bool s_mute_unsupported;

static void note_unsupported(esp_err_t e, bool *flag)
{
    if (e == ESP_ERR_NOT_SUPPORTED) *flag = true;
}

/* verbose: the claim-time report. Per frame it logs only a real failure. */
static void apply_volume(uac_host_device_handle_t dev, const char *when, bool verbose)
{
    if (!dev || s_vol_pct < 0) return;
    bool m0 = false, m1 = true; uint8_t v0 = 0, v1 = 0;
    esp_err_t gm = ESP_ERR_NOT_SUPPORTED, sm = ESP_ERR_NOT_SUPPORTED, rm = ESP_ERR_NOT_SUPPORTED;
    esp_err_t gv = ESP_ERR_NOT_SUPPORTED, sv = ESP_ERR_NOT_SUPPORTED, rv = ESP_ERR_NOT_SUPPORTED;
    if (!s_mute_unsupported) {
        if (verbose) gm = uac_host_device_get_mute(dev, &m0);
        sm = uac_host_device_set_mute(dev, false);
        note_unsupported(sm, &s_mute_unsupported);
        if (verbose && !s_mute_unsupported) rm = uac_host_device_get_mute(dev, &m1);
    }
    if (!s_vol_unsupported) {
        if (verbose) { gv = uac_host_device_get_volume(dev, &v0); note_unsupported(gv, &s_vol_unsupported); }
        if (!s_vol_unsupported) {
            sv = uac_host_device_set_volume(dev, (uint8_t)s_vol_pct);
            note_unsupported(sv, &s_vol_unsupported);
        }
        if (verbose && !s_vol_unsupported) rv = uac_host_device_get_volume(dev, &v1);
    }
    if (verbose) {
        ESP_LOGI(TAG, "QDX playback volume (%s): was %s%u%% %s -> set %d%% (%s) unmute (%s) -> now %s%u%% %s",
                 when,
                 gv == ESP_OK ? "" : "?", (unsigned)v0,
                 gm == ESP_OK ? (m0 ? "MUTED" : "unmuted") : "mute?",
                 s_vol_pct, esp_err_to_name(sv), esp_err_to_name(sm),
                 rv == ESP_OK ? "" : "?", (unsigned)v1,
                 rm == ESP_OK ? (m1 ? "MUTED" : "unmuted") : "mute?");
        if (s_vol_unsupported || s_mute_unsupported)
            ESP_LOGI(TAG, "QDX playback has no %s%s%s control - not asked again this session",
                     s_vol_unsupported ? "volume" : "",
                     (s_vol_unsupported && s_mute_unsupported) ? " or " : "",
                     s_mute_unsupported ? "mute" : "");
    } else if ((sm != ESP_OK && !s_mute_unsupported) ||
               (sv != ESP_OK && !s_vol_unsupported)) {
        ESP_LOGW(TAG, "QDX playback volume (%s): set %d%% (%s) unmute (%s)",
                 when, s_vol_pct, esp_err_to_name(sv), esp_err_to_name(sm));
    }
}
#define SINE_BITS       10
#define SINE_SIZE       (1u << SINE_BITS)

static struct {
    bool detected;              /* probe found a compatible alt */
    bool ready;                 /* handle open, claimed, suspended */
    uint8_t addr, iface;
    uac_host_device_handle_t dev;
    SemaphoreHandle_t lock;     /* TX task vs audio_task close */
    uint32_t errors;
} s;

/* ⛔ The three buffers below are in PSRAM, not internal RAM: 6.9 KB of .bss
 * that every QMX user would pay for too, on a board that runs with a few KB of
 * internal heap to spare (memory: internal RAM audit). Nothing DMAs from them:
 * uac_host_device_write() copies s_block into the driver ring
 * (_ring_buffer_push), and the sine table and increments are read by this
 * task only. Mark's fork kept them internal. */
static EXT_RAM_BSS_ATTR int32_t s_sine[SINE_SIZE + 1];   /* +1: guard point for interpolation */

static EXT_RAM_BSS_ATTR uint8_t s_block[SPK_BLOCK_FRAMES * SPK_FRAME_BYTES];

static void build_sine(void)
{
    const int pct = s_amp_pct;
    if (s_sine_amp_pct == pct) return;
    const double amp = (double)pct / 100.0 * 8388607.0;
    for (unsigned i = 0; i <= SINE_SIZE; i++)
        s_sine[i] = (int32_t)lrint(amp * sin(2.0 * M_PI * (double)i / SINE_SIZE));
    s_sine_amp_pct = pct;
    ESP_LOGI(TAG, "tone level %d %% of full scale", pct);
}

static void playback_event_cb(uac_host_device_handle_t handle,
                              const uac_host_device_event_t event, void *arg)
{
    (void)handle; (void)arg;
    /* Host task context: count only; the owner (audio_task) closes. */
    if (event == UAC_HOST_DEVICE_EVENT_TRANSFER_ERROR) s.errors++;
}

void qdx_usb_tx_note_alt(uint8_t addr, uint8_t iface, uint8_t alt_no,
                         const uac_host_dev_alt_param_t *alt)
{
    if (!cat_is_qdx() || !alt || s.ready) return;
    if (iface != QDX_USB_TX_PLAYBACK_IFACE || alt_no != QDX_USB_TX_PLAYBACK_ALT ||
        alt->format != 1 || alt->bit_resolution != QDX_USB_TX_BITS ||
        alt->channels != QDX_USB_TX_CHANNELS) return;
    bool rate_ok = false;
    if (alt->sample_freq_type == 0) {
        rate_ok = (alt->sample_freq_lower <= QDX_USB_TX_RATE_HZ &&
                   QDX_USB_TX_RATE_HZ <= alt->sample_freq_upper);
    } else {
        const unsigned cap = (unsigned)(sizeof(alt->sample_freq) /
                                       sizeof(alt->sample_freq[0]));
        const unsigned n = alt->sample_freq_type < cap ? alt->sample_freq_type : cap;
        for (unsigned i = 0; i < n; ++i)
            if (alt->sample_freq[i] == QDX_USB_TX_RATE_HZ) rate_ok = true;
    }
    if (!rate_ok) return;
    s.addr = addr;
    s.iface = iface;
    s.detected = true;
    ESP_LOGI(TAG, "QDX playback candidate iface=%u alt=%u: 48 kHz stereo 24-bit",
             (unsigned)iface, (unsigned)alt_no);
}

void qdx_usb_tx_prepare(void)
{
    if (!cat_is_qdx() || !s.detected || s.dev) return;
    if (!s.lock) s.lock = xSemaphoreCreateMutex();
    if (!s.lock) { ESP_LOGE(TAG, "no mutex - QDX TX unavailable"); return; }
    build_sine();

    xSemaphoreTake(s.lock, portMAX_DELAY);
    const uac_host_device_config_t cfg = {
        .addr = s.addr, .iface_num = s.iface,
        .buffer_size = SPK_BUFFER_SIZE, .buffer_threshold = SPK_BUFFER_THRESHOLD,
        .callback = playback_event_cb, .callback_arg = NULL,
    };
    uac_host_device_handle_t dev = NULL;
    esp_err_t err = uac_host_device_open(&cfg, &dev);
    if (err != ESP_OK || !dev) {
        ESP_LOGE(TAG, "QDX playback open failed (%s) - QDX TX unavailable this session",
                 esp_err_to_name(err));
        xSemaphoreGive(s.lock);
        return;
    }
    const uac_host_stream_config_t fmt = {
        .channels = QDX_USB_TX_CHANNELS, .bit_resolution = QDX_USB_TX_BITS,
        .sample_freq = QDX_USB_TX_RATE_HZ, .flags = FLAG_STREAM_SUSPEND_AFTER_START,
    };
    err = uac_host_device_start(dev, &fmt);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "QDX playback start failed (%s) - QDX TX unavailable this session",
                 esp_err_to_name(err));
        (void)uac_host_device_close(dev);
        xSemaphoreGive(s.lock);
        return;
    }
    s.dev = dev;
    s.ready = true;
    s.errors = 0;
    s_vol_unsupported = s_mute_unsupported = false;   /* a new device: ask afresh */
    apply_volume(dev, "claim", true);
    xSemaphoreGive(s.lock);
    ESP_LOGI(TAG, "QDX playback claimed and suspended (ring %u B) - FT8 TX available",
             (unsigned)SPK_BUFFER_SIZE);
}

void qdx_usb_tx_invalidate(void)
{
    /* A burst holds the lock while it writes; wait for it to notice the
     * dead device (its writes fail) rather than closing under it. Give the
     * mutex back only if it was taken - a give by a non-holder fails. */
    const bool held = s.lock && xSemaphoreTake(s.lock, pdMS_TO_TICKS(2000)) == pdTRUE;
    if (s.lock && !held) ESP_LOGW(TAG, "playback lock busy for 2 s - closing anyway");
    if (s.dev) {
        (void)uac_host_device_stop(s.dev);
        (void)uac_host_device_close(s.dev);
        ESP_LOGI(TAG, "QDX playback closed");
    }
    s.dev = NULL;
    s.ready = false;
    s.detected = false;
    s.addr = s.iface = 0;
    if (held) xSemaphoreGive(s.lock);
}

bool qdx_usb_tx_ready(void)
{
    return s.ready && s.dev && cat_is_qdx();
}

/* The USB side of a transmission, logged after the FSK frame and after the
 * tone stream (CW). A few starved completions at the very end are the stream
 * draining; starved events during the stream are real gaps at the QDX.
 * Every gap is listed with its time into the tone (2026-11-19), so a dropout
 * can be matched to the QDX LED, a power meter or a recording. Times are from
 * the stream resume; anything after "tone end" is the stream draining.
 * The tone stream logged only the longest gap until 2026-11-26: Mark N8MH's
 * build-9 CW recording showed 16-47 ms timing steps, 3-10 per CQ, and that
 * one number could not say whether they were starved writes or stalls of the
 * USB host. Since 2026-11-27 it also names the task that ran on each core
 * during the stalls (tick-hook sampler in the UAC fork, uac_host.h). */
static void log_tx_gaps(uint64_t played)
{
    /* Up to ~25 lines here, and the console UART (115200, no driver) busy-
     * waits ~17 ms per line in the CALLING task. CW and RTTY call at priority
     * 7 on core 1, which would hold rx_audio off for ~0.4 s; so log at
     * priority 1 and let everything else run. */
    const UBaseType_t lp0 = uxTaskPriorityGet(NULL);
    if (lp0 > 1) vTaskPrioritySet(NULL, 1);
    ESP_LOGI(TAG, "TX USB: %u starved transfer(s), longest gap between "
                  "completions %u us (4 ms = normal)",
             (unsigned)uac_host_tx_starved(), (unsigned)uac_host_tx_max_gap_us());
    /* All gaps (up to 128 kept), 8 per line: the device log keeps 255 bytes
     * of a line and the cut swallows the next line; 10 per line was 261 B at
     * WSPR length. Each line costs ~17 ms (console UART 115200, no driver). */
    static EXT_RAM_BSS_ATTR uac_host_tx_gap_evt_t ev[128];
    static EXT_RAM_BSS_ATTR char line[200];
    const uint32_t all = uac_host_tx_gap_events(ev, 128);
    const uint32_t k = all < 128 ? all : 128;
    if (!k)
        ESP_LOGI(TAG, "TX gaps, ms in (tone end %llu): none",
                 (unsigned long long)(played * 1000ULL / QDX_USB_TX_RATE_HZ));
    for (uint32_t i0 = 0; i0 < k; i0 += 8) {
        int o = 0;
        for (uint32_t i = i0; i < k && i < i0 + 8 && o < (int)sizeof line - 24; i++)
            o += ev[i].starved
                ? snprintf(line + o, sizeof line - o, "%s%lu starved", i > i0 ? ", " : "",
                           (unsigned long)ev[i].at_ms)
                : snprintf(line + o, sizeof line - o, "%s%lu gap %u", i > i0 ? ", " : "",
                           (unsigned long)ev[i].at_ms, (unsigned)ev[i].gap_ms);
        ESP_LOGI(TAG, "TX gaps %lu-%lu of %lu, ms in (tone end %llu): %s",
                 (unsigned long)i0 + 1, (unsigned long)(i0 + 8 < k ? i0 + 8 : k),
                 (unsigned long)all,
                 (unsigned long long)(played * 1000ULL / QDX_USB_TX_RATE_HZ), line);
    }
    /* Who ran on each core: during the stalls, and over the whole stream.
     * Ticks are 1 ms. A core whose tick count falls short of the stream time,
     * or with a max tick gap far over 1000 us, had interrupts off. */
    for (int cpu = 0; cpu < 2; cpu++) {
        uint32_t ticks = 0, st = 0, mg = 0;
        uac_host_tx_tick_info(cpu, &ticks, &st, &mg);
        ESP_LOGI(TAG, "TX core%d: %lu ticks, max tick gap %lu us, %lu ticks in stalls",
                 cpu, (unsigned long)ticks, (unsigned long)mg, (unsigned long)st);
        for (int stall = 1; stall >= 0; stall--) {
            static EXT_RAM_BSS_ATTR uac_host_tx_task_ticks_t t[16];
            uint32_t n = uac_host_tx_task_ticks(cpu, stall, t, 16);
            int o = 0;
            for (int r = 0; r < 7 && o < 150; r++) {   /* 150+24: under the 255 B cut */
                uint32_t b = n;
                for (uint32_t i = 0; i < n; i++)
                    if (t[i].ticks && (b == n || t[i].ticks > t[b].ticks)) b = i;
                if (b == n) break;
                const char *nm = t[b].task ? pcTaskGetName((TaskHandle_t)t[b].task) : "other";
                o += snprintf(line + o, sizeof line - o, "%s%.12s %lu p%u", r ? ", " : "",
                              nm ? nm : "?", (unsigned long)t[b].ticks,
                              (unsigned)t[b].max_prio);
                t[b].ticks = 0;
            }
            ESP_LOGI(TAG, "TX core%d %s: %s", cpu, stall ? "in stalls" : "all", o ? line : "none");
        }
        /* Build 12: pN above is the highest EFFECTIVE priority seen. A task
         * over its base priority in the stalls ran on an inherited priority;
         * the waiter below is who it inherited it from. */
        uac_host_tx_stall_why_t why = {0};
        uac_host_tx_stall_why(cpu, &why);
        const char *wn = why.wait_task ? pcTaskGetName((TaskHandle_t)why.wait_task) : NULL;
        ESP_LOGI(TAG, "TX core%d stall why: sched suspended %lu, display_lock waited %lu "
                 "(top p%u %.12s in %.40s)", cpu, (unsigned long)why.susp,
                 (unsigned long)why.wait, (unsigned)why.wait_prio, wn ? wn : "-",
                 why.wait_site ? why.wait_site : "-");
    }
    if (lp0 > 1) vTaskPrioritySet(NULL, lp0);
}

int qdx_usb_tx_play_fsk(const uint8_t *tones, int n, float base_hz,
                        float spacing_hz, uint32_t samples_per_sym,
                        volatile bool *abort_flag, esp_err_t *out_err)
{
    if (out_err) *out_err = ESP_OK;
    if (!tones || n <= 0 || n > SPK_MAX_SYMBOLS || samples_per_sym == 0 ||
        base_hz <= 0.0f || spacing_hz <= 0.0f) {
        if (out_err) *out_err = ESP_ERR_INVALID_ARG;
        return 0;
    }
    if (!s.lock || xSemaphoreTake(s.lock, pdMS_TO_TICKS(500)) != pdTRUE) {
        if (out_err) *out_err = ESP_ERR_TIMEOUT;
        return 0;
    }
    if (!s.ready || !s.dev) {
        xSemaphoreGive(s.lock);
        if (out_err) *out_err = ESP_ERR_INVALID_STATE;
        return 0;
    }

    build_sine();   /* picks up a level change made since the last frame */
    apply_volume(s.dev, "frame", false);
    /* Phase increment per symbol, 32-bit accumulator: f / fs * 2^32. */
    static EXT_RAM_BSS_ATTR uint32_t incs[SPK_MAX_SYMBOLS];
    for (int i = 0; i < n; i++) {
        double f = (double)base_hz + (double)spacing_hz * (double)tones[i];
        incs[i] = (uint32_t)llround(f / (double)QDX_USB_TX_RATE_HZ * 4294967296.0);
    }

    uac_host_tx_task_boost(SPK_UAC_TASK_TX_PRIORITY);
    uac_host_tx_gap_reset();
    esp_err_t err = uac_host_device_resume(s.dev);
    if (err != ESP_OK) {
        uac_host_tx_task_boost(0);
        ESP_LOGE(TAG, "playback resume failed: %s", esp_err_to_name(err));
        xSemaphoreGive(s.lock);
        if (out_err) *out_err = err;
        return 0;
    }

    const uint64_t total = (uint64_t)n * samples_per_sym;
    /* One extra block of silence at the end flushes the last tone out of the
     * driver ring before the stream is suspended. */
    const uint64_t end   = total + SPK_BLOCK_FRAMES;
    uint64_t counter = 0;
    uint32_t phase = 0;
    int fails = 0;
    const uint32_t err0 = s.errors;
    const int64_t t_start = esp_timer_get_time();
    const int64_t deadline = t_start +
        (int64_t)(total * 1000000ULL / QDX_USB_TX_RATE_HZ) + SPK_OVERRUN_LIMIT_MS * 1000LL +
        /* plus 1 % of the frame: the QDX takes ~47,900 samples/s, which on
         * WSPR's 110.6 s is 0.25 s late - most of the fixed 700 ms. */
        (int64_t)(total * 10000ULL / QDX_USB_TX_RATE_HZ);
    bool overran = false;
    const UBaseType_t prio0 = uxTaskPriorityGet(NULL);
    if (prio0 < SPK_WRITER_PRIORITY) vTaskPrioritySet(NULL, SPK_WRITER_PRIORITY);

    while (counter < end) {
        if (abort_flag && *abort_flag) break;
        if (esp_timer_get_time() > deadline) { overran = true; break; }
        uint8_t *o = s_block;
        for (unsigned k = 0; k < SPK_BLOCK_FRAMES; k++, counter++) {
            int32_t v = 0;
            if (counter < total) {
                /* Linear interpolation between table points (Mini-FT8
                 * interpolates too): the 22 bits below the index are the
                 * fraction, used here at 16 bits. */
                const uint32_t ix = phase >> (32 - SINE_BITS);
                const int32_t  fr = (int32_t)((phase >> (32 - SINE_BITS - 16)) & 0xFFFF);
                const int32_t  a  = s_sine[ix], b = s_sine[ix + 1];
                v = a + (int32_t)(((int64_t)(b - a) * fr) >> 16);
                phase += incs[counter / samples_per_sym];
            }
            o[0] = (uint8_t)(v & 0xFF);
            o[1] = (uint8_t)((v >> 8) & 0xFF);
            o[2] = (uint8_t)((v >> 16) & 0xFF);
            o[3] = o[0]; o[4] = o[1]; o[5] = o[2];   /* same tone on L and R */
            o += SPK_FRAME_BYTES;
        }
        err = uac_host_device_write(s.dev, s_block, sizeof s_block,
                                    pdMS_TO_TICKS(SPK_WRITE_TIMEOUT_MS));
        if (err != ESP_OK) {
            if (out_err && *out_err == ESP_OK) *out_err = err;
            if (++fails >= 5) {
                ESP_LOGE(TAG, "playback write failing (%s) - stopping the frame",
                         esp_err_to_name(err));
                break;
            }
        } else {
            fails = 0;
        }
    }
    uac_host_tx_tick_stop();   /* sample the stream, not the drain below */
    if (prio0 < SPK_WRITER_PRIORITY) vTaskPrioritySet(NULL, prio0);
    /* Let the ring (up to ~83 ms) and the transfers in flight (32 ms) play
     * out before suspending, or the last tone is cut. */
    vTaskDelay(pdMS_TO_TICKS(150));
    (void)uac_host_device_suspend(s.dev);
    uac_host_tx_task_boost(0);
    const uint32_t xfer_errs = s.errors - err0;
    xSemaphoreGive(s.lock);

    const uint64_t played = counter < total ? counter : total;
    const int syms = (int)(played / samples_per_sym);
    const int64_t el_us = esp_timer_get_time() - t_start;
    ESP_LOGI(TAG, "FSK frame: %d/%d symbols, %lld ms (nominal %llu), %.0f samples/s, "
                  "base %.1f Hz, %u transfer error(s)",
             syms, n, (long long)(el_us / 1000),
             (unsigned long long)(total * 1000ULL / QDX_USB_TX_RATE_HZ),
             el_us > 0 ? (double)played * 1e6 / (double)el_us : 0.0,
             (double)base_hz, (unsigned)xfer_errs);
    log_tx_gaps(played);
    if (overran)
        ESP_LOGE(TAG, "FSK frame cut at its time limit - the USB audio ran slow; "
                      "the transmission was stopped so it cannot run into the next slot");
    return syms;
}

uint64_t qdx_usb_tx_play_segments(qdx_tx_seg_fn next, void *ctx, uint32_t max_ms,
                                  volatile bool *abort_flag, esp_err_t *out_err)
{
    if (out_err) *out_err = ESP_OK;
    if (!next || max_ms == 0) {
        if (out_err) *out_err = ESP_ERR_INVALID_ARG;
        return 0;
    }
    if (!s.lock || xSemaphoreTake(s.lock, pdMS_TO_TICKS(500)) != pdTRUE) {
        if (out_err) *out_err = ESP_ERR_TIMEOUT;
        return 0;
    }
    if (!s.ready || !s.dev) {
        xSemaphoreGive(s.lock);
        if (out_err) *out_err = ESP_ERR_INVALID_STATE;
        return 0;
    }
    build_sine();
    apply_volume(s.dev, "stream", false);

    uac_host_tx_task_boost(SPK_UAC_TASK_TX_PRIORITY);
    uac_host_tx_gap_reset();
    esp_err_t err = uac_host_device_resume(s.dev);
    if (err != ESP_OK) {
        uac_host_tx_task_boost(0);
        ESP_LOGE(TAG, "playback resume failed: %s", esp_err_to_name(err));
        xSemaphoreGive(s.lock);
        if (out_err) *out_err = err;
        return 0;
    }

    uint64_t played = 0;          /* samples of real segments */
    uint32_t left = 0;            /* samples left in the current segment */
    uint32_t inc = 0;             /* phase increment, 0 = silence */
    uint32_t seg_len = 0;         /* samples in the current segment */
    uint32_t ramp = 0;            /* its raised-cosine edge, samples, 0 = hard */
    uint32_t phase = 0;
    bool done = false;
    uint32_t flush = SPK_BLOCK_FRAMES;   /* silence after the last segment */
    int fails = 0, segs = 0;
    const uint32_t err0 = s.errors;
    const int64_t t_start = esp_timer_get_time();
    const int64_t deadline = t_start + (int64_t)max_ms * 1000LL + SPK_OVERRUN_LIMIT_MS * 1000LL;
    bool overran = false, aborted = false;
    const UBaseType_t prio0 = uxTaskPriorityGet(NULL);
    if (prio0 < SPK_WRITER_PRIORITY) vTaskPrioritySet(NULL, SPK_WRITER_PRIORITY);

    while (!(done && flush == 0)) {
        if (abort_flag && *abort_flag) { aborted = true; break; }
        if (esp_timer_get_time() > deadline) { overran = true; break; }
        uint8_t *o = s_block;
        for (unsigned k = 0; k < SPK_BLOCK_FRAMES; k++) {
            while (!done && left == 0) {
                qdx_tx_seg_t seg = { 0 };
                if (!next(ctx, &seg)) { done = true; break; }
                segs++;
                left = seg.samples;
                seg_len = seg.samples;
                ramp = seg.ramp < seg.samples / 2 ? seg.ramp : seg.samples / 2;
                inc = seg.hz > 0.0f
                    ? (uint32_t)llround((double)seg.hz / (double)QDX_USB_TX_RATE_HZ * 4294967296.0)
                    : 0u;
            }
            int32_t v = 0;
            if (!done) {
                if (inc) {
                    const uint32_t ix = phase >> (32 - SINE_BITS);
                    const int32_t  fr = (int32_t)((phase >> (32 - SINE_BITS - 16)) & 0xFFFF);
                    const int32_t  a  = s_sine[ix], b = s_sine[ix + 1];
                    v = a + (int32_t)(((int64_t)(b - a) * fr) >> 16);
                    phase += inc;
                    if (ramp) {
                        /* Raised cosine over the first and the last `ramp`
                         * samples; only those samples pay for the cosf. */
                        const uint32_t pos  = seg_len - left;
                        const uint32_t tail = left - 1;
                        const uint32_t e = pos < tail ? pos : tail;
                        if (e < ramp) {
                            const float gn = 0.5f - 0.5f * cosf((float)M_PI * ((float)e + 0.5f) / (float)ramp);
                            v = (int32_t)lroundf((float)v * gn);
                        }
                    }
                }
                left--;
                played++;
            } else if (flush) {
                flush--;
            }
            o[0] = (uint8_t)(v & 0xFF);
            o[1] = (uint8_t)((v >> 8) & 0xFF);
            o[2] = (uint8_t)((v >> 16) & 0xFF);
            o[3] = o[0]; o[4] = o[1]; o[5] = o[2];
            o += SPK_FRAME_BYTES;
        }
        err = uac_host_device_write(s.dev, s_block, sizeof s_block,
                                    pdMS_TO_TICKS(SPK_WRITE_TIMEOUT_MS));
        if (err != ESP_OK) {
            if (out_err && *out_err == ESP_OK) *out_err = err;
            if (++fails >= 5) {
                ESP_LOGE(TAG, "playback write failing (%s) - stopping the stream",
                         esp_err_to_name(err));
                break;
            }
        } else {
            fails = 0;
        }
    }
    uac_host_tx_tick_stop();   /* sample the stream, not the drain below */
    if (prio0 < SPK_WRITER_PRIORITY) vTaskPrioritySet(NULL, prio0);
    vTaskDelay(pdMS_TO_TICKS(aborted ? 20 : 150));   /* let the ring play out */
    (void)uac_host_device_suspend(s.dev);
    uac_host_tx_task_boost(0);
    const uint32_t xfer_errs = s.errors - err0;
    xSemaphoreGive(s.lock);

    const int64_t el_us = esp_timer_get_time() - t_start;
    ESP_LOGI(TAG, "tone stream: %d segment(s), %llu ms of audio in %lld ms, %.0f samples/s, "
                  "%u transfer error(s), longest gap %u us%s%s",
             segs, (unsigned long long)(played * 1000ULL / QDX_USB_TX_RATE_HZ),
             (long long)(el_us / 1000),
             el_us > 0 ? (double)played * 1e6 / (double)el_us : 0.0,
             (unsigned)xfer_errs, (unsigned)uac_host_tx_max_gap_us(),
             aborted ? " (stopped)" : "", overran ? " (CUT AT TIME LIMIT)" : "");
    log_tx_gaps(played);
    return played;
}

void qdx_usb_tx_set_level_pct(int pct)
{
    if (pct < 5) pct = 5;
    if (pct > 100) pct = 100;
    s_amp_pct = pct;
}
int qdx_usb_tx_level_pct(void) { return s_amp_pct; }

void qdx_usb_tx_set_volume_pct(int pct)
{
    if (pct > 100) pct = 100;
    s_vol_pct = pct;   /* < 0: leave the QDX's volume alone */
}
int qdx_usb_tx_volume_pct(void) { return s_vol_pct; }
