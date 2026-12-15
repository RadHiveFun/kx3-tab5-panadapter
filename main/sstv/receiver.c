#include "kx3_port.h"
#if KX3_PORT_RECEIVE_ONLY
#include "sstv/receiver.h"
#include "sstv/album.h"
#include "sstv/spectrum.h"
#include "dsp/dsp.h"
#include "microphone.h"
#include "cat/cat.h"
#include "ft8_qso.h"
#include "ui/ui.h"
#include "util/psram_task.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static atomic_bool enabled;
static atomic_uint generation;
static RingbufHandle_t ring;
static SemaphoreHandle_t mutex;
static TaskHandle_t task, mic_task;
static sstv_decoder_t *decoder;
static uint16_t *image;
static sstv_status_t status;
static uint32_t picture_dial;
static unsigned decoding_generation;
static const char listening[]="Listening for VIS";
static sstv_tune_t tune;  // protected by the same mutex as the picture
static atomic_bool tuning;
static atomic_bool entry_pending;
static int64_t entered_at;
static int64_t resume_after, error_until;

static void publish(const sstv_info_t *info, const uint16_t *rgb, unsigned n, void *ctx)
{
    (void)ctx;
    static const char *const message[] = {
        "Listening for VIS","Checking header","Receiving","Picture complete",
        "Unsupported VIS","Sync lost"
    };
    xSemaphoreTake(mutex,portMAX_DELAY);
    if (image && !status.tuning && decoding_generation==atomic_load(&generation)) {
        status.receiving=info->state==SSTV_RECEIVING;
        // Keep the previous picture intact when the next mode isn't supported.
        if (info->state==SSTV_UNSUPPORTED)
            snprintf(status.message,sizeof(status.message),"Unsupported VIS %u",info->vis);
        else
            strlcpy(status.message,message[info->state],sizeof(status.message));
        if (info->state==SSTV_RECEIVING && !n) {
            ++status.frame;
            status.picture=*info;
            picture_dial=sstv_mic_active()?0:cat_get_frequency();
        } else if (n && info->rows<=info->height && info->rows>=n &&
                   status.picture.state==SSTV_RECEIVING && status.picture.rows==info->rows-n &&
                   status.picture.vis==info->vis && status.picture.width==info->width &&
                   status.picture.height==info->height &&
                   info->width<=SSTV_MAX_WIDTH && info->height<=SSTV_MAX_HEIGHT) {
            memcpy(image+(info->rows-n)*info->width,rgb,n*info->width*sizeof(*rgb));
            status.picture=*info;
            if (info->state==SSTV_COMPLETE && info->rows==info->height)
                sstv_album_save(info,image,picture_dial);
        }
    }
    xSemaphoreGive(mutex);
}

static bool radio_page(void)
{
    return atomic_load(&enabled) && !sstv_mic_active() &&
           ui_mode_get()==UI_MODE_SSTV && cat_is_ready();
}

// Called under mutex. A width recalled for another mode is not sufficient.
static bool at_target(sstv_channel_t channel,const cat_kx3_status_t *k)
{
    return channel.hz==cat_get_frequency() && channel.mode==sstv_radio_mode() &&
           (channel.mode!=SSTV_DATA || k->bandwidth_hz==SSTV_DATA_BW_HZ);
}

static void start_tune(sstv_channel_t channel,int64_t now,bool on_entry)
{
    tune=(sstv_tune_t){.target=channel,.started=now,.after=now,.on_entry=on_entry};
    status.receiving=false;
    status.tuning=true;
    error_until=resume_after=0;
    strlcpy(status.message,"Tuning KX3...",sizeof(status.message));
    atomic_store(&tuning,true);
    atomic_fetch_add(&generation,1);
}

const char *sstv_rx_tune(sstv_channel_t channel,uint32_t frame,bool confirmed)
{
    int64_t now=esp_timer_get_time();
    if (!radio_page() || !cat_kx3_dial_fresh() || !cat_digital_rx_window_valid(now-600000))
        return "KX3 receive required";
    if (!sstv_dial_valid(channel.hz) || !sstv_mode_supported(channel.mode))
        return "Invalid SSTV frequency or mode";
    xSemaphoreTake(mutex,portMAX_DELAY);
    const char *error=NULL;
    cat_kx3_status_t k;
    cat_get_kx3_status(&k);
    if (!image || !radio_page() || frame!=status.frame) error="Picture changed. Try again.";
    else if (status.tuning) error="Already tuning";
    else if (at_target(channel,&k) && !k.rit_on) { /* Already there. Preserve sync. */ }
    else if (status.receiving && !confirmed) error=SSTV_CONFIRM_STOP;
    else start_tune(channel,now,false);
    if (!error) atomic_store(&entry_pending,false);
    bool accepted=!error && status.tuning;
    xSemaphoreGive(mutex);
    if (accepted) {
        ft8_band_change_stand_down("SSTV tune");
        ui_rit_notify_retune();
    }
    return error;
}

// CAT alone advances the radio. The worker drains in-flight audio while
// tuning, even if CAT stalls, and rearms after a short settling interval.
static void finish_tune(int64_t now,bool success)
{
    resume_after=now+180000;
    error_until=success ? 0 : now+3500000;
    strlcpy(status.message,success?"Settling...":"Tune failed. Check KX3",sizeof(status.message));
}

sstv_step_t sstv_rx_poll_tune(int64_t reply_us,int *value)
{
    if (!atomic_load(&tuning) && !atomic_load(&entry_pending)) return SSTV_TUNE_WAIT;
    xSemaphoreTake(mutex,portMAX_DELAY);
    sstv_step_t step=SSTV_TUNE_WAIT;
    // A restored page can be up before the USB link. Use the first fresh
    // receive dial after entry, once only. Manual choices then take priority.
    if (atomic_load(&entry_pending) && reply_us>entered_at && radio_page() &&
        cat_kx3_dial_fresh() && cat_digital_rx_window_valid(esp_timer_get_time()-600000)) {
        atomic_store(&entry_pending,false);
        uint32_t hz=cat_get_frequency();
        sstv_channel_t target={hz,sstv_default_mode(hz),0};
        cat_kx3_status_t k;
        cat_get_kx3_status(&k);
        if (image && !status.receiving && !status.tuning && sstv_dial_valid(hz) &&
            !at_target(target,&k))
            start_tune(target,esp_timer_get_time(),true);
    }
    if (status.tuning && !resume_after) {
        int64_t now=esp_timer_get_time();
        cat_kx3_status_t k;
        cat_get_kx3_status(&k);
        step=sstv_tune_step(&tune,now,reply_us,cat_get_frequency(),sstv_radio_mode(),
                            k.bandwidth_hz,k.rit_on==1,
                            radio_page() && cat_digital_rx_window_valid(tune.started));
        if (step==SSTV_TUNE_FA) *value=(int)tune.target.hz;
        else if (step==SSTV_TUNE_MD) *value=(int)tune.target.mode;
        else if (step==SSTV_TUNE_BW) *value=SSTV_DATA_BW_HZ;
        else if (step!=SSTV_TUNE_WAIT) finish_tune(now,step==SSTV_TUNE_DONE);
    }
    xSemaphoreGive(mutex);
    return step;
}

static bool drain_tune(void)
{
    if (!atomic_load(&tuning)) return false;
    xSemaphoreTake(mutex,portMAX_DELAY);
    int64_t now=esp_timer_get_time();
    if (status.tuning) {
        if (!resume_after && (now-tune.started>=5000000 || !radio_page() ||
            !cat_digital_rx_window_valid(tune.started))) finish_tune(now,false);
        if (resume_after && now>=resume_after) {
            status.tuning=false;
            atomic_store(&tuning,false);
            atomic_fetch_add(&generation,1);
        }
    }
    xSemaphoreGive(mutex);
    return true;
}

static const char *blocked(unsigned mode)
{
    if (!cat_is_ready()) return "Waiting for CAT";
    if (!cat_digital_rx_window_valid(esp_timer_get_time()-600000)) return "Paused during TX";
    if (!cat_kx3_dial_fresh()) return "Waiting for CAT";
    return mode ? NULL : "Use USB, LSB or DATA A";
}

bool sstv_radio_spectrum(float *work, uint8_t *levels, uint32_t *dial, unsigned *mode)
{
    _Static_assert(DSP_FFT_SIZE==SSTV_FFT && DSP_SAMPLE_RATE_HZ==48000,"SSTV FFT geometry");
    if (!radio_page() || atomic_load(&tuning)) return false;
    *mode=sstv_radio_mode();
    *dial=cat_get_frequency();
    if (!*dial || blocked(*mode)) return false;
    int offset=ui_get_if_offset_hz();
    if (!dsp_try_get_recent_spectrum(work,*dial,esp_timer_get_time()-500000)) return false;
    sstv_rf_bins(levels,work,offset);
    return true;
}

static void message(const char *text)
{
    xSemaphoreTake(mutex,portMAX_DELAY);
    if (image && !status.tuning) {
        status.receiving=false;
        strlcpy(status.message,text,sizeof(status.message));
    }
    xSemaphoreGive(mutex);
}

static void enqueue(const int16_t *iq, size_t pairs)
{
    if (!atomic_load_explicit(&enabled,memory_order_acquire) || !ring) return;
    if (xRingbufferSend(ring,iq,pairs*4,0)!=pdTRUE)
        atomic_fetch_add(&generation,1);
}

// Drain the codec independently of demodulation and display locks. Only the
// SSTV decoder reads this queue. A mic session has no USB radio producer.
static void mic_capture(void *arg)
{
    (void)arg;
    for (;;) {
        if (!atomic_load(&enabled)) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        const int16_t *iq=NULL;
        const char *error=NULL;
        size_t pairs=sstv_mic_read(&iq,&error);
        if (pairs) enqueue(iq,pairs);
        else {
            if (error) message(error);
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
}

static void sstv_worker(void *arg)
{
    (void)arg;
    bool ready=false;
    int last_if=0;
    unsigned last_mode=0;
    uint32_t last_dial=0;
    const bool mic=sstv_mic_active();
    for (;;) {
        size_t bytes=0;
        void *block=xRingbufferReceiveUpTo(ring,&bytes,
            atomic_load(&enabled)?pdMS_TO_TICKS(500):portMAX_DELAY,8192);
        if (mic && !block) { ready=false; continue; }
        if (!atomic_load(&enabled) || drain_tune()) {
            if (block) vRingbufferReturnItem(ring,block);
            ready=false;
            continue;
        }
        unsigned epoch=atomic_load(&generation);
        unsigned mode=mic?SSTV_USB:sstv_radio_mode();
        const char *pause=mic?NULL:(block?blocked(mode):"Waiting for USB I/Q");
        if (pause) {
            if (block) vRingbufferReturnItem(ring,block);
            ready=false;
            message(pause);
            continue;
        }
        int offset=mic?0:ui_get_if_offset_hz();
        uint32_t dial=mic?0:cat_get_frequency();
        if (!ready || decoding_generation!=epoch || last_if!=offset || last_dial!=dial ||
            mode!=last_mode) {
            decoding_generation=epoch;
            last_if=offset;
            last_dial=dial;
            last_mode=mode;
            if (mic) sstv_decoder_init_mic(decoder,publish,NULL);
            else if (mode==SSTV_LSB) sstv_decoder_init_lsb(decoder,offset,publish,NULL);
            else sstv_decoder_init(decoder,offset,publish,NULL);
            message(listening);
            ready=true;
        }
        sstv_decoder_feed(decoder,block,bytes/4);
        vRingbufferReturnItem(ring,block);
    }
}

// LVGL owns open/close. The USB producer only touches a persistent, bounded
// queue. A busy decoder must never hold up the spectrum or audio stream.
bool sstv_rx_open(void)
{
    const unsigned caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
    if (!mutex) mutex=xSemaphoreCreateMutex();
    if (!decoder) decoder=heap_caps_malloc(sstv_decoder_size(),caps);
    if (!ring) ring=xRingbufferCreateWithCaps(96*1024,RINGBUF_TYPE_BYTEBUF,caps);
    if (!mutex || !decoder || !ring) return false;
    if (sstv_mic_active() && !mic_task) {
        mic_task=psram_task_create(mic_capture,"sstv_mic",4096,NULL,9,tskNO_AFFINITY);
        if (!mic_task) return false;
    }
    if (!task) task=psram_task_create(sstv_worker,"sstv_rx",6144,NULL,4,tskNO_AFFINITY);
    if (!task) return false;
    xSemaphoreTake(mutex,portMAX_DELAY);
    if (!image) image=heap_caps_malloc(SSTV_MAX_WIDTH*SSTV_MAX_HEIGHT*2,caps);
    bool ok=image!=NULL;
    xSemaphoreGive(mutex);
    if (!ok) return false;
    sstv_album_init();
    sstv_rx_clear();
    xSemaphoreTake(mutex,portMAX_DELAY);
    entered_at=esp_timer_get_time();
    atomic_store(&entry_pending,!sstv_mic_active());
    atomic_store(&enabled,true);
    xSemaphoreGive(mutex);
    return true;
}

void sstv_rx_close(void)
{
    atomic_store(&enabled,false);
    if (!mutex) return;
    xSemaphoreTake(mutex,portMAX_DELAY);
    atomic_store(&entry_pending,false);
    atomic_fetch_add(&generation,1);
    atomic_store(&tuning,false);
    status.tuning=false;
    heap_caps_free(image);
    image=NULL;
    xSemaphoreGive(mutex);
}

void sstv_rx_clear(void)
{
    if (!mutex) return;
    xSemaphoreTake(mutex,portMAX_DELAY);
    // Clearing pixels must not abandon a half-completed dial/mode change.
    if (status.tuning) {
        ++status.frame;
        status.picture=(sstv_info_t){.name=""};
        xSemaphoreGive(mutex);
        return;
    }
    atomic_fetch_add(&generation,1);
    atomic_store(&tuning,false);
    error_until=resume_after=0;
    status=(sstv_status_t){.message="Waiting for USB I/Q",.frame=status.frame+1,
                           .picture={.name=""}};
    if (sstv_mic_active()) strlcpy(status.message,"Starting microphone",sizeof(status.message));
    xSemaphoreGive(mutex);
}

void sstv_rx_push(const int16_t *iq, size_t pairs)
{
    if (!sstv_mic_active()) enqueue(iq,pairs);
}

unsigned sstv_rx_read(sstv_status_t *s, uint32_t frame, unsigned first,
                      uint16_t *pixels, unsigned capacity)
{
    *s=(sstv_status_t){.message="SSTV inactive",.picture={.name=""}};
    if (!atomic_load(&enabled)) return 0;
    xSemaphoreTake(mutex,portMAX_DELAY);
    unsigned n=0;
    if (image) {
        *s=status;
        if (!s->receiving && esp_timer_get_time()<error_until)
            strlcpy(s->message,"Tune failed. Check KX3",sizeof(s->message));
        if (frame!=s->frame) first=0;
        if (pixels && s->picture.rows>first) {
            n=s->picture.rows-first;
            if (n>capacity) n=capacity;
            memcpy(pixels,image+first*s->picture.width,n*s->picture.width*2);
        }
    }
    xSemaphoreGive(mutex);
    return n;
}
#endif
