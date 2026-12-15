#include "kx3_port.h"
#if KX3_PORT_RECEIVE_ONLY
#include "album.h"
#include "pictures.h"
#include "preview.h"
#include "storage/sd_archive.h"
#include "net/webserver_ws.h"
#include "util/psram_task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <string.h>

#define DIRECTORY "/sdcard/qmx-panadapter/sstv"
#define RAM (MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)

typedef struct {
    uint16_t *pixels;
    unsigned vis,hz,serial;
    time_t utc;
} snapshot_t;

// One decoder producer, one card worker. The head stays in the FIFO during
// I/O and backoff. Even four PD290 frames occupy less than 4 MiB of PSRAM.
// Never perform I/O, allocate, or copy an image under the handoff lock.
enum { CAPACITY=4, READ_RETRIES=2 };
static SemaphoreHandle_t lock;
static TaskHandle_t worker;
static snapshot_t queue[CAPACITY];
static unsigned head, saves, latest_save, ticket;
static int64_t save_due, read_due;
static unsigned retry_seconds, read_failures;
static const char *last_save;
static bool copying,writing,requested,ready;
static sstv_query_t query;
static sstv_gallery_t result;

static const char no_card[]="TF card not mounted";
static const char busy[]="TF card busy";
static const char no_memory[]="Not enough memory";
static const char read_failed[]="Cannot read TF card";
static const char write_failed[]="TF write failed";
static const char low_dma[]="Waiting for TF transfer memory";
static const char saved[]="Saved to TF card";

void sstv_gallery_release(sstv_gallery_t *page)
{
    heap_caps_free(page->preview);
    heap_caps_free(page->thumbs);
    *page=(sstv_gallery_t){0};
}

static void browse(sstv_query_t q,sstv_gallery_t *out)
{
    if (!sstv_picture_list(DIRECTORY,q,out)) {
        *out=(sstv_gallery_t){.error=read_failed};
    } else if (out->count) {
        out->preview=heap_caps_malloc(SSTV_PREVIEW_WIDTH*SSTV_PREVIEW_HEIGHT*2,RAM);
        if (!out->preview) out->error=no_memory;
        out->thumbs=heap_caps_malloc(out->count*SSTV_THUMB_PIXELS*2,RAM);
        for (unsigned i=0;i<out->count;i++) {
            uint16_t *tiny=out->thumbs?out->thumbs+i*SSTV_THUMB_PIXELS:NULL;
            uint16_t *big=i==out->selected?out->preview:NULL;
            if (!tiny && !big) continue;
            if (sstv_picture_read(DIRECTORY,&out->photos[i],big,tiny)) {
                if (tiny) out->thumb_mask|=1u<<i;
            } else {
                if (big) {
                    heap_caps_free(big);
                    out->preview=NULL;
                    out->error="Cannot read this picture";
                } else if (!out->error) out->error=read_failed;
            }
        }
    }
}

static const char *card_operation(snapshot_t photo,sstv_query_t q,sstv_gallery_t *out)
{
    if (!sd_archive_is_mounted()) return no_card;
    if (!sd_archive_lock(1500)) return busy;
    const char *error=NULL;
    if (!sd_archive_is_mounted()) error=no_card;
    // SDSPI still needs internal DMA space for a sector plus command buffers,
    // even with a cache-line-aligned PSRAM source. Avoid starting a transaction
    // in a known trough. This check cannot substitute for handling I/O errors.
    else if (heap_caps_get_free_size(MALLOC_CAP_DMA|MALLOC_CAP_INTERNAL)<1024)
        error=low_dma;
    else {
        bool paused=webserver_ws_is_paused();
        if (!paused) webserver_ws_set_paused(true);
        if (photo.pixels) {
            if (!sstv_picture_write(DIRECTORY,photo.vis,photo.hz,photo.utc,photo.pixels))
                error=write_failed;
        } else browse(q,out);
        if (!paused) webserver_ws_set_paused(false);
    }
    sd_archive_unlock();
    return error;
}

// Wake for the earliest deadline or a freshly submitted job. A Refresh or
// a new picture must never cause a tight loop of failed card operations.
static void album_worker(void *unused)
{
    (void)unused;
    for (;;) {
        xSemaphoreTake(lock,portMAX_DELAY);
        int64_t now=esp_timer_get_time();
        writing=saves && now>=save_due;
        bool read_page=!writing && requested && now>=read_due;
        if (!writing && !read_page) {
            int64_t due=saves?save_due:INT64_MAX;
            if (requested && read_due<due) due=read_due;
            TickType_t wait=due==INT64_MAX ? portMAX_DELAY :
                pdMS_TO_TICKS((due-now+999)/1000);
            xSemaphoreGive(lock);
            ulTaskNotifyTake(pdTRUE,wait?wait:1);
            continue;
        }
        snapshot_t photo=writing?queue[head]:(snapshot_t){0};
        sstv_query_t q=query;
        unsigned id=ticket;
        if (read_page) requested=false;
        xSemaphoreGive(lock);

        sstv_gallery_t out={0};
        const char *error=card_operation(photo,q,&out);
        if (error) out.error=error;
        xSemaphoreTake(lock,portMAX_DELAY);
        now=esp_timer_get_time();
        if (photo.pixels) {
            writing=false;
            if (error) {
                retry_seconds=retry_seconds>=16?30:retry_seconds?2*retry_seconds:1;
                save_due=now+retry_seconds*1000000LL;
            } else {
                queue[head]=(snapshot_t){0};
                head=(head+1)%CAPACITY;
                saves--;
                save_due=retry_seconds=0;
                if (photo.serial==latest_save) last_save=saved;
            }
        } else if (ticket==id) {
            if (out.error && out.error!=no_card && out.error!=no_memory &&
                read_failures<READ_RETRIES) {
                requested=true;
                read_due=now+(++read_failures)*500000LL;
            } else {
                result=out;
                ready=true;
                out=(sstv_gallery_t){0};
            }
        }
        unsigned left=saves, delay=retry_seconds;
        xSemaphoreGive(lock);

        if (photo.pixels && !error) {
            heap_caps_free(photo.pixels);
            ESP_LOGI("sstv_sd","Saved VIS %u, %u pending",photo.vis,left);
        } else if (photo.pixels && delay<=16) {
            ESP_LOGW("sstv_sd","%s, VIS %u, %u pending, retry in %u s",
                     error,photo.vis,left,delay);
        }
        sstv_gallery_release(&out);
    }
}

void sstv_album_init(void)
{
    if (!lock) lock=xSemaphoreCreateMutex();
    if (lock && !worker) worker=psram_task_create(album_worker,"sstv_sd",12288,NULL,2,0);
}

bool sstv_album_saving(void)
{
    if (!worker) return false;
    xSemaphoreTake(lock,portMAX_DELAY);
    bool saving=copying || writing || (saves && !retry_seconds);
    xSemaphoreGive(lock);
    return saving;
}

unsigned sstv_album_pending(void)
{
    if (!worker) return 0;
    xSemaphoreTake(lock,portMAX_DELAY);
    unsigned count=saves+copying;
    xSemaphoreGive(lock);
    return count;
}

const char *sstv_album_status(bool show_last)
{
    if (!worker) return "TF storage unavailable";
    xSemaphoreTake(lock,portMAX_DELAY);
    bool pending=saves || copying;
    const char *text=(show_last || pending)?last_save:NULL;
    bool queued=pending && !text;
    if (queued)
        text=retry_seconds?"In RAM. Retrying TF save...":"Saving to TF card...";
    xSemaphoreGive(lock);
    if (queued && !sd_archive_is_mounted())
        return "In RAM. Waiting for TF card";
    if (text && text!=saved) return text;
    if (!sd_archive_is_mounted()) return no_card;
    return text?text:"TF card ready for auto-save";
}

// Snapshot before the decoder reuses its image. The producer only appends,
// so the worker can release earlier entries while the copy is in progress.
void sstv_album_save(const sstv_info_t *info,const uint16_t *pixels,uint32_t hz)
{
    if (!worker) return;
    sstv_info_t f=sstv_format(info->vis);
    if (!pixels || !f.name || info->width!=f.width || info->height!=f.height ||
        info->state!=SSTV_COMPLETE || info->rows!=f.height) return;
    xSemaphoreTake(lock,portMAX_DELAY);
    unsigned serial=++latest_save;
    if (saves==CAPACITY) {
        last_save="Queue full. Export latest PNG now";
        xSemaphoreGive(lock);
        return;
    }
    copying=true;
    last_save=NULL;
    xSemaphoreGive(lock);

    size_t bytes=f.width*f.height*2;
    snapshot_t photo={.vis=f.vis,.hz=hz,.serial=serial,.utc=time(NULL)};
    photo.pixels=heap_caps_aligned_alloc(128,bytes,RAM);
    if (photo.pixels) memcpy(photo.pixels,pixels,bytes);
    xSemaphoreTake(lock,portMAX_DELAY);
    copying=false;
    if (photo.pixels) {
        queue[(head+saves)%CAPACITY]=photo;
        ++saves;
    } else last_save="Low memory. Export latest PNG now";
    xSemaphoreGive(lock);
    if (photo.pixels) xTaskNotifyGive(worker);
}

void sstv_gallery_cancel(void)
{
    if (!worker) return;
    xSemaphoreTake(lock,portMAX_DELAY);
    ++ticket;
    requested=ready=false;
    sstv_gallery_t discard=result;
    result=(sstv_gallery_t){0};
    xSemaphoreGive(lock);
    sstv_gallery_release(&discard);
}

bool sstv_gallery_request(sstv_query_t q)
{
    if (!worker) return false;
    sstv_gallery_cancel();
    xSemaphoreTake(lock,portMAX_DELAY);
    query=q;
    read_due=read_failures=0;
    requested=true;
    xSemaphoreGive(lock);
    xTaskNotifyGive(worker);
    return true;
}

bool sstv_gallery_take(sstv_gallery_t *out)
{
    if (!worker) return false;
    xSemaphoreTake(lock,portMAX_DELAY);
    bool available=ready;
    if (ready) {
        ready=false;
        *out=result;
        result=(sstv_gallery_t){0};
    }
    xSemaphoreGive(lock);
    return available;
}
#endif
