#include "audio.h"
#include "util/kx3_tx_quiet.h"
#include "kx3_tx_pcm.h"
#include "feat/psk31_tx.h"
#include "cat.h"          // cat_is_ready - the dead-stream watchdog's CAT-alive test
#include "kx3_port.h"
#include "ft8/message.h"
#include "ft8/encode.h"
#include "ft8/constants.h"
#include "wspr_fano.h"
#include "usb_replug.h"   // the dead-stream watchdog's escalation
#include "util/usb_patch_counters.h"  // #189: report the silent USB patches' counts
#include "util/sock_probe.h"          // #313: socket-exhaustion canary
#include "dsp.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <math.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/ringbuf.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"  // MALLOC_CAP_SPIRAM for xRingbufferCreateWithCaps

#include "usb/uac_host.h"
#include "qdx_usb_tx.h"   // QDX TX: the playback interface is claimed here
#include <stdatomic.h>
#include "iq_balance.h"
#include "kx3_spur_filter.h"
#include "psram_task.h"
#include "ui.h"
#include "kx3_port.h"
#include "storage/settings.h"   // rx_source_is_real: which producer feeds the ring

static const char *TAG = "audio";

// Internal event types we put on our queue
typedef enum {
    AE_NONE = 0,
    AE_RX_CONNECTED,
    AE_TX_CONNECTED,
    AE_RX_DONE,
    AE_RX_DISCONNECTED,
    AE_TX_DISCONNECTED,
    AE_TRANSFER_ERROR,
} audio_evt_kind_t;

typedef struct {
    audio_evt_kind_t kind;
    uint8_t addr;
    uint8_t iface_num;
    uac_host_device_handle_t handle;
} audio_evt_t;

#define EVT_QUEUE_LEN          16
#define RX_BUF_BYTES           19200
// UAC driver-internal ring: 288000 B = 1.0 s of 48 kHz stereo 24-bit audio
// (#51 fix, was 19200 B = 66 ms). The post-decode storm (LVGL decode-list
// rebuild + dual-core LDPC, PSRAM-bus heavy) slows the drain for hundreds of
// ms every slot; at 66 ms of elasticity the driver overflowed and silently
// discarded whole ISO transfers (~200-650 ms of RF audio per slot, measured
// sample-exact via capture-window tiling), which destroyed each FT8 signal's
// opening Costas array on every slot after the first. Buffer >16 KB allocates
// from PSRAM (spill threshold), so the 280 KB costs nothing internal.
#define INTERNAL_RX_BUF_BYTES  288000
#define STATS_PERIOD_MS        1000

// Ring buffer holds decoded int16 stereo pairs (4 bytes per pair).
// 64 kB / 4 = 16384 pairs = ~341 ms of headroom @ 48 kHz
#define SAMPLE_RING_BYTES      (64 * 1024)

// Producer-side state
static TaskHandle_t s_audio_task = NULL;
static QueueHandle_t s_evt_queue = NULL;
static uac_host_device_handle_t s_uac_dev = NULL;

/* QDX TX (Mark Hammond N8MH's port). A playback interface announced at
 * enumeration is remembered here and probed only once CAT says the radio is
 * a QDX - CAT identification arrives after USB enumeration. */
static bool    s_qdx_tx_probe_pending = false;
static uint8_t s_qdx_tx_addr = 0, s_qdx_tx_iface = 0;
/* QDX TX monitor - see audio_tx_monitor_start() in audio.h. The counters are
 * written only by audio_task while s_txmon_on is set. */
static atomic_bool s_txmon_on = ATOMIC_VAR_INIT(false);
static volatile uint32_t s_txmon_n = 0, s_txmon_zero = 0, s_txmon_peak = 0;
static _Atomic(uac_host_device_handle_t) s_uac_tx_dev;
static atomic_uint s_tx_io_users;
static volatile bool s_tx_test_active = false;
/* Assembled PCB, 2026-10-18: OUT1 -18 dB with MIC gain10 gives four ALC
 * bars,1W RF and SWR1.0 into20W dummy load at7.074MHz DATA A. Retain the
 * full menu range for other radio gain/power settings. */
static volatile int s_tx_output_db = -18;
#if KX3_PORT_TX_BENCH_ENABLED
static volatile bool s_tx_keyed_test_active = false;
static volatile bool s_tx_keyed_test_stop_requested = false;
static volatile bool s_tx_digital_test_active = false;
static atomic_bool s_ftx_pcm_active;
bool kx3_tx_quiet_active(void) { return atomic_load(&s_ftx_pcm_active); }
static audio_tx_digital_stats_t s_tx_digital_stats;
static uint8_t s_tx_digital_tones[FT4_NN];
#endif

// Partial-frame carry and its measurement. Six bytes covers the upstream QMX
// 24-bit frame; the KX3 bridge uses four-byte stereo 16-bit frames.
// process_rx() because the 1 Hz stats logger below reports the counters.
// Full reasoning lives at process_rx().
static uint8_t  s_carry[6];
static size_t   s_carry_len = 0;
static uint32_t s_misalign_events = 0;
static uint32_t s_misalign_bytes  = 0;
#if KX3_PORT_RECEIVE_ONLY
static bool s_spur_compatible;
#endif

void audio_reset_frame_alignment(void)
{
    s_carry_len = 0;
#if KX3_PORT_RECEIVE_ONLY
    __atomic_store_n(&s_spur_compatible, false, __ATOMIC_RELAXED);
    kx3_spur_source_reset();
#endif
}
static RingbufHandle_t s_ring = NULL;
static uint8_t *s_ring_storage = NULL;   // where the ring's 64 KB landed (PSRAM vs internal)

// Periodic heap watchdog: logs internal-DRAM free + largest contiguous block
// (what the SDIO/USB DMA paths actually need) plus the sample-ring address, so
// internal-RAM pressure is always visible on the serial console without needing
// QMX connected or an FT8 slot to complete. Fires every 10 s.
//
// v2 (2026-07-13, FT4 cyan-flash fix): O(1) queries ONLY on the periodic
// path. heap_caps_get_largest_free_block() walks every block of the internal
// heaps inside the heap spinlock — an interrupts-off critical section long
// enough to delay the core-0 MIPI-DSI frame-restart ISR and blank the panel
// for a frame (the FT4 "full-screen cyan flash"). Core-pinning does NOT
// contain it (hardware-verified: a core-0 heap op spins ints-off waiting for
// the same lock), so the walk itself has to go. free/min/psram-free are
// cached counters (O(1), tiny lock). The lblk walk runs ONLY when internal
// free has sunk below an emergency threshold — fragmentation forensics on a
// nearly-exhausted heap is worth a one-frame blink; steady state is not.
#define HEAP_WD_LBLK_EMERGENCY_BYTES (24 * 1024)
static void heap_watchdog_task(void *arg)
{
    (void)arg;
    int s_heap_quiet = 5;   // first healthy report after 10 s, then every 60 s
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));

        // Standing USB patches #7/#8 turn two aborts into survivable errors but
        // may not log from the interrupt path, so they count instead and this is
        // where the count is read (TODO #189). Prints only on change, so a
        // healthy device stays quiet and the line appearing IS the evidence.
        usb_patch_counters_report();
        /* #313: the socket table filling up is silent - two listeners stop
         * accepting while ping, CAT and FT8 all keep working. One socket()
         * plus close(), change-detected, so a healthy device stays quiet. */
        sock_probe_report();

        size_t i_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        size_t i_min  = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
        size_t p_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        if (i_free < HEAP_WD_LBLK_EMERGENCY_BYTES) {
            size_t i_lblk = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
            ESP_LOGW(TAG, "HEAP: int free=%uKB (min=%uKB lblk=%uKB LOW!)  psram free=%uKB  ring@%p[%s]",
                     (unsigned)(i_free / 1024), (unsigned)(i_min / 1024), (unsigned)(i_lblk / 1024),
                     (unsigned)(p_free / 1024), (void *)s_ring_storage,
                     (((uintptr_t)s_ring_storage >> 24) == 0x4F) ? "INTERNAL" : "PSRAM");
        } else if (++s_heap_quiet >= 6) {
            // Every 60 s when healthy (2026-09-13 log audit: it was 6 W lines a
            // minute). The LOW branch above still reports every 10 s.
            s_heap_quiet = 0;
            // TEMP DIAGNOSTIC (2026-07-26): dma= tracks the MALLOC_CAP_DMA pool.
            // SD failures show it exhausted (704 B largest block) while general
            // internal RAM is fine (31 KB largest) - this time series shows WHEN
            // it drains. get_free_size is an O(1) counter query so it is safe
            // here; largest_free_block walks the heap with interrupts off and
            // must NEVER go on this periodic path (that caused the FT4 cyan
            // flash), which is why only "free" is reported.
            /* #313: sock= is the LWIP socket headroom, CACHED so this 10 s
               line costs no real probe of its own (sock_probe.h explains why
               the uncached call must not go on a polled path). It is here so a
               SOAK captures the trend - the wedge took 10 h to appear and the
               only reading anyone had was after the fact. A steady figure that
               walks down over hours is the leak; a steady one is not. */
            ESP_LOGW(TAG, "HEAP: int free=%uKB (min=%uKB)  dma free=%uB  psram free=%uKB  sock=%d  ring@%p[%s]",
                     (unsigned)(i_free / 1024), (unsigned)(i_min / 1024),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
                     (unsigned)(p_free / 1024), sock_probe_free_cached(6, 10000),
                     (void *)s_ring_storage,
                     (((uintptr_t)s_ring_storage >> 24) == 0x4F) ? "INTERNAL" : "PSRAM");
        }
    }
}

// Stats (touched from RX context, snapshot from task)
static volatile uint32_t s_samples_this_period = 0;
static volatile int16_t  s_peak_left  = 0;
static volatile int16_t  s_peak_right = 0;
static volatile uint32_t s_dropped_this_period = 0;
static volatile uint32_t s_dropped_total = 0;   // running since boot (per-slot delta diag)
static int64_t s_period_start_us = 0;
static uint64_t s_rate_measure_pairs = 0;
static uint64_t s_rate_measure_us = 0;
static volatile uint32_t s_rx_source_rate_hz = 0;

// Discovered at runtime
static uint32_t s_sample_freq = 0;
static uint8_t  s_channels    = 0;
static uint8_t  s_bit_res     = 0;

bool audio_kx3_spur_compatible(void)
{
#if KX3_PORT_RECEIVE_ONLY
    return __atomic_load_n(&s_spur_compatible, __ATOMIC_RELAXED);
#else
    return false;
#endif
}

// Set when the UAC stream (re)starts; cleared on the first batch of real
// samples, at which point the flat-spectrum floor is re-seeded so a stale
// floor from before a QMX power cycle doesn't linger.
static atomic_bool s_flat_reset_pending = false;
#if KX3_PORT_RECEIVE_ONLY
static int64_t s_rx_last_data_us;
#define KX3_RX_FLOOR_GAP_US 500000  /* tolerate normal USB transfer batching */
#endif

/* RX stream restart (Mark N8MH, 2026-12-05, build 22). The UAC driver
 * resubmits an IN transfer only when it COMPLETES (uac_host.c, the IN done
 * callback): a failed one is dropped and reported as TRANSFER_ERROR, and the
 * pipe halts, so the other seven in flight never complete either. Measured:
 * at key-down on 80 m one transfer failed with status 5 (OVERFLOW), the
 * receive stream fell to 0 pairs/s and stayed there while CAT answered. The
 * cure is the driver's own suspend + resume: halt, flush and clear the
 * endpoint, then resubmit every transfer. Deferred while a TX burst holds the
 * link - the restart sends SET_INTERFACE to the radio, and a QDX's receive
 * stream is all zeros while keyed anyway. Set from audio_task only. */
static bool s_rx_restart_pending = false;
/* A transfer error alone is not a dead stream: if the pipe did not halt, the
 * other transfers keep delivering. Restart only once no data has arrived for
 * RX_RESTART_QUIET_US since the error, so a healthy stream is never cut. */
#define RX_RESTART_QUIET_US 1000000
static int64_t s_rx_last_data_us = 0;
static int64_t s_rx_err_us = 0;     // 0: restart requested by the ladder, no wait
static const char *s_rx_restart_why = "";
static volatile bool s_txmon_rx_failed = false;   // the stream failed during the burst

// Consumer (stub DSP) stats
// Forward decls
static void audio_task(void *arg);
static void uac_lib_event_cb(uint8_t addr, uint8_t iface_num,
                             const uac_host_driver_event_t event, void *arg);
static void uac_dev_event_cb(uac_host_device_handle_t dev_hdl,
                             const uac_host_device_event_t event, void *arg);

esp_err_t audio_init(void)
{
    ESP_LOGI(TAG, "Audio init (Phase 3.3 - ring-buffered int16 stereo + stub consumer)");

    s_evt_queue = xQueueCreate(EVT_QUEUE_LEN, sizeof(audio_evt_t));
    if (!s_evt_queue) return ESP_ERR_NO_MEM;

    // Allocate the 64 KB sample ring from PSRAM, not the scarce internal DRAM
    // that SDIO/USB host DMA depend on. This ring is CPU-accessed only (the
    // UAC background task copies samples in via xRingbufferSend, the FFT task
    // reads them out) — nothing DMAs into it directly — so a PSRAM backing is
    // safe and PSRAM bandwidth (~hundreds of MB/s) dwarfs the ~190 KB/s rate.
    // Frees ~64 KB internal, giving the WiFi-over-SDIO TX path the contiguous
    // DMA headroom it was starving for (see transport_drv_sta_tx crash).
    s_ring = xRingbufferCreateWithCaps(SAMPLE_RING_BYTES, RINGBUF_TYPE_BYTEBUF,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_ring) {
        // Record WHERE the ring storage landed so the heap watchdog can report
        // it: PSRAM on the P4 maps to 0x48000000+, internal SRAM to 0x4FF00000+.
        StaticRingbuffer_t *st = NULL;
        xRingbufferGetStaticBuffer(s_ring, &s_ring_storage, &st);
    }
    if (!s_ring) {
        ESP_LOGE(TAG, "Failed to create sample ring buffer (%d bytes)",
                 SAMPLE_RING_BYTES);
        return ESP_ERR_NO_MEM;
    }

    // IQ balance initialized from main.c after settings load
    iq_balance_set_enabled(true);  // Phase A: hardcoded ON for first test
    ESP_LOGI(TAG, "IQ balance correction: ENABLED");
    ESP_LOGI(TAG, "Sample ring buffer: %d bytes (~%lu ms @ 48k stereo int16)",
             SAMPLE_RING_BYTES,
             (unsigned long)(SAMPLE_RING_BYTES / 4 * 1000 / 48000));

    // Start the periodic internal-heap watchdog (every 10 s; v2 = O(1)-only,
    // see heap_watchdog_task's comment).
/* ⚠ Stack raised 2026-10-10. Measured headroom was 780 B of 3072 (75% used)
 * via /api/cmd {"action":"stacks"}. ⛔ That watermark only reports paths
 * ALREADY TAKEN, and this task's DEEP path is the emergency
 * heap dump below the low-heap threshold, which had NOT run.
 * This stack is in PSRAM, where 12.6 MB was free, so the margin costs
 * nothing from the internal or DMA pools - see the same lesson paid for
 * twice on the two web stacks in webserver.h. */
    psram_task_create(heap_watchdog_task, "heap_wd", 6144, NULL, 1, tskNO_AFFINITY);

    /* ⛔ A REAL SOURCE GETS THE RING AND NOTHING ELSE.
     *
     * The ES7210 capture channel and the USB host cannot coexist: bringing up
     * the I2S RX side claims a second GDMA channel and the DMA-capable RAM
     * the host needs for its endpoints, so CDC-ACM/CAT cannot claim theirs
     * (the same reason rx_audio.c's preopen creates a TX-ONLY channel).
     * Installing the driver here and then never opening a device would still
     * spend that RAM and leave a background task polling nothing.
     *
     * Returning here leaves the ring, the IQ-balance state and the heap
     * watchdog exactly as the USB path has them, so line_in.c only has to
     * supply samples. */
    if (rx_source_is_real(settings_get_rx_source())) {
        ESP_LOGW(TAG, "RX source is %s - UAC host driver NOT installed",
                 rx_source_str(settings_get_rx_source()));
        return ESP_OK;
    }

    const uac_host_driver_config_t cfg = {
        .create_background_task = true,
        .task_priority = 5,
        .stack_size = 4096,
        .core_id = 0,
        .callback = uac_lib_event_cb,
        .callback_arg = NULL,
    };
    esp_err_t err = uac_host_install(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uac_host_install failed: 0x%x (%s)",
                 err, esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "UAC host driver installed");

    // Priority 6 (#51 root-cause fix, was 3): audio_task is the only pump from
    // the UAC driver's tiny internal buffer (19200 B = 66 ms of audio) into the
    // sample ring. At priority 3 it sat BELOW taskLVGL (4, same core 0), and the
    // post-decode FT8 decode-list rebuild ran hundreds of ms of solid pri-4 LVGL
    // work - starving audio_task past the 66 ms elasticity, so the UAC driver
    // silently discarded ~200-650 ms of audio EVERY slot (measured sample-exact:
    // consecutive capture windows advanced ~174-177.5k samples instead of
    // 180000). That hole destroyed each signal's opening Costas sync array ->
    // sync scores collapsed 5-13 pts (SNR unchanged) -> decode yield fell from
    // ~60/slot (slot 0/1, before any decode/UI storm exists) to a fraction.
    // Nothing on this device outranks irreplaceable RF samples; the drain loop
    // is a trivial memcpy, so pri 6 costs the UI nothing measurable.
    BaseType_t ok = xTaskCreatePinnedToCore(
        audio_task, "audio_task", 4096, NULL, 6, &s_audio_task, 0);
    if (ok != pdPASS) return ESP_FAIL;

    return ESP_OK;
}

/* ⭐ WHICH DIAL EACH SAMPLE BELONGS TO (#298).
 *
 * A spectrum is built from audio that left the radio a while ago, so drawing it
 * against the dial as it is NOW puts it in the wrong place - the trace slides
 * the way the VFO went and every waterfall row carries a different error, which
 * is the diagonal smear seen on the bench.
 *
 * ⛔ AND A TIME-BASED CONSTANT CANNOT FIX IT. Measured twice on 2026-08-31 by
 * commanding a 2 kHz step and watching the raw bins arrive: the audio moved
 * between 565 and 653 ms on one run and between 104 and 312 ms on the next -
 * the same rig, minutes apart, better than a factor of two. Frame spacing was
 * ~100 ms, so that is not measurement noise. Any fixed SPECTRUM_LATENCY would
 * be right for one run and wrong for the next.
 *
 * So the dial travels WITH THE SAMPLES instead, indexed by a monotonic pair
 * counter rather than by wall time. Scheduling jitter, ring depth and how often
 * the FFT gets to run all stop mattering: sample number N was captured under
 * exactly one dial, whenever it happens to be processed.
 *
 * ⚠ ONE FIXED OFFSET REMAINS, and it is the one that is genuinely fixed:
 * AUDIO_USB_QUEUE_PAIRS. Samples reach this ring having already sat in the USB
 * isochronous queue, which is CONFIGURED depth - 8 URBs x 40 packets x 1 ms
 * (CONFIG_UAC_NUM_ISOC_URBS / _NUM_PACKETS_PER_URB, deliberately deep for #51).
 * That part cannot vary the way scheduling does. If those Kconfig values ever
 * change, this must change with them. */
#define AUDIO_USB_QUEUE_PAIRS   (320 * 48)      /* 320 ms at 48 kHz */
#define AUDIO_DIAL_TRAIL_N      24

static uint64_t s_pairs_written = 0;            /* monotonic, written side */
static uint64_t s_pairs_read    = 0;            /* monotonic, read side    */
static struct { uint64_t at_pair; uint32_t hz; } s_dial_trail[AUDIO_DIAL_TRAIL_N];
static int      s_dial_trail_n  = 0;
static uint32_t s_dial_now      = 0;

void audio_note_dial_hz(uint32_t hz)
{
    if (hz == s_dial_now) return;
    s_dial_now = hz;
    /* This dial applies to samples that reach the ring AFTER the ones already
     * queued in USB - hence the offset. Everything downstream is exact. */
    int i = s_dial_trail_n % AUDIO_DIAL_TRAIL_N;
    s_dial_trail[i].at_pair = s_pairs_written + AUDIO_USB_QUEUE_PAIRS;
    s_dial_trail[i].hz      = hz;
    s_dial_trail_n++;
}

/* The dial in force for the sample at monotonic index `pair`. */
static uint32_t dial_for_pair(uint64_t pair)
{
    uint32_t best = 0; uint64_t best_at = 0; bool found = false;
    int have = (s_dial_trail_n < AUDIO_DIAL_TRAIL_N) ? s_dial_trail_n : AUDIO_DIAL_TRAIL_N;
    for (int k = 0; k < have; k++) {
        int idx = (s_dial_trail_n - 1 - k) % AUDIO_DIAL_TRAIL_N;
        if (idx < 0) idx += AUDIO_DIAL_TRAIL_N;
        uint64_t at = s_dial_trail[idx].at_pair;
        if (at <= pair && (!found || at > best_at)) {
            best = s_dial_trail[idx].hz; best_at = at; found = true;
        }
    }
    return found ? best : s_dial_now;
}

uint32_t audio_dial_for_last_read(void)
{
    return dial_for_pair(s_pairs_read);
}

size_t audio_read_samples(int16_t *dst, size_t max_pairs, uint32_t timeout_ms)
{
    if (!s_ring || !dst || max_pairs == 0) return 0;

    size_t want_bytes = max_pairs * sizeof(int16_t) * 2;
    size_t got_bytes = 0;
    void *item = xRingbufferReceiveUpTo(
        s_ring, &got_bytes, pdMS_TO_TICKS(timeout_ms), want_bytes);
    if (!item) return 0;

    memcpy(dst, item, got_bytes);
    vRingbufferReturnItem(s_ring, item);
    size_t pairs = got_bytes / (sizeof(int16_t) * 2);
    s_pairs_read += pairs;
    return pairs;
}

/* Push I/Q pairs into the same ring the UAC path feeds.
 *
 * ⛔ THE ONLY OTHER PRODUCER, and it exists so that everything downstream -
 * the FFT, the waterfall, zoom, the S-meter, the FT8/JS8/WSPR capture ring -
 * stays exactly as it was. line_in.c synthesises the quadrature channel with
 * a Hilbert transform and hands the result over here, so the shape of what
 * reaches the ring is identical to what the QMX sends: interleaved int16
 * I,Q at 48 kHz. Nothing after this point has to know which one is running.
 *
 * ⛔ NEVER BOTH AT ONCE. The two sources are mutually exclusive at boot (see
 * rx_source_t) - audio_init() does not even install the UAC driver when a
 * real source is selected - so there is no second writer to serialise with.
 *
 * Drops are counted on the same counters as the UAC path, so the existing
 * "DROPPED=" diagnostics mean the same thing for either source. */
void audio_push_pairs(const int16_t *iq, size_t pairs)
{
    if (!s_ring || !iq || pairs == 0) return;
    size_t bytes = pairs * sizeof(int16_t) * 2;
    if (xRingbufferSend(s_ring, iq, bytes, 0) == pdTRUE) {
        s_pairs_written       += pairs;
        s_samples_this_period += pairs;
    } else {
        s_dropped_this_period += pairs;
        s_dropped_total       += pairs;
    }
}

size_t audio_ring_backlog_pairs(void)
{
    if (!s_ring) return 0;
    size_t free_bytes = xRingbufferGetCurFreeSize(s_ring);
    size_t used = (free_bytes < SAMPLE_RING_BYTES) ? (SAMPLE_RING_BYTES - free_bytes) : 0;
    return used / (sizeof(int16_t) * 2);
}

uint32_t audio_get_dropped_total(void)
{
    return s_dropped_total;
}

bool audio_uac_active(void)
{
    return s_uac_dev != NULL;
}

uint32_t audio_rx_source_rate_hz(void)
{
    return s_rx_source_rate_hz;
}

static atomic_bool s_playback_owned;

// Pin only individual driver calls. Disconnect removes the handle first,
// then waits for current calls without waiting for CAT or the whole message.
static uac_host_device_handle_t tx_io_begin(void)
{
    atomic_fetch_add(&s_tx_io_users, 1);
    uac_host_device_handle_t dev = atomic_load(&s_uac_tx_dev);
    if (!dev) atomic_fetch_sub(&s_tx_io_users, 1);
    return dev;
}

static void tx_io_end(void)
{
    atomic_fetch_sub(&s_tx_io_users, 1);
}

static uac_host_device_handle_t tx_detach(void)
{
    uac_host_device_handle_t dev = atomic_exchange(&s_uac_tx_dev, NULL);
    if (!dev) return NULL;
#if KX3_PORT_TX_BENCH_ENABLED
    s_tx_digital_test_active = false;
#endif
    while (atomic_load(&s_tx_io_users)) vTaskDelay(1);
    return dev;
}

bool audio_tx_claim_playback(void)
{
    if (atomic_exchange(&s_playback_owned, true)) return false;
    uac_host_device_handle_t dev = tx_io_begin();
    bool ready = dev && uac_host_device_tx_begin(dev) == ESP_OK && dev == s_uac_tx_dev;
    if (dev) tx_io_end();
    if (!ready) {
        atomic_store(&s_playback_owned, false);
        return false;
    }
    return true;
}

void audio_tx_release_playback(void)
{
    atomic_store(&s_playback_owned, false);
}

bool audio_tx_ready(void)
{
    return s_uac_tx_dev != NULL;
}

int audio_tx_output_db(void)
{
    return s_tx_output_db;
}

esp_err_t audio_tx_set_output_db(int db)
{
    if (db < KX3_TX_OUTPUT_MIN_DB || db > KX3_TX_OUTPUT_MAX_DB)
        return ESP_ERR_INVALID_ARG;
#if KX3_PORT_TX_BENCH_ENABLED
    if (atomic_load(&s_playback_owned) || s_tx_keyed_test_active || s_tx_digital_test_active ||
        cat_kx3_is_transmitting()) return ESP_ERR_INVALID_STATE;
#endif
    uac_host_device_handle_t dev = tx_io_begin();
    if (!dev) return ESP_ERR_INVALID_STATE;

    esp_err_t err = uac_host_device_set_volume_db(dev, (int16_t)(db * 256));
    tx_io_end();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "KX3 playback OUT1 level %d dB failed: 0x%x (%s)",
                 db, err, esp_err_to_name(err));
        return err;
    }
    s_tx_output_db = db;
    ESP_LOGI(TAG, "KX3 playback OUT1 level set to %d dB", db);
    return ESP_OK;
}

esp_err_t audio_tx_write_frames(const int16_t *stereo, size_t frames,
                                uint32_t timeout_ms)
{
    if (!stereo || frames == 0) return ESP_ERR_INVALID_ARG;
    if (frames > UINT32_MAX / (sizeof(int16_t) * 2U)) return ESP_ERR_INVALID_SIZE;
    uac_host_device_handle_t dev = tx_io_begin();
    if (!dev) return ESP_ERR_INVALID_STATE;
    esp_err_t err = uac_host_device_write(dev, (uint8_t *)stereo,
                                          (uint32_t)(frames * sizeof(int16_t) * 2U),
                                          pdMS_TO_TICKS(timeout_ms));
    tx_io_end();
    return err;
}

bool audio_tx_test_active(void)
{
    return s_tx_test_active;
}

static void audio_tx_test_task(void *arg)
{
    (void)arg;
    // Exactly 1 kHz at 48 kHz. The table is scaled by seven to 28672 peak
    // (-1.2 dBFS), making the deliberately attenuated analogue output easy to
    // distinguish from noise. Both channels carry the same tone.
    static const int16_t sine_1k[48] = {
        0, 535, 1060, 1567, 2048, 2493, 2896, 3250,
        3547, 3784, 3956, 4061, 4096, 4061, 3956, 3784,
        3547, 3250, 2896, 2493, 2048, 1567, 1060, 535,
        0, -535, -1060, -1567, -2048, -2493, -2896, -3250,
        -3547, -3784, -3956, -4061, -4096, -4061, -3956, -3784,
        -3547, -3250, -2896, -2493, -2048, -1567, -1060, -535,
    };
    static int16_t pcm[480 * 2]; // 10 ms, stereo
    for (size_t i = 0; i < 480; ++i) {
        int16_t sample = (int16_t)(sine_1k[i % 48] * 7);
        pcm[2 * i] = sample;
        pcm[2 * i + 1] = sample;
    }

    ESP_LOGW(TAG, "KX3 TX-audio path test started: 1 kHz, -1.2 dBFS, 30 s; CAT keying remains locked");
    TickType_t wake = xTaskGetTickCount();
    for (unsigned block = 0; block < 3000 && s_tx_test_active; ++block) {
        esp_err_t err = audio_tx_write_frames(pcm, 480, 100);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "TX-audio test stopped at block %u: 0x%x (%s)",
                     block, err, esp_err_to_name(err));
            break;
        }
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(10));
    }

    memset(pcm, 0, sizeof(pcm));
    for (unsigned block = 0; block < 10 && s_uac_tx_dev; ++block) {
        if (audio_tx_write_frames(pcm, 480, 100) != ESP_OK) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    s_tx_test_active = false;
    audio_tx_release_playback();
    ESP_LOGI(TAG, "KX3 TX-audio path test ended; silence queued");
    vTaskDelete(NULL);
}

bool audio_tx_test_start(void)
{
    if (!s_uac_tx_dev || s_tx_test_active
#if KX3_PORT_TX_BENCH_ENABLED
        || s_tx_keyed_test_active || s_tx_digital_test_active
#endif
    ) return false;
    if (!audio_tx_claim_playback()) return false;
    s_tx_test_active = true;
    BaseType_t ok = xTaskCreatePinnedToCore(audio_tx_test_task, "kx3_tx_audio_test",
                                            4096, NULL, 3, NULL, 1);
    if (ok != pdPASS) {
        s_tx_test_active = false;
        audio_tx_release_playback();
        return false;
    }
    return true;
}

#if KX3_PORT_TX_BENCH_ENABLED
bool audio_tx_keyed_test_active(void)
{
    return s_tx_keyed_test_active;
}

static void audio_tx_keyed_test_task(void *arg)
{
    const uint32_t seconds = (uint32_t)(uintptr_t)arg;
    const bool extended = seconds > 3;
    static const int16_t sine_1k[48] = {
        0, 535, 1060, 1567, 2048, 2493, 2896, 3250,
        3547, 3784, 3956, 4061, 4096, 4061, 3956, 3784,
        3547, 3250, 2896, 2493, 2048, 1567, 1060, 535,
        0, -535, -1060, -1567, -2048, -2493, -2896, -3250,
        -3547, -3784, -3956, -4061, -4096, -4061, -3956, -3784,
        -3547, -3250, -2896, -2493, -2048, -1567, -1060, -535,
    };
    static int16_t pcm[480 * 2];
    static int16_t silence[480 * 2];
    memset(silence, 0, sizeof(silence));

    /* 28672 peak = -1.2 dBFS. This exact PCM level was accepted unkeyed at
     * about 10 mV RMS on the physical codec output. */
    for (size_t i = 0; i < 480; ++i) {
        int16_t sample = (int16_t)(sine_1k[i % 48] * 7);
        pcm[2 * i] = sample;
        pcm[2 * i + 1] = sample;
    }

    ESP_LOGW(TAG, "KX3 keyed calibration preparing: 1 kHz, -1.2 dBFS, %"PRIu32" s, OUT1 %d dB",
             seconds, s_tx_output_db);
    for (unsigned block = 0; block < 10; ++block) {
        if (audio_tx_write_frames(silence, 480, 100) != ESP_OK) goto done;
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (s_tx_keyed_test_stop_requested) goto done;
    esp_err_t begin_err = cat_kx3_tx_tone_begin(cat_get_frequency(), extended,
                                                &s_tx_keyed_test_stop_requested);
    if (begin_err != ESP_OK) goto done;

    TickType_t wake = xTaskGetTickCount();
    for (unsigned block = 0; block < seconds * 100U &&
         !s_tx_keyed_test_stop_requested; ++block) {
        // The longer calibration retains the digital transmitter's two-second
        // lease. A stalled writer cannot leave the radio keyed for 30 seconds.
        if (extended && cat_kx3_tx_bench_stream_heartbeat() != ESP_OK) break;
        esp_err_t err = audio_tx_write_frames(pcm, 480, 100);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "KX3 keyed tone stopped at block %u: 0x%x (%s)",
                     block, err, esp_err_to_name(err));
            break;
        }
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(10));
    }

    /* Remove audio while the radio is still keyed, then explicitly return to
     * receive. This prevents a trailing partial packet from becoming RF. */
    for (unsigned block = 0; block < 20 && s_uac_tx_dev; ++block) {
        if (audio_tx_write_frames(silence, 480, 100) != ESP_OK) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (cat_kx3_tx_bench_end() != ESP_OK)
        ESP_LOGE(TAG, "KX3 calibration: receive confirmation pending");

done:
    s_tx_keyed_test_active = false;
    audio_tx_release_playback();
    ESP_LOGI(TAG, "KX3 keyed calibration ended; silence queued and RX requested");
    psram_task_park();
}

bool audio_tx_keyed_test_start(void)
{
    return audio_tx_keyed_test_start_duration(3);
}

void audio_tx_keyed_test_stop(void)
{
    s_tx_keyed_test_stop_requested = true;
}

bool audio_tx_keyed_test_start_duration(uint32_t seconds)
{
    if (seconds < 1 || seconds > 30) return false;
    const char *mode = cat_get_mode_str();
    cat_kx3_status_t kx3;
    cat_get_kx3_status(&kx3);
    if (!s_uac_tx_dev || !cat_is_ready() || s_tx_test_active ||
        s_tx_keyed_test_active || s_tx_digital_test_active ||
        cat_kx3_tx_bench_active() ||
        !mode || strcmp(mode, "DiGi") != 0 || kx3.data_submode != 0) {
        return false;
    }
    if (!audio_tx_claim_playback()) return false;
    s_tx_keyed_test_stop_requested = false;
    s_tx_keyed_test_active = true;
    // The HTTP/DSP workload can leave <4KB contiguous internal RAM. PCM is
    // static and USB/CAT copy it into their own buffers. Park/reap the PSRAM
    // stack so self-deletion never needs another internal-RAM cleanup task.
    psram_task_reap();
    TaskHandle_t task = psram_task_create_reapable(
        audio_tx_keyed_test_task, "kx3_tx_keyed_test", 4096,
        (void *)(uintptr_t)seconds, 5, 1);
    if (!task) {
        s_tx_keyed_test_active = false;
        audio_tx_release_playback();
        ESP_LOGE(TAG, "KX3 calibration task allocation failed (PSRAM stack)");
        return false;
    }
    return true;
}

bool audio_tx_digital_test_active(void)
{
    return s_tx_digital_test_active;
}

void audio_tx_digital_test_stats(audio_tx_digital_stats_t *out)
{
    if (out) *out = s_tx_digital_stats;
}

void audio_tx_digital_abort(void)
{
    s_tx_digital_test_active = false;
}

static bool digital_pcm_protocol(audio_tx_digital_protocol_t protocol,
                                  kx3_tx_pcm_protocol_t *pcm, const char **name)
{
    switch (protocol) {
    case AUDIO_TX_DIGITAL_FT8: *pcm = KX3_TX_PCM_FT8; *name = "FT8"; break;
    case AUDIO_TX_DIGITAL_FT4: *pcm = KX3_TX_PCM_FT4; *name = "FT4"; break;
    case AUDIO_TX_DIGITAL_WSPR: *pcm = KX3_TX_PCM_WSPR; *name = "WSPR"; break;
    case AUDIO_TX_DIGITAL_JS8: *pcm = KX3_TX_PCM_JS8; *name = "JS8 Normal"; break;
    case AUDIO_TX_DIGITAL_JS8_FAST: *pcm = KX3_TX_PCM_JS8_FAST; *name = "JS8 Fast"; break;
    case AUDIO_TX_DIGITAL_JS8_TURBO: *pcm = KX3_TX_PCM_JS8_TURBO; *name = "JS8 Turbo"; break;
    case AUDIO_TX_DIGITAL_JS8_SLOW: *pcm = KX3_TX_PCM_JS8_SLOW; *name = "JS8 Slow"; break;
    default: return false;
    }
    return true;
}

/* One full-speed OUT transfer is four 10 ms writes. Keep at most three
 * transfers in flight, counting the one playing. Only wait at transfer
 * boundaries and never hold a driver lock between polls. */
#if defined(ESP_PLATFORM) && (CONFIG_UAC_NUM_PACKETS_PER_URB != 40 || CONFIG_UAC_NUM_ISOC_URBS < 3)
#error KX3 USB playback requires 40 packets per transfer and at least three transfers
#endif
bool audio_tx_usb_wait(const audio_tx_stream_t *stream, bool expect_audio, bool drain)
{
    audio_tx_digital_stats_t *stats = stream->stats;
    const int64_t deadline = esp_timer_get_time() + (drain ? 180000 : 60000);
    for (;;) {
        if (!stream->running(stream->context)) return false;
        unsigned pending;
        uac_host_device_handle_t dev = tx_io_begin();
        if (!dev) break;
        esp_err_t err = uac_host_device_tx_window(dev, &pending, expect_audio);
        tx_io_end();
        if (err != ESP_OK) break;
        if (stats && pending > stats->peak_pending)
            stats->peak_pending = pending;
        if (expect_audio && !pending) {
            // The preceding tone finished before its successor was ready.
            // Never restart the isochronous pipe halfway through a message.
            if (stats) stats->queue_empty++;
            break;
        }
        if (drain ? pending == 0 : pending < 3)
            return stream->running(stream->context);
        if (esp_timer_get_time() >= deadline) break;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    if (stats) stats->write_errors++;
    return false;
}

static bool ftx_stream_running(const volatile void *context)
{
    const volatile bool *cancel = context;
    return s_tx_digital_test_active && !(cancel && *cancel);
}

static bool audio_tx_digital_run_impl(audio_tx_digital_protocol_t protocol,
                                      const uint8_t *tones, size_t tone_count,
                                      float base_hz, bool bench_prefill,
                                      const volatile bool *cancel)
{
    const char *name;
    kx3_tx_pcm_protocol_t pcm_protocol;
    if (!digital_pcm_protocol(protocol, &pcm_protocol, &name)) return false;
    const size_t pulse_count =
        kx3_tx_pcm_workspace_floats(pcm_protocol, KX3_AUDIO_SAMPLE_RATE);
    float *pulse = pulse_count ? heap_caps_malloc(pulse_count * sizeof(float),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    static int16_t pcm[480 * 2];
    static int16_t silence[480 * 2];
    memset(silence, 0, sizeof(silence));
    bool keyed = false;
    // All validated FT8, FT4 and JS8 messages share the same USB pacing.
    // Keep the independent WSPR and fixed bench waveforms on their own cadence.
    const bool paced = !bench_prefill && protocol != AUDIO_TX_DIGITAL_WSPR;
    const audio_tx_stream_t stream = {
        .running = ftx_stream_running, .context = cancel, .stats = &s_tx_digital_stats
    };
    unsigned saved_priority = 0;
    int64_t last_submit_us = 0;

    kx3_tx_pcm_t synth;
    if ((pulse_count && !pulse) || !kx3_tx_pcm_init(&synth, pcm_protocol, tones,
                                    tone_count, base_hz, 28672.0f,
                                    KX3_AUDIO_SAMPLE_RATE, pulse, pulse_count)) {
        ESP_LOGE(TAG, "KX3 %s PCM could not allocate/init generator", name);
        goto done;
    }
    s_tx_digital_stats.total_frames = synth.total_frames;
    /* STOP may arrive while allocating or initializing the pulse workspace. */
    if (!s_tx_digital_test_active || (cancel && *cancel)) goto done;

    ESP_LOGI(TAG, "KX3 %s PCM starting: base %.1f Hz, OUT1 %d dB%s",
             name, (double)base_hz, s_tx_output_db,
             bench_prefill ? " (bench)" : "");
    if (bench_prefill) {
        for (unsigned block = 0; block < 10; ++block) {
            if (audio_tx_write_frames(silence, 480, 100) != ESP_OK) {
                s_tx_digital_stats.write_errors++;
                goto done;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    const uint32_t dial = cat_get_frequency();
    const uint32_t rf_lo = dial + (uint32_t)floorf(base_hz);
    const uint32_t rf_hi = dial + (uint32_t)ceilf(base_hz +
        synth.max_tone * (float)KX3_AUDIO_SAMPLE_RATE / synth.samples_per_symbol);
    if (paced) atomic_store(&s_ftx_pcm_active, true);
    esp_err_t begin_err = cat_kx3_tx_pcm_begin(dial, rf_lo, rf_hi, bench_prefill,
                                               &s_tx_digital_test_active, cancel);
    if (begin_err != ESP_OK) {
        if (begin_err != ESP_ERR_INVALID_STATE) s_tx_digital_stats.watchdog_errors++;
        goto done;
    }
    keyed = true;
    if (paced) {
        saved_priority = uxTaskPriorityGet(NULL);
        if (saved_priority < 4) vTaskPrioritySet(NULL, 4);
    }

    TickType_t wake = xTaskGetTickCount();
    int64_t target_us = esp_timer_get_time();
    while (!kx3_tx_pcm_done(&synth) && s_tx_digital_test_active &&
           !(cancel && *cancel)) {
        size_t frames = kx3_tx_pcm_render(&synth, pcm, 480);
        if (frames == 0) break;
        const bool submit = paced && audio_tx_submits_transfer(s_tx_digital_stats.blocks_sent);
        if (submit && !audio_tx_usb_wait(&stream, s_tx_digital_stats.blocks_sent >= 4, false))
            goto done;
        if (paced && (!s_tx_digital_test_active || (cancel && *cancel))) goto done;
        int64_t now = esp_timer_get_time();
        if (now > target_us + 3000) s_tx_digital_stats.late_blocks++;
        if (now - target_us > s_tx_digital_stats.max_late_us)
            s_tx_digital_stats.max_late_us = (uint32_t)(now - target_us);
        esp_err_t err = audio_tx_write_frames(pcm, frames, paced ? 10 : 100);
        if (err != ESP_OK) {
            s_tx_digital_stats.write_errors++;
            ESP_LOGE(TAG, "KX3 %s PCM write stopped at frame %" PRIu32
                          ": 0x%x (%s)",
                     name, s_tx_digital_stats.frames_sent,
                     err, esp_err_to_name(err));
            // A failed stream cannot carry the normal silence tail. Return
            // to receive immediately and report this write failure once.
            goto done;
        }
        s_tx_digital_stats.frames_sent += (uint32_t)frames;
        s_tx_digital_stats.blocks_sent++;
        if (submit) {
            int64_t sent = esp_timer_get_time();
            if (last_submit_us && sent - last_submit_us > s_tx_digital_stats.max_submit_gap_us)
                s_tx_digital_stats.max_submit_gap_us = (uint32_t)(sent - last_submit_us);
            last_submit_us = sent;
        }
        if (paced && (!s_tx_digital_test_active || (cancel && *cancel))) goto done;

        if ((s_tx_digital_stats.blocks_sent % 50U) == 0U &&
            cat_kx3_tx_bench_stream_heartbeat() != ESP_OK) {
            s_tx_digital_stats.watchdog_errors++;
            if (paced) goto done;
            break;
        }
        const unsigned gap = paced ? audio_tx_pacing_ms(s_tx_digital_stats.blocks_sent) : 10;
        if (!gap) continue;
        target_us += (int64_t)frames * 1000000LL / KX3_AUDIO_SAMPLE_RATE + (gap - 10) * 1000;
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(gap));
    }

    if (paced && (!s_tx_digital_test_active || (cancel && *cancel) || !kx3_tx_pcm_done(&synth)))
        goto done;
    /* Silence is sent while still keyed. Renew once first so cleanup retains
     * its full two-second safety window even after a complete message. */
    if (cat_kx3_tx_bench_stream_heartbeat() != ESP_OK) {
        s_tx_digital_stats.watchdog_errors++;
        goto done;
    }
    // JS8 Fast and Turbo leave two or three 10 ms blocks in the last
    // transfer. Finish it under the same continuity guard as the tones,
    // then queue five whole silence transfers. Padding is never message data.
    const unsigned pad = paced ? audio_tx_pad_blocks(s_tx_digital_stats.blocks_sent) : 0;
    for (unsigned block = 0; block < pad + 20 && s_uac_tx_dev; ++block) {
        if (paced && (!s_tx_digital_test_active || (cancel && *cancel))) goto done;
        const bool submit = paced && audio_tx_submits_transfer(s_tx_digital_stats.blocks_sent + block);
        if (submit && !audio_tx_usb_wait(&stream, block < pad, false)) goto done;
        if (audio_tx_write_frames(silence, 480, paced ? 10 : 100) != ESP_OK) {
            s_tx_digital_stats.write_errors++;
            if (paced) goto done;
            break;
        }
        if (submit && block < pad) {
            const int64_t gap_us = esp_timer_get_time() - last_submit_us;
            if (gap_us > s_tx_digital_stats.max_submit_gap_us)
                s_tx_digital_stats.max_submit_gap_us = (uint32_t)gap_us;
        }
        if (paced && (!s_tx_digital_test_active || (cancel && *cancel))) goto done;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (paced && !audio_tx_usb_wait(&stream, false, true)) goto done;

done:
    if (keyed && cat_kx3_tx_bench_end() != ESP_OK) {
        s_tx_digital_stats.rx_unconfirmed = true;
        ESP_LOGE(TAG, "KX3 %s: receive confirmation pending", name);
    }
    if (paced) {
        if (keyed && saved_priority < 4) vTaskPrioritySet(NULL, saved_priority);
        atomic_store(&s_ftx_pcm_active, false);
        ESP_LOGI(TAG, "KX3 %s OUT peak_pending=%" PRIu32 " empty=%" PRIu32
                      " max_late_us=%" PRIu32 " max_submit_gap_us=%" PRIu32,
                 name, s_tx_digital_stats.peak_pending, s_tx_digital_stats.queue_empty,
                 s_tx_digital_stats.max_late_us, s_tx_digital_stats.max_submit_gap_us);
    }
    if (pulse) heap_caps_free(pulse);
    bool complete = keyed && !s_tx_digital_stats.rx_unconfirmed &&
                    s_tx_digital_test_active && !(cancel && *cancel) &&
                    s_tx_digital_stats.total_frames > 0 &&
                    s_tx_digital_stats.frames_sent ==
                        s_tx_digital_stats.total_frames &&
                    s_tx_digital_stats.write_errors == 0 &&
                    s_tx_digital_stats.watchdog_errors == 0;
    s_tx_digital_stats.active = false;
    s_tx_digital_test_active = false;
    audio_tx_release_playback();
    ESP_LOGI(TAG, "KX3 %s PCM ended: frames=%" PRIu32 "/%" PRIu32
                  " blocks=%" PRIu32 " late=%" PRIu32 " write=%" PRIu32
                  " watchdog=%" PRIu32 "; RX requested",
             name, s_tx_digital_stats.frames_sent,
             s_tx_digital_stats.total_frames, s_tx_digital_stats.blocks_sent,
             s_tx_digital_stats.late_blocks, s_tx_digital_stats.write_errors,
             s_tx_digital_stats.watchdog_errors);
    return complete;
}

bool audio_tx_digital_run(audio_tx_digital_protocol_t protocol,
                          const uint8_t *tones, size_t tone_count,
                          float base_hz, const volatile bool *cancel)
{
    const size_t expected = protocol == AUDIO_TX_DIGITAL_WSPR ? WSPR_NSYM :
        (protocol == AUDIO_TX_DIGITAL_FT4 ? FT4_NN : FT8_NN);
    kx3_tx_pcm_protocol_t pcm_protocol;
    const char *name;
    if (!digital_pcm_protocol(protocol, &pcm_protocol, &name) ||
        (cancel && *cancel) || !tones || tone_count != expected || !isfinite(base_hz) ||
        base_hz < 100.0f || base_hz > 2800.0f ||
        !s_uac_tx_dev || !cat_is_ready() || s_tx_test_active ||
        s_tx_keyed_test_active || s_tx_digital_test_active ||
        cat_kx3_tx_bench_active()) return false;

    if (!audio_tx_claim_playback()) return false;
    memset(&s_tx_digital_stats, 0, sizeof(s_tx_digital_stats));
    s_tx_digital_stats.active = true;
    s_tx_digital_stats.protocol = protocol;
    s_tx_digital_test_active = true;
    return audio_tx_digital_run_impl(protocol, tones, tone_count, base_hz, false, cancel);
}

static void audio_tx_digital_test_task(void *arg)
{
    audio_tx_digital_protocol_t protocol =
        (audio_tx_digital_protocol_t)(intptr_t)arg;
    const size_t tone_count = protocol == AUDIO_TX_DIGITAL_FT4 ? FT4_NN : FT8_NN;
    audio_tx_digital_run_impl(protocol, s_tx_digital_tones, tone_count,
                              1500.0f, true, NULL);
    vTaskDelete(NULL);
}

bool audio_tx_digital_test_start(audio_tx_digital_protocol_t protocol)
{
    if (protocol != AUDIO_TX_DIGITAL_FT8 &&
        protocol != AUDIO_TX_DIGITAL_FT4) return false;
    const char *mode = cat_get_mode_str();
    cat_kx3_status_t kx3;
    cat_get_kx3_status(&kx3);
    if (!s_uac_tx_dev || !cat_is_ready() || s_tx_test_active ||
        s_tx_keyed_test_active || s_tx_digital_test_active ||
        cat_kx3_tx_bench_active() || !mode || strcmp(mode, "DiGi") != 0 ||
        kx3.data_submode != 0) return false;

    ftx_message_t msg;
    if (ftx_message_encode_std(&msg, NULL, "CQ", "K1ABC", "FN20") !=
        FTX_MESSAGE_RC_OK) return false;
    if (!audio_tx_claim_playback()) return false;
    if (protocol == AUDIO_TX_DIGITAL_FT4)
        ft4_encode(msg.payload, s_tx_digital_tones);
    else
        ft8_encode(msg.payload, s_tx_digital_tones);

    memset(&s_tx_digital_stats, 0, sizeof(s_tx_digital_stats));
    s_tx_digital_stats.active = true;
    s_tx_digital_stats.protocol = protocol;
    s_tx_digital_stats.total_frames =
        (protocol == AUDIO_TX_DIGITAL_FT4 ? FT4_NN * 2304U : FT8_NN * 7680U);
    s_tx_digital_test_active = true;
    BaseType_t ok = xTaskCreatePinnedToCore(
        audio_tx_digital_test_task, "kx3_tx_pcm_test", 6144,
        (void *)(intptr_t)protocol, 5, NULL, 1);
    if (ok != pdPASS) {
        s_tx_digital_test_active = false;
        s_tx_digital_stats.active = false;
        audio_tx_release_playback();
        return false;
    }
    return true;
}
#endif

void audio_request_reset(void)
{
    atomic_store(&s_flat_reset_pending, true);
}

void audio_tx_monitor_start(void)
{
    atomic_store(&s_txmon_on, false);
    s_txmon_n = 0; s_txmon_zero = 0; s_txmon_peak = 0;
    s_txmon_rx_failed = false;
    atomic_store(&s_txmon_on, true);
}

void audio_tx_monitor_stop_log(const char *what)
{
    if (!atomic_exchange(&s_txmon_on, false)) return;
    const uint32_t n = s_txmon_n, z = s_txmon_zero, pk = s_txmon_peak;
    if (n == 0) {
        ESP_LOGI(TAG, "QDX TX monitor (%s): no receive data while keyed",
                 what ? what : "TX");
        return;
    }
    const unsigned pct = (unsigned)((uint64_t)z * 100u / n);
    /* A stream that FAILED mid-burst delivers a few ms of pairs and stops, so
     * the percentage describes those ms only - it says nothing about keying. */
    const bool rx_failed = s_txmon_rx_failed;
    s_txmon_rx_failed = false;
    ESP_LOGI(TAG, "QDX TX monitor (%s): receive stream while keyed %u%% exact zeros "
             "(%lu of %lu pairs), peak %lu%s",
             what ? what : "TX", pct, (unsigned long)z, (unsigned long)n,
             (unsigned long)pk,
             rx_failed ? " - the receive stream FAILED during the burst"
                       : (pct >= 99 ? "" : " - QDX not solidly keyed for part of it?"));
}

/* QDX playback probe (Mark Hammond N8MH, 2026-11-18, without his session and
 * descriptor-validation scaffolding). Runs on audio_task once CAT has
 * identified a QDX and a playback interface was announced. Opens the
 * interface briefly, checks it is the QDX's (0483:A34C, iface 4, TX), offers
 * each alternate setting to qdx_usb_tx_note_alt(), closes, then lets
 * qdx_usb_tx_prepare() claim it suspended - early, while the heap still has
 * the aligned blocks the driver needs (the Mini-FT8 recipe). Keys nothing. */
static void qdx_probe_playback(uint8_t addr, uint8_t iface_num)
{
    const uac_host_device_config_t cfg = {
        .addr = addr, .iface_num = iface_num,
        .buffer_size = 4096, .buffer_threshold = 1024,
        .callback = NULL, .callback_arg = NULL,
    };
    uac_host_device_handle_t dev = NULL;
    esp_err_t err = uac_host_device_open(&cfg, &dev);
    if (err != ESP_OK || !dev) {
        ESP_LOGW(TAG, "QDX playback probe: open failed (%s) - QDX TX unavailable",
                 esp_err_to_name(err));
        return;
    }
    uac_host_dev_info_t info = {0};
    err = uac_host_get_device_info(dev, &info);
    if (err != ESP_OK || info.VID != 0x0483 || info.PID != 0xA34C ||
        info.iface_num != QDX_USB_TX_PLAYBACK_IFACE || info.type != UAC_STREAM_TX) {
        ESP_LOGW(TAG, "QDX playback probe: not the QDX playback interface "
                      "(%s, %04x:%04x iface %u) - QDX TX unavailable",
                 esp_err_to_name(err), info.VID, info.PID, info.iface_num);
        (void)uac_host_device_close(dev);
        return;
    }
    /* Stop at the interface's real alternate-setting count: the QDX has ONE,
     * and asking for alt 2 made uac-host log an E-line on every connect. */
    const uint8_t alt_max = (info.iface_alt_num >= 1 && info.iface_alt_num <= 4)
                          ? info.iface_alt_num : 4;
    for (uint8_t alt_no = 1; alt_no <= alt_max; ++alt_no) {
        uac_host_dev_alt_param_t alt = {0};
        if (uac_host_get_device_alt_param(dev, alt_no, &alt) != ESP_OK) break;
        qdx_usb_tx_note_alt(addr, iface_num, alt_no, &alt);
    }
    err = uac_host_device_close(dev);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "QDX playback probe: close failed (%s) - not claiming it",
                 esp_err_to_name(err));
        return;
    }
    qdx_usb_tx_prepare();
}

static void uac_lib_event_cb(uint8_t addr, uint8_t iface_num,
                             const uac_host_driver_event_t event, void *arg)
{
    audio_evt_t e = { .addr = addr, .iface_num = iface_num };
    switch (event) {
    case UAC_HOST_DRIVER_EVENT_RX_CONNECTED:
        e.kind = AE_RX_CONNECTED;
        ESP_LOGI(TAG, "Lib event: RX_CONNECTED addr=%u iface=%u", addr, iface_num);
        if (s_evt_queue) xQueueSend(s_evt_queue, &e, 0);
        break;
    case UAC_HOST_DRIVER_EVENT_TX_CONNECTED:
        e.kind = AE_TX_CONNECTED;
        ESP_LOGI(TAG, "Lib event: TX_CONNECTED addr=%u iface=%u", addr, iface_num);
        if (s_evt_queue) xQueueSend(s_evt_queue, &e, 0);
        psk31_tx_iface(addr, iface_num);
        break;
    default:
        ESP_LOGI(TAG, "Lib event %d addr=%u iface=%u", (int)event, addr, iface_num);
        break;
    }
}

static void uac_dev_event_cb(uac_host_device_handle_t dev_hdl,
                             const uac_host_device_event_t event, void *arg)
{
    audio_evt_t e = { .addr = 0, .iface_num = 0, .handle = dev_hdl };
    switch (event) {
    case UAC_HOST_DEVICE_EVENT_RX_DONE:
        e.kind = AE_RX_DONE;
        break;
    case UAC_HOST_DEVICE_EVENT_TRANSFER_ERROR:
        e.kind = AE_TRANSFER_ERROR;
        break;
    case UAC_HOST_DRIVER_EVENT_DISCONNECTED:
        e.kind = arg == &s_uac_tx_dev ? AE_TX_DISCONNECTED : AE_RX_DISCONNECTED;
        break;
    default:
        return;
    }
    if (s_evt_queue) xQueueSend(s_evt_queue, &e, 0);
}

static void log_stats(void)
{
    int64_t now = esp_timer_get_time();
    if (s_period_start_us == 0) { s_period_start_us = now; return; }
    int64_t elapsed_us = now - s_period_start_us;
    if (elapsed_us < STATS_PERIOD_MS * 1000) return;

    uint32_t samples = s_samples_this_period;
    int16_t  pL = s_peak_left;
    int16_t  pR = s_peak_right;
    uint32_t dropped = s_dropped_this_period;
    s_samples_this_period = 0;
    s_peak_left = 0;
    s_peak_right = 0;
    s_dropped_this_period = 0;
    s_period_start_us = now;

    uint32_t pairs_per_sec = (uint32_t)((uint64_t)samples * 1000000ULL / (uint64_t)elapsed_us);

    // The RX-audio resampler needs the USB PRODUCER's true rate. Measuring
    // inside its codec-paced consumer loop created positive feedback: a late
    // consumer looked like a slow source, which made it stretch more audio and
    // become later still. Average complete UAC delivery here over five seconds;
    // USB transfer batching makes one-second snapshots legitimately swing by
    // about one transfer on either side of 48 kHz.
    s_rate_measure_pairs += samples;
    s_rate_measure_us += (uint64_t)elapsed_us;
    if (s_rate_measure_us >= 5000000ULL) {
        s_rx_source_rate_hz = (uint32_t)(s_rate_measure_pairs * 1000000ULL /
                                         s_rate_measure_us);
        s_rate_measure_pairs = 0;
        s_rate_measure_us = 0;
    }

    // Dead-stream watchdog (Roy KI0ER, two field reports 2026-08-07: decode
    // list blank while TX still works; his reproducible trigger is exiting the
    // QMX's own menu, which stops the IQ audio stream and it never resumes).
    // The decode-side watchdog cannot catch this - it stands down during TX/QSO
    // (Roy was auto-answering) - but the SIGNATURE here is unambiguous: the UAC
    // device is open, CAT answers polls, and not one audio pair arrives. A
    // working QMX in IQ mode streams ~48000 pairs/s without exception.
    //
    // Escalation, deliberately slow and capped, cheapest step first:
    //   30 s  -> re-assert IQ mode (Q9 1;). Free and invisible. Added after
    //            the menu-visit trigger was understood: Q9 is SESSION state on
    //            the QMX, and a trip through its menu can drop it - in which
    //            case the radio is working perfectly and simply is not being
    //            asked for IQ audio any more. Nothing to reset, nothing to
    //            power-cycle; just ask again.
    //   60 s  -> restart the UAC stream (suspend + resume). Was a "soft
    //            reset" that only re-seeded the spectrum floor - a no-op for
    //            a stream that delivers nothing (Mark N8MH, 2026-12-05).
    //   120 s -> QMX only: ONE usb_replug() (VBUS cycle - the recovery Roy performs by
    //            hand as a QMX power-cycle, minus the walk). Cap of 2 replugs
    //            per connection so a genuinely dead radio cannot put the port
    //            in a cycle loop; any real audio resets everything.
    //
    // Stands down entirely while the operator has paused CAT: a deliberate trip
    // into the QMX's own menu produces this exact signature, and yanking VBUS
    // under the operator's hands would be the worst possible response to it.
    {
        static int s_silent_secs = 0;
        static int s_replug_used = 0;
        if (pairs_per_sec > 0 || !s_uac_dev || !cat_is_ready() || cat_user_pause_active()) {
            if (pairs_per_sec > 0) s_replug_used = 0;
            s_silent_secs = 0;
        } else {
            s_silent_secs += STATS_PERIOD_MS / 1000;
            if (s_silent_secs == 30) {
                ESP_LOGW(TAG, "dead stream: 30 s of silence with CAT alive - re-asserting IQ mode");
                cat_request_iq_reassert();
            } else if (s_silent_secs == 60) {
                /* Was audio_request_reset(), which only re-seeds the spectrum
                 * floor on the next real sample - it cannot start a stream
                 * that delivers none, so this rung did nothing (Mark N8MH,
                 * 2026-12-05). Restart the UAC stream itself. */
                ESP_LOGW(TAG, "dead stream: 60 s of silence with CAT alive - restarting the USB audio stream");
                s_rx_restart_pending = true;
                s_rx_restart_why = "60 s of silence";
                s_rx_err_us = 0;
            } else if (s_silent_secs >= 120 && s_replug_used < 2 && cat_is_qdx()) {
                /* ⛔ NO VBUS REPLUG ON A QDX. Measured 2026-12-05 (Mark N8MH):
                 * the replug disconnected his QDX and it never enumerated
                 * again - 23 minutes with no device, CAT gone, TX refused -
                 * where before it CAT was answering. The replug is a QMX cure
                 * (Roy KI0ER's dead stream); on a QDX it turns a dead stream
                 * into a dead radio. Say so once and leave the link alone. */
                s_replug_used = 2;
                ESP_LOGW(TAG, "dead stream: still silent after a stream restart - QDX left connected (no USB replug on a QDX); power-cycle the QDX to recover");
            } else if (s_silent_secs >= 120 && s_replug_used < 2) {
                s_replug_used++;
                s_silent_secs = 0;   // give the replug its own 120 s to prove itself
                ESP_LOGW(TAG, "dead stream: still silent - USB replug (attempt %d/2)", s_replug_used);
                usb_replug(2000);
            }
        }
    }

    // A partial 6-byte frame ever reaching us is the I/Q-interleave hazard, so
    // it is reported the moment it is non-zero rather than only under DROPPED.
    // Cumulative, not per-second: one event is the whole story.
    if (s_misalign_events > 0) {
        ESP_LOGW(TAG, "RX %u pairs/s peak L=%d R=%d  FRAME-MISALIGN=%u ev / %u B (carried, not dropped)",
                 (unsigned)pairs_per_sec, (int)pL, (int)pR,
                 (unsigned)s_misalign_events, (unsigned)s_misalign_bytes);
    } else if (dropped > 0) {
        ESP_LOGW(TAG, "RX %u pairs/s peak L=%d R=%d DROPPED=%u (ring full)",
                 (unsigned)pairs_per_sec, (int)pL, (int)pR, (unsigned)dropped);
    } else {
        // INFO (#51 instrumentation, was DEBUG): the USB-side delivery rate is
        // the stage-2 loss probe - expect ~48000 pairs/s; a deficit here with
        // drop=0 means the UAC driver discarded transfers upstream.
        //
        // ⭐ Every 10 s when healthy, not every second (2026-09-13, operator:
        // "we need to be in control of what is happening here"): 60 identical
        // lines a minute buried everything else in the capture. An abnormal
        // second - a rate more than 2 % off 48 k, or a stream that starts or
        // stops - still logs at once, so the #51 loss probe keeps its resolution
        // exactly where it matters.
        //
        // ⚠ The band is TWO USB transfers wide, not 2 %. One transfer is 40
        // packets = 1920 pairs, and a 1 s window catches 24, 25 or 26 of them
        // depending on where its edges fall, so a perfect stream reads
        // 46080/48000/49920 (measured 46859..49507 on a healthy bench). A 2 %
        // band flagged that jitter as abnormal about once a second. Real loss
        // shows as the 10 s mean, which is printed on the quiet line.
        static int      s_quiet = 0;
        static uint32_t s_prev_pps = 0;
        static uint32_t s_sum_pps = 0;
        bool odd = (pairs_per_sec > 0 && (pairs_per_sec < 46000 || pairs_per_sec > 50000)) ||
                   ((pairs_per_sec == 0) != (s_prev_pps == 0));
        s_prev_pps = pairs_per_sec;
        s_sum_pps += pairs_per_sec;
        s_quiet++;
        if (odd || s_quiet >= 10) {
            ESP_LOGI(TAG, "RX %u pairs/s peak L=%d R=%d  (mean %u over %d s)",
                     (unsigned)pairs_per_sec, (int)pL, (int)pR,
                     (unsigned)(s_sum_pps / (uint32_t)s_quiet), s_quiet);
            s_quiet = 0;
            s_sum_pps = 0;
        }
    }
}

// Decode a packed 24-bit little-endian signed PCM sample (3 bytes) into int32_t.
static inline int32_t s24_to_s32(const uint8_t *p)
{
    uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
    if (u & 0x00800000U) u |= 0xFF000000U;
    return (int32_t)u;
}

// Returns true if this poll actually moved audio. The caller uses that to decide
// whether to yield: see audio_task().
// Bytes left over from the previous read when it did not end on a whole 6-byte
// stereo frame, carried into the next one.
//
// WHY THIS EXISTS. The stream is 3 bytes I + 3 bytes Q, and NOTHING in the path
// re-synchronises it. `pairs = bytes_read / 6` used to discard the remainder, so
// a single read that ended mid-frame shifted every following sample by 1-5
// bytes for the REST OF THE UAC SESSION: a 3-byte shift swaps I and Q outright,
// the others build both channels from mismatched bytes. Either way the image
// rejection collapses and mirror signals appear.
//
// That failure survives a QMX power cycle (the UAC device stays open - see the
// v0.15.5 note) and is cleared only by a Tab5 reboot, which is exactly what
// Roy KI0ER reported on 2026-08-14: restarting the radio changed nothing,
// restarting the Tab5 fixed it.
//
// Two ways a partial frame can reach us, neither guarded: `_ring_buffer_pop()`
// returns whatever it has when its timeout expires with no frame alignment, and
// the driver pushes `actual_num_bytes` per ISO packet, which its own comment
// says "may be less than requested" - this file's own header already records
// truncated UAC chunks as real on this radio.
//
// s_misalign_events is the measurement. It is a modulo on a hot path and one
// counter, nothing walked (cyan-flash rule), and it reports on the existing
// 1 Hz line rather than adding one. If it stays 0 in the field then partial
// frames are not happening and the mirror images have another cause.
static bool process_rx(void)
{
    // Raw packed PCM from the active USB audio alternate setting.
    static EXT_RAM_BSS_ATTR uint8_t raw[RX_BUF_BYTES];
    // 16-bit stereo is the largest decoded pair count for a fixed raw buffer.
    static EXT_RAM_BSS_ATTR int16_t decoded[(RX_BUF_BYTES / 4) * 2 + 2];

    const size_t frame_bytes = (s_channels == 2 && s_bit_res == 16) ? 4 :
                               (s_channels == 2 && s_bit_res == 24) ? 6 : 0;
    if (frame_bytes == 0) {
        ESP_LOGE(TAG, "unsupported UAC format: %u channel(s), %u-bit",
                 s_channels, s_bit_res);
        return false;
    }

    // Whether this call moved any audio at all. NOT simply "the last read
    // returned data": the drain loop always ends on an empty read, so a healthy
    // stream would otherwise look idle every single poll.
    bool got_data = false;

    // Phase 5.7: drain loop. First read waits up to 25 ms for data;
    // subsequent reads in the same call are non-blocking so we drain the
    // UAC driver buffer in one polling iteration of audio_task.
    bool first_read = true;
    while (1) {
        uint32_t bytes_read = 0;
        uint32_t to = first_read ? pdMS_TO_TICKS(25) : 0;
        first_read = false;
        // Put any partial frame from last time back at the front, so the frame
        // it belongs to is completed rather than lost.
        if (s_carry_len) memcpy(raw, s_carry, s_carry_len);

        esp_err_t err = uac_host_device_read(s_uac_dev, raw + s_carry_len,
                                             sizeof(raw) - s_carry_len,
                                             &bytes_read, to);
        if (err != ESP_OK || bytes_read == 0) {
#if !KX3_PORT_RECEIVE_ONLY
            audio_request_reset();
#endif
            // Every healthy KX3 batch ends with a nonblocking empty read.
            return got_data;
        }

        // Preserve a partial stereo frame across driver reads. The bridge is
        // 4 B/pair; the original QMX stream is 6 B/pair.
        size_t avail = s_carry_len + bytes_read;
        size_t pairs = avail / frame_bytes;
        size_t rem   = avail - pairs * frame_bytes;

        // Keep the partial frame for the next read instead of dropping it.
        // Dropping is what shifted the I/Q interleave permanently.
        if (rem) {
            s_misalign_events++;
            s_misalign_bytes += (uint32_t)rem;
            memcpy(s_carry, raw + pairs * frame_bytes, rem);
        }
        s_carry_len = rem;

        if (pairs == 0) {
#if !KX3_PORT_RECEIVE_ONLY
            audio_request_reset();
#endif
            return got_data;
        }
        got_data = true;

        bool reset_floor = atomic_exchange(&s_flat_reset_pending, false);
#if KX3_PORT_RECEIVE_ONLY
        int64_t now_us = esp_timer_get_time();
        if (s_rx_last_data_us && now_us - s_rx_last_data_us >= KX3_RX_FLOOR_GAP_US)
            reset_floor = true;
        s_rx_last_data_us = now_us;
#endif
        if (reset_floor) ui_flat_mode_reset();

        int16_t local_peak_L = s_peak_left;
        int16_t local_peak_R = s_peak_right;

        // Drain USB IN on time, retaining frame alignment and the capture
        // clock. Do not put our own transmit audio into the monitor.
        const bool ftx_tx = kx3_tx_quiet_active();
        if (ftx_tx) {
            memset(decoded, 0, pairs * 2 * sizeof(*decoded));
        }
        for (size_t i = 0; !ftx_tx && i < pairs; i++) {
            const uint8_t *p = raw + frame_bytes * i;
            int32_t Ls;
            int32_t Rs;
            if (s_bit_res == 16) {
                Ls = (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
                Rs = (int16_t)((uint16_t)p[2] | ((uint16_t)p[3] << 8));
            } else {
                Ls = s24_to_s32(p) >> 8;
                Rs = s24_to_s32(p + 3) >> 8;
            }
            if (Ls > 32767) Ls = 32767; else if (Ls < -32768) Ls = -32768;
            if (Rs > 32767) Rs = 32767; else if (Rs < -32768) Rs = -32768;

            int16_t Is = (int16_t)Ls;
            /* The measured bridge orientation is left + j*right with
             * RF = receive_center - raw_baseband. Conjugate it here so the
             * existing renderer's ascending left-to-right RF axis is correct. */
            int16_t Qs = (Rs == -32768) ? 32767 : (int16_t)-Rs;
            iq_balance_apply(&Is, &Qs);
            decoded[2*i]     = Is;
            decoded[2*i + 1] = Qs;

            int16_t aL = (Ls < 0) ? (int16_t)-Ls : (int16_t)Ls;
            int16_t aR = (Rs < 0) ? (int16_t)-Rs : (int16_t)Rs;
            if (aL > local_peak_L) local_peak_L = aL;
            if (aR > local_peak_R) local_peak_R = aR;
            if (atomic_load_explicit(&s_txmon_on, memory_order_relaxed)) {
                s_txmon_n++;
                if (Ls == 0 && Rs == 0) s_txmon_zero++;
                uint32_t a = (uint32_t)aL, b = (uint32_t)aR;
                if (b > a) a = b;
                if (a > s_txmon_peak) s_txmon_peak = a;
            }
        }

        s_peak_left = local_peak_L;
        s_peak_right = local_peak_R;
        s_samples_this_period += pairs;

        size_t bytes_to_push = pairs * sizeof(int16_t) * 2;
        BaseType_t sent = xRingbufferSend(s_ring, decoded, bytes_to_push, 0);
        if (sent == pdTRUE) s_pairs_written += pairs;
        if (sent != pdTRUE) {
            s_dropped_this_period += pairs;
            s_dropped_total += pairs;
        }

        // Feeds rx_audio.c's demodulator (any supported mode, not just CW - see
        // rx_audio.h). Bool-gated no-op when RX audio is off; measured clean
        // over an 8.7 h live FT8 session (zero ring drops/skips) before this
        // call was trusted again - the v0.18.5 band-aid's "this costs 2-3x FT8
        // decode" claim did not reproduce once isolated from the actual root
        // cause (a priority-6 consumer task preempting fft_task - see
        // rx_audio.c). See memory project_rx_audio_track.md for the A/B.
        if (!ftx_tx) dsp_rxaudio_forward(decoded, pairs);
        // Loop back for another non-blocking drain read.
    }
}

static esp_err_t open_and_start(uint8_t addr, uint8_t iface_num)
{
    const uac_host_device_config_t dev_cfg = {
        .addr = addr,
        .iface_num = iface_num,
        .buffer_size = INTERNAL_RX_BUF_BYTES,
        .buffer_threshold = INTERNAL_RX_BUF_BYTES / 4,
        .callback = uac_dev_event_cb,
        .callback_arg = NULL,
    };
    esp_err_t err = uac_host_device_open(&dev_cfg, &s_uac_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "device_open(addr=%u iface=%u) failed: 0x%x (%s)",
                 addr, iface_num, err, esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "Device opened (addr=%u iface=%u)", addr, iface_num);

    uac_host_dev_alt_param_t alt = {0};
    err = uac_host_get_device_alt_param(s_uac_dev, 1, &alt);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "get_device_alt_param failed: 0x%x", err);
        uac_host_device_close(s_uac_dev);
        s_uac_dev = NULL;
        return err;
    }
    ESP_LOGI(TAG, "Alt 1: channels=%u, %u-bit, first_rate=%lu Hz",
             alt.channels, alt.bit_resolution,
             (unsigned long)alt.sample_freq[0]);

    if (alt.channels != KX3_AUDIO_CHANNELS ||
        alt.bit_resolution != KX3_AUDIO_BITS ||
        alt.sample_freq[0] != KX3_AUDIO_SAMPLE_RATE) {
        ESP_LOGE(TAG, "bridge format mismatch: need %u Hz stereo %u-bit",
                 KX3_AUDIO_SAMPLE_RATE, KX3_AUDIO_BITS);
        uac_host_device_close(s_uac_dev);
        s_uac_dev = NULL;
        return ESP_ERR_NOT_SUPPORTED;
    }

    const uac_host_stream_config_t stream_cfg = {
        .channels = alt.channels,
        .bit_resolution = alt.bit_resolution,
        .sample_freq = alt.sample_freq[0],
        .flags = 0,
    };
    err = uac_host_device_start(s_uac_dev, &stream_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "device_start failed: 0x%x (%s)", err, esp_err_to_name(err));
        uac_host_device_close(s_uac_dev);
        s_uac_dev = NULL;
        return err;
    }

    s_channels    = alt.channels;
    s_bit_res     = alt.bit_resolution;
    s_sample_freq = alt.sample_freq[0];
#if KX3_PORT_RECEIVE_ONLY
    __atomic_store_n(&s_spur_compatible,
                     s_sample_freq == KX3_SPUR_RATE && s_channels == 2 && s_bit_res == 16,
                     __ATOMIC_RELAXED);
#endif
    s_period_start_us = esp_timer_get_time();
    s_samples_this_period = 0;
    s_rate_measure_pairs = 0;
    s_rate_measure_us = 0;
    s_rx_source_rate_hz = 0;
    s_peak_left = 0;
    s_peak_right = 0;
    s_dropped_this_period = 0;
#if KX3_PORT_RECEIVE_ONLY
    s_rx_last_data_us = 0;
#endif
    audio_request_reset();

    ESP_LOGI(TAG, "UAC stream started: %lu Hz, %u ch, %u-bit",
             (unsigned long)s_sample_freq, s_channels, s_bit_res);
    return ESP_OK;
}

static esp_err_t open_tx_and_start(uint8_t addr, uint8_t iface_num)
{
    const uac_host_device_config_t dev_cfg = {
        .addr = addr,
        .iface_num = iface_num,
        .buffer_size = 48 * 1024,
        .buffer_threshold = 12 * 1024,
        .callback = uac_dev_event_cb,
        .callback_arg = &s_uac_tx_dev,
    };
    uac_host_device_handle_t dev = NULL;
    esp_err_t err = uac_host_device_open(&dev_cfg, &dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TX device_open(addr=%u iface=%u) failed: 0x%x (%s)",
                 addr, iface_num, err, esp_err_to_name(err));
        s_uac_tx_dev = NULL;
        return err;
    }

    uac_host_dev_alt_param_t alt = {0};
    err = uac_host_get_device_alt_param(dev, 1, &alt);
    if (err != ESP_OK || alt.channels != KX3_AUDIO_CHANNELS ||
        alt.bit_resolution != KX3_AUDIO_BITS ||
        alt.sample_freq[0] != KX3_AUDIO_SAMPLE_RATE) {
        ESP_LOGE(TAG, "bridge playback format mismatch: err=0x%x got %lu Hz %u ch %u-bit",
                 err, (unsigned long)alt.sample_freq[0], alt.channels,
                 alt.bit_resolution);
        uac_host_device_close(dev);
        return err == ESP_OK ? ESP_ERR_NOT_SUPPORTED : err;
    }

    const uac_host_stream_config_t stream_cfg = {
        .channels = alt.channels,
        .bit_resolution = alt.bit_resolution,
        .sample_freq = alt.sample_freq[0],
        .flags = 0,
    };
    err = uac_host_device_start(dev, &stream_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "bridge playback start failed: 0x%x (%s)",
                 err, esp_err_to_name(err));
        uac_host_device_close(dev);
        return err;
    }
    // The bridge boots at its conservative -37 dB OUT1 level. Reapply the
    // session's selected calibration level on every playback reconnect.
    esp_err_t mute_err = uac_host_device_set_mute(dev, false);
    if (mute_err != ESP_OK && mute_err != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "bridge playback USB unmute returned 0x%x", mute_err);
    }
    atomic_store(&s_uac_tx_dev, dev);
    esp_err_t level_err = audio_tx_set_output_db(s_tx_output_db);
    if (level_err != ESP_OK) {
        ESP_LOGW(TAG, "bridge playback level restore returned 0x%x", level_err);
    }
    ESP_LOGI(TAG, "KX3 playback stream ready: 48000 Hz stereo 16-bit, OUT1 %d dB (PCM only; normal CAT TX still locked)",
             s_tx_output_db);
    return ESP_OK;
}

/* Restart the RX stream in place: the driver's suspend halts, flushes and
 * clears the IN endpoint; resume sets the alt setting again and resubmits
 * every transfer. The handle and the device stay open, so CAT and the QDX
 * playback interface are untouched. audio_task only. */
static void rx_stream_restart(const char *why)
{
    esp_err_t es = uac_host_device_suspend(s_uac_dev);
    audio_reset_frame_alignment();          // the driver ring was flushed
    esp_err_t er = uac_host_device_resume(s_uac_dev);
    s_flat_reset_pending = true;
    ESP_LOGW(TAG, "RX stream restarted (%s): suspend %s, resume %s", why,
             esp_err_to_name(es), esp_err_to_name(er));
}

static void audio_task(void *arg)
{
    // Phase 5.7: polling loop mirroring qrp_companion (Zhenxing Han, N6HAN) mic_task pattern.
    // audio_task pulls UAC bytes in a tight loop with a 200 ms read timeout while the device
    // is up, and yields once per iteration for the watchdog. RX_DONE / TRANSFER_ERROR events
    // are no longer consumed; only connect / disconnect events are handled out-of-band.
    while (1) {
        // Connect / disconnect events still arrive on the queue (non-blocking peek).
        audio_evt_t e;
        if (xQueueReceive(s_evt_queue, &e, 0) == pdTRUE) {
            switch (e.kind) {
            case AE_RX_CONNECTED:
                if (s_uac_dev == NULL) {
                    // A new UAC session starts on a frame boundary; anything
                    // held from the old one belongs to a stream that is gone.
                    audio_reset_frame_alignment();
                    open_and_start(e.addr, e.iface_num);
                } else {
                    ESP_LOGW(TAG, "Already streaming; ignoring extra RX_CONNECTED");
                }
                break;
            case AE_TRANSFER_ERROR:
                if (!s_uac_dev || e.handle != s_uac_dev) break;
                ESP_LOGW(TAG, "RX transfer failed - the stream stops until it is restarted");
                if (atomic_load(&s_txmon_on)) s_txmon_rx_failed = true;
                s_rx_restart_pending = true;
                s_rx_restart_why = "transfer error";
                s_rx_err_us = esp_timer_get_time();
                break;
#if KX3_PORT_RECEIVE_ONLY
            case AE_TX_CONNECTED:
                if (s_uac_tx_dev == NULL) {
                    open_tx_and_start(e.addr, e.iface_num);
                } else {
                    ESP_LOGW(TAG, "Already streaming playback; ignoring extra TX_CONNECTED");
                }
                break;
            case AE_RX_DISCONNECTED:
                ESP_LOGW(TAG, "UAC capture disconnected, cleaning up");
#else
            case AE_TX_CONNECTED:
                s_qdx_tx_addr  = e.addr;
                s_qdx_tx_iface = e.iface_num;
                s_qdx_tx_probe_pending = true;
                break;
            case AE_RX_DISCONNECTED:
                ESP_LOGW(TAG, "UAC disconnected, cleaning up");
                /* QDX TX: forget the playback interface and close its handle.
                 * A re-plugged QDX announces it again and is probed afresh. */
                s_qdx_tx_probe_pending = false;
                qdx_usb_tx_invalidate();
#endif
                audio_reset_frame_alignment();
                if (s_uac_dev) {
                    uac_host_device_stop(s_uac_dev);
                    uac_host_device_close(s_uac_dev);
                    s_uac_dev = NULL;
                }
                break;
            case AE_TX_DISCONNECTED:
                ESP_LOGW(TAG, "UAC playback disconnected, cleaning up");
                if (e.handle == s_uac_tx_dev) {
                    uac_host_device_handle_t detached = tx_detach();
                    if (detached) {
                        uac_host_device_stop(detached);
                        uac_host_device_close(detached);
                    }
                }
                break;
            default:
                break;
            }
        }
        /* QDX TX: probe the remembered playback interface once CAT has
         * positively identified a QDX. A QMX or an unknown radio never
         * reaches it. Only with the RX stream up: the probe and the claim
         * follow a live session, never a stale announcement. */
        if (s_qdx_tx_probe_pending && s_uac_dev && cat_is_qdx()) {
            s_qdx_tx_probe_pending = false;
            qdx_probe_playback(s_qdx_tx_addr, s_qdx_tx_iface);
        }
        if (s_rx_restart_pending && s_uac_dev) {
            const int64_t now = esp_timer_get_time();
            /* Decide only after the window: transfers that completed before
             * the halt can still be drained just after the error. */
            const bool waited = !s_rx_err_us || now - s_rx_err_us >= RX_RESTART_QUIET_US;
            if (waited && s_rx_err_us && now - s_rx_last_data_us < RX_RESTART_QUIET_US / 2) {
                /* Data still arriving a second later: the pipe did not halt. */
                ESP_LOGI(TAG, "RX transfer error: stream still delivering - no restart");
                s_rx_restart_pending = false;
            } else if (waited && !cat_poll_held_by_other(CAT_HOLD_TIME_SYNC)) {   // i.e. no TX burst
                s_rx_restart_pending = false;
                rx_stream_restart(s_rx_restart_why);
            }
        }
        if (s_uac_dev) {
            // No vTaskDelay when audio is flowing - 10 ms at the default tick
            // rate starved the read (and #51 is a standing reminder of what
            // starving this path costs).
            //
            // But a poll that moved NOTHING must yield, or a dead device pegs
            // this core. Hardware-observed 2026-08-05: a QMX power-cycle did not
            // deliver AE_DISCONNECTED (a documented quirk of this hardware - the
            // UAC handle just goes quiet), so s_uac_dev still pointed at the dead
            // device. On a merely SILENT device the read honours its 25 ms
            // timeout, so this loop self-limits to ~40 Hz and all is well; on an
            // INVALID-STATE device it fails INSTANTLY, and this loop span flat
            // out at priority 6. Result: core 0 at 0% idle, LVGL starved, the UI
            // frozen and no recovery possible - the USB host logged
            // "usbh_devs_open error: ESP_ERR_INVALID_STATE" every 50 ms
            // indefinitely while nothing could act on it.
            //
            // Costs nothing when streaming (got_data == true), and turns the
            // dead-device case from a locked-up radio into an idle one.
            if (process_rx()) s_rx_last_data_us = esp_timer_get_time();
            else vTaskDelay(pdMS_TO_TICKS(5));
        } else {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        log_stats();
    }
}
// Orderly UAC shutdown - see util/usb_shutdown.h.
//
// This is the half that matters most for the QMX. uac_host_device_stop() sets
// the streaming interface back to alternate setting 0, which is the device's
// signal to stop producing isochronous audio; uac_host_device_close() then
// releases it. A host that simply disappears does neither, leaving the radio's
// USB stack mid-stream on an endpoint nobody is servicing any more - which is
// the state the QMX appears not to recover from.
//
// Runs on the caller's task, not audio_task: by the time this is called the
// system is going down, and waiting for a task that polls USB (which is exactly
// what we are dismantling) would be circular. s_uac_dev is cleared FIRST so
// process_rx() cannot touch the handle we are closing.
void audio_usb_shutdown(void)
{
    /* QDX TX: close the playback handle too (a no-op without one). It waits
     * up to 2 s for a burst that holds it, whose writes are failing by now. */
    s_qdx_tx_probe_pending = false;
    qdx_usb_tx_invalidate();
    uac_host_device_handle_t dev = s_uac_dev;
    uac_host_device_handle_t tx_dev = tx_detach();
    if (!dev && !tx_dev) {
        ESP_LOGI(TAG, "shutdown: no UAC device open");
        return;
    }
    s_uac_dev = NULL;              // audio_task's next poll sees no device
    vTaskDelay(pdMS_TO_TICKS(30)); // let an in-flight read return

    if (dev) {
        esp_err_t e1 = uac_host_device_stop(dev);
        esp_err_t e2 = uac_host_device_close(dev);
        ESP_LOGI(TAG, "shutdown: UAC capture stopped (%s) and closed (%s)",
                 esp_err_to_name(e1), esp_err_to_name(e2));
    }
    if (tx_dev) {
        esp_err_t e1 = uac_host_device_stop(tx_dev);
        esp_err_t e2 = uac_host_device_close(tx_dev);
        ESP_LOGI(TAG, "shutdown: UAC playback stopped (%s) and closed (%s)",
                 esp_err_to_name(e1), esp_err_to_name(e2));
    }
}
