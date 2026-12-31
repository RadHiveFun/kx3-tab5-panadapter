// KX3 implementation of the upstream checker, status and native update modal.
// One internal-stack task serializes checks, staging and boot selection. Only
// requests from the native dialog can move it beyond reading the small feed.
#include "kx3_port.h"
#if KX3_PORT_RECEIVE_ONLY
#include "kx3_ota.h"
#include "kx3_release.h"
#include "ota_update.h"
#include "update_check.h"
#include "net_quiet.h"
#include "bg_feed_gate.h"
#include "webserver_ws.h"
#include "wifi.h"
#include "ui/reader_view.h"
#include "display.h"
#include "dsp.h"
#include "cat.h"
#include "ft8_tx.h"
#include "ft8_qso.h"
#include "js8_ftx.h"
#include "rtty_tx.h"
#include "feat/sstv_tx.h"
#include "feat/psk31_tx.h"
#include "feat/voice_tx.h"
#include "wspr_tx.h"
#include "wspr_rx.h"
#include "storage/settings.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mbedtls/sha256.h"
#include "mbedtls/pk.h"
#include "kx3_ota_key.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#if !CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#error KX3 OTA requires bootloader rollback
#endif

#define CHECK_DELAY_US (30LL * 1000000)
#define CHECK_PERIOD_US (6LL * 3600 * 1000000)
#define RETRY_US (10LL * 60 * 1000000)
#define BLOCK 4096
#define STACK_BYTES 12288
static StackType_t stack[STACK_BYTES / sizeof(StackType_t)];
static StaticTask_t tcb;
static TaskHandle_t worker;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

typedef enum { NONE, CHECK, DOWNLOAD, INSTALL } request_t;
static request_t request;
static kx3_release_t offer;
static bool checking, available, installing;
static const char *check_error, *failure;  // only string literals
static ota_state_t state;
static uint32_t failures;
static int progress;
static const esp_partition_t *staged;

static bool busy(void)
{
    return cat_kx3_rx_blocked_by_tx() || cat_kx3_cw_busy() || cat_cw_send_queued() ||
           cat_radio_transmitting() || ft8_tx_get_status(NULL, 0, NULL) != FT8_TX_IDLE ||
           ft8_qso_is_busy(NULL, 0) || js8_ftx_active(NULL, NULL) ||
           rtty_tx_keyed() || psk31_tx_keyed() || sstv_tx_keyed() ||
           voice_tx_sending() >= 0 || wspr_tx_get_status(NULL, 0, NULL) != WSPR_TX_IDLE ||
           (wspr_rx_running() && settings_get_wspr_tx_en());
}

// Explicit open/fetch/read so 3xx responses never reach another origin.
// Length-limited reads below also handle GitHub's chunked responses.
static esp_http_client_handle_t open_github(const char *url, uint32_t expected)
{
    esp_http_client_config_t cfg = {
        .url = url, .timeout_ms = 15000, .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = true, .buffer_size = BLOCK,
        .user_agent = "RadHive-KX3-Tab5-Updater"
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return NULL;
    if (esp_http_client_open(c, 0) == ESP_OK) {
        int64_t n = esp_http_client_fetch_headers(c);
        if (esp_http_client_get_status_code(c) == 200 &&
            ((n > 0 && (expected ? n == expected : n <= KX3_MANIFEST_MAX)) ||
             (n == 0 && esp_http_client_is_chunked_response(c)))) return c;
    }
    esp_http_client_cleanup(c);
    return NULL;
}

static const char *check_feed(kx3_release_t *release, bool *newer)
{
    if (!wifi_is_connected()) return "Connect to Wi-Fi to check for updates.";
    if (net_quiet_active() || busy()) return "Finish the QSO and disarm TX first.";
    esp_http_client_handle_t c = open_github(KX3_OTA_FEED, 0);
    if (!c) return "Cannot reach the KX3 feed. Check Wi-Fi and UTC.";
    char body[KX3_MANIFEST_MAX + 1];
    int n = 0;
    while (n < (int)sizeof(body)) {
        int got = esp_http_client_read(c, body + n, sizeof(body) - n);
        if (got < 0) { n = -1; break; }
        if (!got) break;
        n += got;
    }
    bool ok = n > 0 && n <= KX3_MANIFEST_MAX && esp_http_client_is_complete_data_received(c);
    esp_http_client_cleanup(c);
    if (!ok || !kx3_release_parse(body, n, esp_app_get_description()->version, release, newer))
        return "Cannot verify the KX3 release list.";
    return NULL;
}

// IDF verification traverses the flash image with cache stalls. Follow
// upstream's DSP pause at verification only, and release TLS memory first.
static bool quiet_for_verify(void)
{
    dsp_set_transfer_quiet(true);
    for (int i = 0; i < 200; ++i) {
        if (dsp_transfer_quiet_settled()) return true;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return false;
}

// Same signature scheme as the G90 updater, with a separate product key.
// Bind the KX3 partition layout and product descriptor to the signed app.
static bool signature_ok(const uint8_t *hdr, const uint8_t *app, uint32_t size)
{
    uint32_t expected;
    memcpy(&expected, hdr + 8, sizeof(expected));  // little-endian ESP32-P4
    const unsigned n = hdr[KX3_OTA_META];
    if (memcmp(hdr, "KX3OTA1", 8) || expected != size || n < 8 || n > 72) return false;
    for (unsigned i = KX3_OTA_META + 1 + n; i < KX3_OTA_ENVELOPE; ++i)
        if (hdr[i]) return false;
    uint8_t data[KX3_OTA_META + 32 + KX3_APP_HEADER], hash[32];
    memcpy(data, hdr, KX3_OTA_META);
    memcpy(data + KX3_OTA_META, hdr + KX3_OTA_ENVELOPE, 32);
    memcpy(data + KX3_OTA_META + 32, app, KX3_APP_HEADER);
    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    bool ok = mbedtls_sha256(data, sizeof(data), hash, 0) == 0 &&
              mbedtls_pk_parse_public_key(&key, kx3_ota_key, sizeof(kx3_ota_key)) == 0 &&
              mbedtls_pk_verify(&key, MBEDTLS_MD_SHA256, hash, sizeof(hash),
                                hdr + KX3_OTA_META + 1, n) == 0;
    mbedtls_pk_free(&key);
    return ok;
}

static bool read_exact(esp_http_client_handle_t c, uint8_t *buf, uint32_t count, int64_t deadline)
{
    while (count) {
        int n = esp_http_client_read(c, (char *)buf, count);
        if (n <= 0 || esp_timer_get_time() >= deadline || busy()) return false;
        buf += n;
        count -= n;
    }
    return true;
}

static const char *stage(const kx3_release_t *r)
{
    const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
    const esp_partition_t *run = esp_ota_get_running_partition();
    char url[192];
    staged = NULL;
    if (!slot || !run || slot->address == run->address ||
        r->size < KX3_PACKAGE_PREFIX + KX3_APP_HEADER + 32 ||
        r->size - KX3_PACKAGE_PREFIX > slot->size)
        return "Incompatible app slot. Update by USB.";
    if (!kx3_release_newer(r->version, esp_app_get_description()->version) ||
        !kx3_release_url(r->version, url, sizeof(url))) return "Expected a newer KX3 release.";
    uint8_t *buf = heap_caps_malloc(BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return "Not enough memory. Close other views.";
    esp_http_client_handle_t c = NULL;
    esp_ota_handle_t handle = 0;
    mbedtls_sha256_context package, payload;
    mbedtls_sha256_init(&package);
    mbedtls_sha256_init(&payload);
    uint8_t hdr[KX3_PACKAGE_PREFIX], digest[32];
    const uint32_t size = r->size - KX3_PACKAGE_PREFIX;
    const char *error = "Cannot read this Tab5's partition table.";
    _Static_assert(BLOCK >= KX3_TABLE_BYTES && BLOCK >= KX3_APP_HEADER, "OTA buffer too small");
    if (esp_flash_read(NULL, buf, KX3_TABLE_OFFSET, KX3_TABLE_BYTES) != ESP_OK ||
        mbedtls_sha256(buf, KX3_TABLE_BYTES, digest, 0)) goto out;
    error = "Cannot open the tagged KX3 download.";
    c = open_github(url, r->size);
    if (!c) goto out;
    int64_t deadline = esp_timer_get_time() + 900LL * 1000000;
    error = "Cannot read the signed KX3 header.";
    if (!read_exact(c, hdr, sizeof(hdr), esp_timer_get_time() + 30000000)) goto out;
    error = "Flash layout changed. Update by USB.";
    if (memcmp(digest, hdr + KX3_OTA_ENVELOPE, sizeof(digest))) goto out;
    error = "Cannot start package verification.";
    if (mbedtls_sha256_starts(&package, 0) || mbedtls_sha256_starts(&payload, 0) ||
        mbedtls_sha256_update(&package, hdr, sizeof(hdr))) goto out;
    for (uint32_t pos = 0; pos < size;) {
        uint32_t count = size - pos;
        if (count > BLOCK) count = BLOCK;
        error = "Download interrupted. Check Wi-Fi and TX.";
        if (!read_exact(c, buf, count, deadline)) goto out;
        if (!pos) {
            error = "Wrong KX3 target or version.";
            if (!kx3_release_header(buf, count, r->version)) goto out;
            error = "Invalid KX3 update signature.";
            if (!signature_ok(hdr, buf, size)) goto out;
            error = "Radio busy. Try again when idle.";
            if (busy()) goto out;
            error = "Cannot open the inactive app slot.";
            if (esp_ota_begin(slot, OTA_WITH_SEQUENTIAL_WRITES, &handle) != ESP_OK) goto out;
        }
        error = "Package verification failed.";
        if (mbedtls_sha256_update(&package, buf, count) ||
            mbedtls_sha256_update(&payload, buf, count)) goto out;
        error = "Flash write failed. Current firmware kept.";
        if (esp_ota_write(handle, buf, count) != ESP_OK) goto out;
        pos += count;
        portENTER_CRITICAL(&mux);
        progress = (int)(pos * 99 / size);
        portEXIT_CRITICAL(&mux);
        vTaskDelay(pdMS_TO_TICKS(15));
    }
    char extra;
    error = "Wrong package length or SHA-256.";
    if (esp_http_client_read(c, &extra, 1) != 0 || !esp_http_client_is_complete_data_received(c) ||
        mbedtls_sha256_finish(&package, digest) || memcmp(digest, r->sha256, sizeof(digest))) goto out;
    error = "App differs from signed SHA-256.";
    if (mbedtls_sha256_finish(&payload, digest) || memcmp(digest, hdr + 12, sizeof(digest))) goto out;
    esp_http_client_cleanup(c);
    c = NULL;
    error = "Audio processing did not pause. Try again.";
    if (!quiet_for_verify()) goto out;
    error = "Radio busy. Try again when idle.";
    if (busy()) goto out;
    esp_err_t result = esp_ota_end(handle);  // consumes handle even on error
    handle = 0;
    error = "App verification failed. Current firmware kept.";
    if (result == ESP_OK) {
        staged = slot; // RAM only. A power cycle before confirmation keeps the current app.
        error = NULL;
    }
out:
    if (handle) esp_ota_abort(handle);
    if (c) esp_http_client_cleanup(c);
    mbedtls_sha256_free(&package);
    mbedtls_sha256_free(&payload);
    free(buf);
    return error;
}

static const char *activate(void)
{
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (!staged || !next || staged->address != next->address)
        return "App slot changed. Download again.";
    if (!quiet_for_verify()) return "Audio processing did not pause. Try again.";
    if (busy()) return "Radio busy. Try again when idle.";
    if (esp_ota_set_boot_partition(staged) != ESP_OK)
        return "Could not select the verified firmware.";
    display_set_brightness(0);
    vTaskDelay(pdMS_TO_TICKS(80));
    esp_restart();
    return NULL;
}

static void run_update(request_t action)
{
    const char *err = "Finish the QSO and disarm TX first.";
    if (cat_kx3_update_hold()) {
        if (!busy()) {
            net_quiet_hold();
            webserver_ws_set_paused(true);
            err = action == INSTALL ? activate() : stage(&offer);
            dsp_set_transfer_quiet(false);
            webserver_ws_set_paused(false);
            net_quiet_release();
        }
        cat_kx3_update_release();
    }
    if (err) ESP_LOGW("kx3_ota", "%s", err);
    portENTER_CRITICAL(&mux);
    installing = false;
    failure = err;
    if (err) { failures++; state = OTA_FAILED; progress = 0; }
    else { state = OTA_DONE; progress = 100; }
    portEXIT_CRITICAL(&mux);
}

// One iteration per timer tick or explicit request. Only this worker owns
// the deadline, so reconnects never race checks or an active download.
static void poll_once(void)
{
    static int64_t next;
    bool online = wifi_is_connected();
    int64_t now = esp_timer_get_time();
    if (!online) next = 0;
    else if (!next) next = now + CHECK_DELAY_US;
    bool due = online && now >= next && !net_quiet_active() && !bg_feed_gate_active() && !busy();
    portENTER_CRITICAL(&mux);
    request_t action = request;
    request = NONE;
    if (action == NONE && due && state != OTA_DONE && state != OTA_RUNNING) {
        action = CHECK;
        checking = true;
    }
    portEXIT_CRITICAL(&mux);
    if (action == NONE) return;
    if (action != CHECK) { run_update(action); return; }
    kx3_release_t found = {0};
    bool newer = false;
    const char *error = check_feed(&found, &newer);
    next = esp_timer_get_time() + (error ? RETRY_US : CHECK_PERIOD_US);
    portENTER_CRITICAL(&mux);
    check_error = error;
    checking = false;
    available = !error && newer;
    if (!error) offer = found;
    else memset(&offer, 0, sizeof(offer));
    if (state == OTA_FAILED) { state = OTA_IDLE; failure = NULL; }
    portEXIT_CRITICAL(&mux);
    reader_view_set_update_available(!error && newer ? found.version : "");
}

static void poll_task(void *unused)
{
    (void)unused;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        poll_once();
    }
}

void update_check_start(void)
{
    if (worker) return;
    // Flash calls must run on an internal stack. Do not reuse the upstream
    // PSRAM poller's stack for the worker that writes the inactive slot.
    worker = xTaskCreateStaticPinnedToCore(poll_task, "kx3_update", sizeof(stack),
                                         NULL, tskIDLE_PRIORITY + 2, stack, &tcb, 1);
    if (!worker) {
        portENTER_CRITICAL(&mux);
        check_error = "Updater unavailable. Restart the Tab5.";
        portEXIT_CRITICAL(&mux);
    }
}

void update_check_now(void)
{
    portENTER_CRITICAL(&mux);
    bool ok = worker && !checking && state != OTA_RUNNING && state != OTA_DONE;
    if (ok) { checking = true; request = CHECK; }
    portEXIT_CRITICAL(&mux);
    if (ok) xTaskNotifyGive(worker);
}

static bool submit(request_t action, const char *shown, char *err, size_t len)
{
    const char *why = NULL;
    if (net_quiet_active() || busy()) why = "Finish the QSO and disarm TX first.";
    else if (action == DOWNLOAD && !wifi_is_connected()) why = "Connect to Wi-Fi first.";
    portENTER_CRITICAL(&mux);
    if (!why) {
        if (!worker || checking || request != NONE || state == OTA_RUNNING)
            why = "Updater busy. Try again shortly.";
        else if (action == INSTALL ? state != OTA_DONE :
                 (state != OTA_IDLE || !available || !shown || strcmp(shown, offer.version)))
            why = "Offer changed. Check for updates again.";
        else {
            request = action;
            installing = action == INSTALL;
            state = OTA_RUNNING;
            progress = installing ? 100 : 0;
            failure = NULL;
        }
    }
    portEXIT_CRITICAL(&mux);
    if (why) { snprintf(err, len, "%s", why); return false; }
    xTaskNotifyGive(worker);
    return true;
}

bool kx3_ota_download(const char *shown, char *err, size_t len)
{
    return submit(DOWNLOAD, shown, err, len);
}

bool kx3_ota_install(char *err, size_t len)
{
    return submit(INSTALL, NULL, err, len);
}

#define SNAPSHOT(expr) do { portENTER_CRITICAL(&mux); result = (expr); portEXIT_CRITICAL(&mux); } while (0)
bool update_check_available(void) { bool result; SNAPSHOT(available); return result; }
bool update_check_in_progress(void) { bool result; SNAPSHOT(checking); return result; }
bool kx3_ota_installing(void) { bool result; SNAPSHOT(installing); return result; }
const char *kx3_ota_check_error(void) { const char *result; SNAPSHOT(check_error); return result; }
uint32_t ota_update_get_fail_seq(void) { uint32_t result; SNAPSHOT(failures); return result; }
bool ota_update_reboot_pending(void) { bool result; SNAPSHOT(state == OTA_DONE); return result; }

void update_check_get_latest(char *out, int len)
{
    if (!out || len <= 0) return;
    kx3_release_t copy;
    portENTER_CRITICAL(&mux); copy = offer; portEXIT_CRITICAL(&mux);
    snprintf(out, len, "%s", copy.version);
}

void ota_update_get_target_version(char *out, size_t len)
{
    if (!out || !len) return;
    portENTER_CRITICAL(&mux);
    kx3_release_t copy = offer;
    bool active = state != OTA_IDLE;
    portEXIT_CRITICAL(&mux);
    snprintf(out, len, "%s", active ? copy.version : "");
}

ota_state_t ota_update_get_state(int *pct, char *msg, size_t len)
{
    portENTER_CRITICAL(&mux);
    ota_state_t current = state;
    if (pct) *pct = progress;
    const char *reason = failure;
    portEXIT_CRITICAL(&mux);
    if (msg && len) snprintf(msg, len, "%s", reason ? reason : "");
    return current;
}
#endif
