#include "microphone.h"
#if KX3_PORT_RECEIVE_ONLY
#include "mic_codec.h"
#include "spectrum.h"
#include "esp_timer.h"
#include "decoder.h"
#include "bsp/m5stack_tab5.h"
#include "esp_codec_dev.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "cat.h"
#include "display.h"
#include "settings.h"
#include "util/psram_task.h"
#include <math.h>
#include <stdatomic.h>

#define MIC_MAGIC 0x5353544du
enum { CHUNK = SSTV_MIC_CHUNK, METER_BLOCKS = 24 };
static RTC_NOINIT_ATTR uint32_t next_boot;
static bool active;
static atomic_bool restarting;
static atomic_int peak_dbfs = -99;
static atomic_int route = SSTV_MIC_ERROR;
static atomic_int state;  // 0 waiting for app_main, 1 ready, -1 codec error
static esp_codec_dev_handle_t mic;
static int16_t *raw;

// Transfer two blocks to the local display. Never wait for drawing, take a
// second codec reading, or forward this buffer to a radio or network queue.
static EXT_RAM_BSS_ATTR int16_t snapshot[SSTV_MIC_SAMPLES];
static atomic_bool snapshot_ready;
static int64_t snapshot_time;

bool sstv_mic_spectrum(uint8_t *levels, float *work)
{
    if (!atomic_load(&snapshot_ready)) return false;
    bool fresh=esp_timer_get_time()-snapshot_time<500000;
    if (fresh) sstv_audio_bins(levels,snapshot,work);
    atomic_store(&snapshot_ready,false);
    return fresh;
}

void sstv_mic_boot(void)
{
    active = next_boot == MIC_MAGIC && esp_reset_reason() == ESP_RST_SW;
    next_boot=0;
}

bool sstv_mic_active(void) { return active; }
int sstv_mic_peak_dbfs(void) { return atomic_load(&peak_dbfs); }
int sstv_mic_input(void) { return atomic_load(&route); }

static void restart_task(void *unused)
{
    (void)unused;
    settings_flush();
    vTaskDelay(pdMS_TO_TICKS(300));
    display_set_brightness(0);
    next_boot=active ? 0 : MIC_MAGIC;
    esp_restart();
}

bool sstv_mic_restart(void)
{
    if (!active && cat_radio_transmitting()) return false;
    if (atomic_exchange(&restarting,true)) return true;
    if (psram_task_create(restart_task,"sstv_restart",4096,NULL,3,tskNO_AFFINITY)) return true;
    atomic_store(&restarting,false);
    return false;
}

void sstv_mic_open(void)
{
    if (!active) return;
    // Keep the working dev.10 clock, power and slot layout.
    esp_codec_dev_sample_info_t fs={
        .bits_per_sample=16, .channel=SSTV_TDM_SLOTS, .sample_rate=SSTV_IQ_RATE
    };
    raw=heap_caps_malloc(CHUNK*SSTV_TDM_SLOTS*sizeof(*raw),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    mic=bsp_audio_codec_microphone_init();
    int selected=SSTV_MIC_ERROR;
    if (raw && mic && esp_codec_dev_open(mic,&fs)==ESP_OK &&
        esp_codec_dev_set_in_channel_gain(mic,1u<<SSTV_MIC_SLOT,18.0f)==ESP_OK)
        selected=sstv_mic_route(mic,raw);
    if (selected==SSTV_MIC_ERROR) {
        ESP_LOGE("sstv_mic","ES7210 capture setup, read or restore failed");
        if (mic) esp_codec_dev_close(mic);
        atomic_store(&state,-1);
        return;
    }
    if (selected==SSTV_MIC_SLOT_ONLY)
        ESP_LOGW("sstv_mic","Isolation unconfirmed, restored dev.10 codec settings, slot 0 only");
    else
        ESP_LOGI("sstv_mic","ES7210 MIC%d selected, slot 0 active, %d Hz, gain 18 dB",
                 selected,SSTV_IQ_RATE);
    atomic_store(&route,selected);
    atomic_store(&state,1);
}

// Only the SSTV capture task reads this codec. Never put microphone samples onto
// the radio, speaker, web audio or recording queues.
size_t sstv_mic_read(const int16_t **iq,const char **error)
{
    static unsigned peak,blocks;
    int ready=atomic_load(&state);
    if (ready!=1) {
        *error=ready<0 ? "Mic unavailable" : "Starting microphone";
        return 0;
    }
    if (esp_codec_dev_read(mic,raw,CHUNK*SSTV_TDM_SLOTS*sizeof(*raw))!=ESP_OK) {
        *error="Mic read error";
        atomic_store(&peak_dbfs,-99);
        return 0;
    }
    unsigned level=sstv_mic_unpack(raw,CHUNK);
    if (!atomic_load(&snapshot_ready)) {
        _Static_assert(SSTV_MIC_SAMPLES%CHUNK==0,"Whole microphone blocks");
        static unsigned used;
        for (unsigned i=0;i<CHUNK;i++) snapshot[used++]=raw[2*i];
        if (used==SSTV_MIC_SAMPLES) {
            used=0;
            snapshot_time=esp_timer_get_time();
            atomic_store(&snapshot_ready,true);
        }
    }
    if (level>peak) peak=level;
    if (++blocks==METER_BLOCKS) {
        int db=peak ? (int)lroundf(20*log10f(peak/32768.0f)) : -99;
        atomic_store(&peak_dbfs,db);
        peak=blocks=0;
    }
    *iq=raw;
    return CHUNK;
}
#endif
