// See mdns_svc.h.
//
// Announces the Tab5 as "qmx.local" and advertises its web server, so an
// operator never has to know the IP address. That matters more here than on a
// typical device: this one roams between remembered networks (wifi.c), so its
// address changes without anyone deciding it should - a hotel lease one evening,
// a phone hotspot the next.

#include "mdns_svc.h"
#include "util/mem_ledger.h"   // DMA-pool bracket, 2026-10-04

#include "mdns.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

#include <string.h>

static const char *TAG = "mdns";

static bool s_up = false;
/* QDX port: the name follows the radio (see mdns_svc.h). s_qdx and s_up are
 * read and written under s_lock, so a radio identified while the responder is
 * starting on the WiFi task is never lost between the two. */
static bool s_qdx = false;
static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;
static portMUX_TYPE s_lock_init_mux = portMUX_INITIALIZER_UNLOCKED;

static void lock(void)
{
    portENTER_CRITICAL(&s_lock_init_mux);
    if (!s_lock) s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    portEXIT_CRITICAL(&s_lock_init_mux);
    xSemaphoreTake(s_lock, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(s_lock); }

/* The last identified radio, kept across a restart (2026-11-27, Mark N8MH:
 * "http://qdx.local sometimes cannot resolve"). His QDX opened on USB 135 s
 * after the Tab5 booted, and until then the name was qmx.local - a download
 * right after a restart found nothing. One byte in NVS, written only when the
 * radio type CHANGES, so a QDX user is qdx.local from boot. s_identified: a
 * radio identified this boot wins over the stored value. Caller holds s_lock. */
#define MDNS_NVS_NS  "mdns_svc"
#define MDNS_NVS_KEY "qdx"
static bool s_identified = false;
static bool s_loaded = false;
static void load_last_radio(void)
{
    if (s_loaded) return;
    s_loaded = true;
    if (s_identified) return;
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(MDNS_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (!KX3_PORT_RECEIVE_ONLY && nvs_get_u8(h, MDNS_NVS_KEY, &v) == ESP_OK) s_qdx = v != 0;
        nvs_close(h);
    }
}
static void save_last_radio(bool qdx)
{
    nvs_handle_t h;
    if (nvs_open(MDNS_NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    uint8_t v = 0xFF;
    if (nvs_get_u8(h, MDNS_NVS_KEY, &v) != ESP_OK || v != (qdx ? 1 : 0)) {
        if (nvs_set_u8(h, MDNS_NVS_KEY, qdx ? 1 : 0) == ESP_OK) nvs_commit(h);
    }
    nvs_close(h);
}

static const char *host_name(void)     { return s_qdx ? MDNS_SVC_HOSTNAME_QDX : MDNS_SVC_HOSTNAME; }
static const char *instance_name(void) { return s_qdx ? "QRP-Atlas (QDX)" : "QRP-Atlas (QMX)"; }

void mdns_svc_start(void)
{
    lock();
    // Idempotent: the got-IP path calls this on every connect, including the
    // reconnects and roams that are routine on this device. mdns_init() would
    // return an error on the second call, and the service list would be
    // duplicated - so own that here rather than making every caller remember.
    if (s_up) {
        unlock();
        ESP_LOGD(TAG, "already running");
        return;
    }

    load_last_radio();
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        // Not fatal, and deliberately not retried in a loop: the web server is
        // still reachable by IP, and the bottom bar shows it. A name is a
        // convenience, not a dependency.
        ESP_LOGW(TAG, "mdns_init failed (%s) - reachable by IP only", esp_err_to_name(err));
        unlock();
        return;
    }

    if ((err = mdns_hostname_set(host_name())) != ESP_OK) {
        ESP_LOGW(TAG, "hostname set failed (%s)", esp_err_to_name(err));
        mdns_free();
        unlock();
        return;
    }
#if KX3_PORT_RECEIVE_ONLY
    mdns_instance_name_set("KX3 Panadapter");
#else
    mdns_instance_name_set(instance_name());
#endif

    // Advertise the web UI. Browsers and OS service browsers list it, which is
    // how someone finds the device without being told anything at all.
    const esp_app_desc_t *app = esp_app_get_description();
    mdns_txt_item_t txt[] = {
        { "path", "/" },
        { "fw",   app ? app->version : "" },
    };
    if ((err = mdns_service_add(NULL, "_http", "_tcp", 80, txt,
                                sizeof(txt) / sizeof(txt[0]))) != ESP_OK) {
        // The name still resolves without the service record, so this is worth a
        // line but not worth tearing mDNS down for.
        ESP_LOGW(TAG, "service advert failed (%s) - name still resolves", esp_err_to_name(err));
    }

    s_up = true;
    ESP_LOGI(TAG, "responder up: http://%s.local (and its IP, as before)", host_name());
    unlock();
    MEM_LEDGER("mdns responder");   // DMA-pool bracket, 2026-10-04
}

bool mdns_svc_is_up(void)
{
    return s_up;
}

void mdns_svc_set_radio(bool qdx)
{
    if (KX3_PORT_RECEIVE_ONLY) return;
    lock();
    s_identified = true;
    save_last_radio(qdx);          /* writes only when the type changed */
    if (qdx == s_qdx) { unlock(); return; }
    s_qdx = qdx;
    if (!s_up) {
        /* Not announcing yet: mdns_svc_start() picks the name up. */
        unlock();
        return;
    }
    /* mdns_hostname_set() re-announces under the new name; the old one stops
     * answering (devices may cache it for a minute or two). */
    esp_err_t err = mdns_hostname_set(host_name());
    if (err == ESP_OK) mdns_instance_name_set(instance_name());
    if (err == ESP_OK)
        ESP_LOGI(TAG, "radio is a %s: now http://%s.local", qdx ? "QDX" : "QMX", host_name());
    else
        ESP_LOGW(TAG, "rename to %s.local failed (%s)", host_name(), esp_err_to_name(err));
    unlock();
}
