// Upstream streaming encoders share the existing KX3 USB endpoint and
// CAT watchdog. Never open a second UAC stream or retry a failed key-down.
#include "kx3_media.h"
#ifdef ESP_PLATFORM
#include "net/webserver.h"
#endif
#include "audio.h"
#include "cat/cat.h"
#include "storage/settings.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <math.h>
#include <stdio.h>

enum { FRAMES = 480, LIMIT_MS = 180000 };
typedef struct { const kx3_media_t *m; int64_t start; } over_t;

static bool running(const volatile void *arg)
{
    const volatile over_t *state = arg;
    const kx3_media_t *m = state->m;
    return !*m->stop && m->on_page() && audio_tx_ready() &&
           cat_kx3_tx_bench_active() && cat_kx3_is_transmitting() &&
           cat_get_frequency() == m->dial &&
           esp_timer_get_time() - state->start < LIMIT_MS * 1000LL;
}

void kx3_media_run(const kx3_media_t *m, char *err, size_t cap)
{
    static EXT_RAM_BSS_ATTR float mono[FRAMES];
    static EXT_RAM_BSS_ATTR int16_t stereo[2 * FRAMES];
    const volatile bool active = true;
    if (*m->stop) return;
    if (!m->on_page() || !audio_tx_ready() || settings_get_sim_mode_en() ||
        !cat_kx3_dial_fresh() || cat_get_frequency() != m->dial ||
        (!m->ssb && !cat_kx3_data_a_fresh()) ||
        (m->ssb ? cat_kx3_voice_begin(m->dial, m->lo, m->hi, m->stop)
                : cat_kx3_tx_pcm_begin(m->dial, m->lo, m->hi, false, &active, m->stop)) != ESP_OK) {
        snprintf(err, cap, "KX3 not ready. Check mode, simplex dial and USB audio");
        return;
    }
    /* Match upstream streaming TX priority only while this endpoint is ours. */
#ifdef ESP_PLATFORM
    webserver_tx_priority(true);
#endif
    over_t state = {m, esp_timer_get_time()};
    const audio_tx_stream_t stream = { .running = running, .context = &state };
    TickType_t wake = xTaskGetTickCount();
    unsigned end = 0;
    bool done = false;
    for (unsigned b = 0; running(&state); ++b) {
        if (b % 50 == 0 && cat_kx3_media_heartbeat(m->dial, m->ssb) != ESP_OK) break;
        int n = end ? 0 : m->fill(mono, FRAMES);
        if (n < 0 || n > FRAMES) break;
        if (!end && n < FRAMES) {
            unsigned count = b + (n != 0);
            end = count + audio_tx_pad_blocks(count) + 4;
        }
        for (int i = 0; i < FRAMES; ++i) {
            float x = i < n ? mono[i] : 0;
            if (!isfinite(x)) goto cleanup;
            int16_t v = (int16_t)(16383.0f * fmaxf(-1, fminf(1, x)));
            stereo[2*i] = stereo[2*i+1] = v;
        }
        if (audio_tx_submits_transfer(b) &&
            !audio_tx_usb_wait(&stream, b >= 4 && (!end || b+1 < end), false)) break;
        if (!running(&state) || audio_tx_write_frames(stereo, FRAMES, 10) != ESP_OK) break;
        if (m->seconds) *m->seconds = (int)(b / 100);
        if (b+1 == end) {
            done = audio_tx_usb_wait(&stream, false, true);
            break;
        }
        unsigned gap = audio_tx_pacing_ms(b+1);
        if (gap) vTaskDelayUntil(&wake, pdMS_TO_TICKS(gap));
    }
cleanup:
#ifdef ESP_PLATFORM
    webserver_tx_priority(false);
#endif
    if (cat_kx3_tx_bench_end() != ESP_OK) snprintf(err, cap, "KX3 RX confirmation pending");
    else if (!done) snprintf(err, cap, "%s", *m->stop ? "Stopped" : "KX3 transmission interrupted");
}
