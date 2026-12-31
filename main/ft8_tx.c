// v0.12.0: Manual FT8 TX core (Reply + Call CQ). See ft8_tx.h for the
// design overview and docs/qmx-reference/SOURCES.md for the underlying
// QMX CAT sequence (TA; "Transmit Audio" - radio does its own DDS
// synthesis + envelope shaping; we just feed it tone frequencies).

#include "ft8_tx.h"
#include "ft8_slot_gate.h"
#include "ft8_hop.h"   // ft8_hop_dial_now - the dial the guard checks after a hop
#include "ft8_hash.h"
#include "ft8_msg_guard.h"
#include "ft8_status.h"
#include "ft8_test.h"   // ft8_op_mode_get() - FT8/FT4 sub-mode
#include "kx3_port.h"
#include "util/kx3_tx_quiet.h"
#if KX3_PORT_FT8_TX_ENABLED
#include "audio/kx3_ftx_protocol.h"
#include "rtty_tx.h"
#endif
#include "audio/audio.h"
#include "tx_band_guard.h"   // T48: refuse to key outside the region's allocation
#include "ui/ui.h"      // ui_toast_ms - a TX refusal has to reach the screen

#include <limits.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <time.h>
#include <sys/time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "ft8/message.h"
#include "ft8/encode.h"
#include "ft8/js8.h"
#include "ft8/js8_text.h"

#include "cat/cat.h"
#include "audio/qdx_usb_tx.h"   // QDX TX: tones over USB audio
#include "util/psram_task.h"    // QDX Tune task
#include "storage/settings.h"

static const char *TAG = "ft8_tx";

// Compile-time safety switch for bring-up (plan v0.12.0 §10 "verification
// plan", step 1). While 0, ft8_tx_run() runs the *entire* sequence -
// pre-flight, poll pause/resume, scheduling, the 79-symbol timing loop,
// abort handling, state transitions - but logs each TX;/TA<freq>;/TA0;/RX;
// via ESP_LOGI with precise timestamps instead of writing to the radio.
// This validates everything (slot-parity scheduling, message -> tones ->
// frequency math, the 160 ms cadence, abort paths, the full UI flow) without
// ever keying up the transmitter. Flip to 1 only once several real slot
// cycles look correct in the dry-run logs.
#ifndef FT8_TX_SEND_LIVE
#define FT8_TX_SEND_LIVE 1
#endif

#define FT8_TONE_SPACING_HZ      6.25f      // FT8 tone spacing (8-FSK, 0..7)
#define FT8_SYMBOL_PERIOD_US     160000     // 160 ms/symbol, in microseconds
// FT4 4-FSK (tones 0..3), 48 ms/symbol -> spacing = 1/symbol_period.
// FT4_SYMBOL_PERIOD (0.048f) comes from ft8/constants.h, kept as the single
// source of truth rather than duplicating the raw number here.
#define FT4_SYMBOL_PERIOD_US     ((int)(FT4_SYMBOL_PERIOD * 1000000.0f))   // 48000
#define FT4_TONE_SPACING_HZ      (1.0f / FT4_SYMBOL_PERIOD)                // ~20.833 Hz
#define FT8_TX_KEYUP_TONE_HZ     0.0f       // "any value < 10 Hz" keys up (CAT manual)
#define FT8_TX_ENVELOPE_SETTLE_MS  5        // wait after TA0; before RX; (CAT manual sequence)
// How many times to re-send the commands that STOP transmission before giving
// up. 8 x 20 ms = ~160 ms, which is nothing against a 12.6 s burst and is far
// more than a transient CDC hiccup needs. See tx_cmd_critical().
#define FT8_TX_STOP_RETRIES        8
#define FT8_TX_MODE_POLL_MS      100
#define FT8_TX_MODE_POLL_TRIES   10         // ~1s worst case; MD; refreshes ~every 150ms

// Placeholder PWR/SWR shown for any SIMULATED burst (i.e. settings' sim mode;
// there is NO separate "FT4 forced sim" - an earlier version of this comment
// claimed one and no such interlock exists in this file) - there is no real
// transmitter output to query when sim
// is on, but the UI's live PWR/SWR line should still appear (same code path,
// same layout) rather than silently differ from a real FT8 burst. Fixed,
// plausible QRP values; tagged in the log as a placeholder, never claimed to
// be a measurement.
#define FT8_TX_SIM_POWER_W       5.0f
#define FT8_TX_SIM_SWR           1.2f

// Protocol of the currently-selected FT8/FT4 sub-mode, for build-time use
// (the request itself then carries this in req->protocol - see ft8_tx.h).
// ⚠ This was a two-way ternary and therefore built JS8 requests as FT8 ones -
// the same class J3 swept out of 14 other places. One mapping now, in
// ft8_test.c.
static inline ftx_protocol_t cur_proto(void)
{
    return ft8_op_mode_protocol();
}

// Encode to the tone alphabet matching `proto` - ft8_lib exposes separate
// encoders (8-FSK FT8_NN=79 symbols vs 4-FSK FT4_NN=105) rather than one
// protocol-switched function.
static inline void encode_tones(const uint8_t *payload, uint8_t *tones, ftx_protocol_t proto)
{
    if (proto == FTX_PROTOCOL_FT4) ft4_encode(payload, tones);
    else                           ft8_encode(payload, tones);
}

/* Fill req->tones for a message whose rendered line is `text`.
 *
 * ⭐ FT8 AND JS8 ENCODE FROM DIFFERENT THINGS, and this is the one place that
 * says so. FT8/FT4 encode from the three fields through the 77-bit packer;
 * JS8's frames are a different shape entirely, so it encodes from the LINE,
 * via js8_text.c. Keeping FT8 on its own path rather than re-parsing its text
 * leaves the 77-bit encoder and its hash handling exactly as they were.
 *
 * ⛔ A JS8 refusal is NOT a failure to be smoothed over. The FT8 ladder opens
 * a pounce with "<them> <me> <grid>" and JS8 has no Directed grid step, so that
 * line has no frame - see js8_text.c. The caller must send a report instead;
 * inventing something for it would key the radio with a message no JS8Call
 * station answers. The error text says which line was refused so the operator
 * sees it rather than a silent non-arm. */
static bool encode_request_tones(ft8_tx_request_t *req, const char *text,
                                 const char *call_to, const char *my_call,
                                 const char *third,
                                 char *out_err, size_t out_err_len)
{
    if (ftx_protocol_is_js8(req->protocol)) {
        uint8_t frame[JS8_FRAME_BYTES];
        uint8_t itype = 0;
        if (!js8_text_to_frame(text, frame, &itype)) {
            if (out_err) snprintf(out_err, out_err_len,
                                  "'%s' has no JS8 form", text);
            ESP_LOGW(TAG, "JS8 encode refused: '%s'", text);
            return false;
        }
        js8_encode(frame, itype, req->protocol, req->tones);
        return true;
    }

    ftx_message_t msg;
    // hash_if: lets pack28 encode a NONSTANDARD target call (PJ4/K1ABC etc.)
    // as its 22-bit hash instead of failing outright - the partner's decoder
    // resolves their own hash trivially. NULL was why replying to special
    // calls never even armed ("Can't encode message").
    ftx_message_rc_t rc = ftx_message_encode_std(&msg, ft8_hash_if(), call_to, my_call, third);
    if (rc != FTX_MESSAGE_RC_OK) {
        if (out_err) snprintf(out_err, out_err_len,
                              "Can't encode message (rc=%d)", (int)rc);
        return false;
    }
    encode_tones(msg.payload, req->tones, req->protocol);
    return true;
}

// CQ audio-frequency auto-selection scan parameters.
// The usable FT8 passband on the QMX is roughly 200–2800 Hz (signals right
// at the edge often have degraded decode rates on narrow receivers, and the
// QMX audio path attenuates below ~200 Hz).  Each FT8 signal occupies
// 7 × 6.25 = 43.75 Hz; we snap to 50-Hz increments, giving 52 slots that
// fit exactly in a uint64_t bitmask.
// Single source of truth lives in ft8_tx.h so the manual tone entry in
// ft8_tone_modal.c clamps to exactly the range this scan searches.
#define FT8_AUDIO_SCAN_MIN_HZ    FT8_TX_TONE_MIN_HZ
#define FT8_AUDIO_SCAN_MAX_HZ    FT8_TX_TONE_MAX_HZ
#define FT8_AUDIO_SLOT_HZ        FT8_TX_TONE_STEP_HZ
// (2800 - 200) / 50 = 52 — must be ≤ 63 for the uint64_t bitmask.

// ---------------------------------------------------------------------------
// State. Guarded by s_lock; ft8_tx_run() itself runs lock-free because it is
// only ever invoked from ft8_task's slot-loop thread, serialized by the loop
// itself (ft8_tx_should_run_this_slot() already transitioned us to ACTIVE
// under the lock before returning true).
// ---------------------------------------------------------------------------

static SemaphoreHandle_t s_lock = NULL;
static ft8_tx_state_t    s_state = FT8_TX_IDLE;
static ft8_tx_request_t  s_armed;                 // valid when s_state != IDLE
static volatile bool     s_abort_requested = false;
// Milliseconds into the burst at which the last run was aborted, or -1 if that
// run was not aborted. Reset at the top of every ft8_tx_run(), so it always
// describes the MOST RECENT burst and nothing older.
static volatile int      s_last_abort_ms   = -1;
#if KX3_PORT_FT8_TX_ENABLED
static int64_t s_pcm_slot_start_ms;
static uint32_t s_pcm_dial_hz;
#endif
static volatile bool     s_last_complete   = false;   // see ft8_tx_last_complete()

// Last PC;/SW; reading taken at the tail of a TX burst (see ft8_tx_run).
static float    s_last_power_w = -1.0f;
static float    s_last_swr     = -1.0f;
static uint32_t s_last_pwr_swr_gen = 0;   // cat_link_gen() at capture: another radio's reading is not shown
static int64_t  s_last_pwr_swr_us = -1;  // esp_timer_get_time() at capture, -1 if never

// SWR protection latch. Set when a burst is cut short for high SWR; blocks
// every subsequent arm until the operator clears it. Deliberately STICKY: the
// fault that trips this (disconnected antenna, wrong band, bad feedline) does
// not heal on its own, and an automatic re-arm would just key into the same
// mismatch every 15 s. The operator has to look at the radio and say so.
static volatile bool  s_swr_tripped   = false;
static volatile float s_swr_trip_value = 0.0f;

float ft8_tx_get_last_power_swr(float *power_w, float *swr)
{
    if (power_w) *power_w = s_last_power_w;
    if (swr) *swr = s_last_swr;
    if (s_last_pwr_swr_us < 0 || s_last_pwr_swr_gen != cat_link_gen()) return -1.0f;
    return (float)(esp_timer_get_time() - s_last_pwr_swr_us) / 1e6f;
}

/* ⭐ THE LATCH IS THE STATION'S, NOT FT8'S, and it is deliberately NOT
 * duplicated for WSPR. "The antenna is bad enough to stop transmitting" is a
 * fact about the aerial on the roof, not about which mode noticed it: a trip
 * raised by a WSPR burst must refuse the next FT8 burst too, and the reverse.
 * A second parallel latch would be the copy-that-drifts shape this project
 * keeps paying for. It lives here because the UI and the web page already read
 * it from here; wspr_tx.c raises it through this function. */
void ft8_tx_trip_swr(float swr)
{
    if (s_swr_tripped) return;        /* first trip wins - keep its value */
    s_swr_trip_value = swr;
    s_swr_tripped    = true;
}

bool ft8_tx_swr_tripped(float *swr_out)
{
    if (swr_out) *swr_out = s_swr_trip_value;
    return s_swr_tripped;
}

void ft8_tx_clear_swr_trip(void)
{
    if (!s_swr_tripped) return;
    ESP_LOGW(TAG, "SWR protection latch cleared by operator (was %.2f:1)",
             (double)s_swr_trip_value);
    s_swr_tripped    = false;
    s_swr_trip_value = 0.0f;
}

// DT-follow-partner offset (see ft8_tx_run). ft8_qso sets this to the partner's
// timing offset (ms) when working a significantly off-time station, so our burst
// lands on THEIR beat; 0 = normal (transmit on the UTC/GPS boundary). Clamped to
// keep the burst inside the slot.
#define FT8_FOLLOW_MAX_MS 2000
static volatile int s_follow_offset_us = 0;
void ft8_tx_set_follow_offset_ms(int ms)
{
    if (ms >  FT8_FOLLOW_MAX_MS) ms =  FT8_FOLLOW_MAX_MS;
    if (ms < -FT8_FOLLOW_MAX_MS) ms = -FT8_FOLLOW_MAX_MS;
    s_follow_offset_us = ms * 1000;
}
int ft8_tx_get_follow_offset_ms(void) { return s_follow_offset_us / 1000; }

// TX tone preference / hold (semantics in ft8_tx.h; accessors further down).
// Plain aligned int/bool, no mutex: single-word reads and writes are atomic
// here, the only writer is the LVGL thread (the tone picker), and readers only
// ever need "the latest value, whatever it is". Loaded from NVS in
// ft8_tx_init() and written back by the setters.
static volatile int  s_tone_pref_hz = FT8_TX_CQ_DEFAULT_FREQ_HZ;
static volatile bool s_tone_hold    = false;

void ft8_tx_init(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    memset(&s_armed, 0, sizeof(s_armed));
    s_state = FT8_TX_IDLE;

    // Restore the persisted TX tone preference / hold. Done here rather than
    // lazily in the getters so there's exactly one load, on a known task, before
    // anything can read them.
    {
        SETTINGS_ON_HEAP(st);
        settings_load_all(st);
        if (st->tx_tone_hz >= FT8_TX_TONE_MIN_HZ && st->tx_tone_hz <= FT8_TX_TONE_MAX_HZ)
            s_tone_pref_hz = st->tx_tone_hz;
        s_tone_hold = st->tx_tone_hold;
    }

    ESP_LOGI(TAG, "FT8 TX core ready (mutex=%p, SEND_LIVE=%d, tone %d Hz hold %s)",
             s_lock, FT8_TX_SEND_LIVE, s_tone_pref_hz, s_tone_hold ? "ON" : "off");
}

static inline void lock(void)   { if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY); }
static inline void unlock(void) { if (s_lock) xSemaphoreGive(s_lock); }

#if KX3_PORT_FT8_TX_ENABLED && defined(ESP_PLATFORM)
bool kx3_tx_defer_background(void)
{
    // RTTY keeps its own RX gap handling and accepts text throughout
    // an over, but shares the deferral of optional background work.
    if (kx3_tx_quiet_active() || rtty_tx_keyed()) return true;
    // A background worker must never wait for the QSO task while holding
    // another resource. No locks survive this snapshot.
    if (!s_lock || xSemaphoreTake(s_lock, 0) != pdTRUE) return false;
    ft8_tx_state_t state = s_state;
    // ft8_tx_arm accepts only the six mapped FT8/FT4/JS8 protocols.
    const ftx_protocol_t protocol = s_armed.protocol;
    const bool simulated = s_armed.armed_in_sim;
    bool parity = s_armed.use_parity, even = s_armed.want_even_slot;
    unlock();
    if (simulated || state == FT8_TX_IDLE) return false;
    if (state == FT8_TX_ACTIVE) return true;

    struct timeval tv;
    gettimeofday(&tv, NULL);
    int64_t now = (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
    int period = ftx_protocol_slot_ms(protocol);
    int offset = (int)(now % period);
    // Allow the previous slot's primary decoder to finish and arm a late
    // reply. Its optional weak-signal pass can otherwise run into the burst.
    bool this_even = (now / period) % 2 == 0;
    return (offset >= period - 1500 && (!parity || even != this_even)) ||
           (offset <= ft8_gate_reply_window_ms(protocol) && (!parity || even == this_even));
}
#endif

// ---------------------------------------------------------------------------
// Slot parity. FT8 slots start every 15 UTC seconds; by FT8 convention the
// two halves of each minute alternate "first" (even, :00/:30) and "second"
// (odd, :15/:45) sequences. wait_for_slot_boundary_ms() in ft8_test.c returns
// the exact UTC millisecond the slot started; ft8_screen_record_decode()
// stores that truncated to whole seconds as ft8_call_t.last_utc.
//
// FT4 classification of an already-truncated-to-seconds value (e.g. a heard
// station's last_utc) is NOT simply "/15 on a different number" - it needs a
// closed-form derivation, not a re-use of the FT8 formula:
//   FT4 slots are 7.5 s apart; real boundary k (k=0,1,2,...) sits at
//   k*7500 ms, truncated to whole seconds = floor(k*7.5). Since 7.5*2 = 15
//   exactly, every PAIR of FT4 slots advances the truncated value by exactly
//   15 - so floor(k*7.5) mod 15 is deterministically 0 when k is even, and 7
//   when k is odd (floor(7.5) = 7), regardless of which pair you're in. So
//   "is this last_utc an EVEN-k slot" reduces to a single mod-15 test, with
//   no information lost despite the truncation. (Contrast with computing a
//   future boundary in seconds, e.g. ft8_qso.c's next_slot_sec() - that's a
//   different problem and needs millisecond-precision math instead, since
//   you're choosing where the boundary lands, not classifying one you
//   already have.)
static inline bool slot_is_even(int64_t slot_start_unix_sec, ftx_protocol_t proto)
{
    if (proto == FTX_PROTOCOL_FT4) return (slot_start_unix_sec % 15) == 0;
    return ((slot_start_unix_sec / 15) % 2) == 0;
}

// Seconds until the next slot boundary matching the given parity preference,
// for the UI's ARMED countdown. If `match_parity` is true, keeps searching
// forward until the parity equals `want_even` (used for a parity-restricted
// CQ or a REPLY; a plain CQ requests fire on the very next boundary so pass
// match_parity=false).
//
// Works in milliseconds internally, using `proto`'s own slot period (15000 ms
// FT8 / 7500 ms FT4), then rounds UP to whole seconds only for the display
// value - same fix as ft8_tx_should_run_this_slot()'s parity bug: computing
// this in whole seconds and dividing by a hardcoded 15 silently breaks FT4
// (its 7.5 s grid doesn't divide evenly into seconds), which is exactly what
// made an armed FT4 CQ's on-screen countdown still read like an FT8 cadence
// even after the actual TX-firing parity was fixed.
int ft8_tx_seconds_until_slot(bool match_parity, bool want_even, ftx_protocol_t proto)
{
    int period_ms = ftx_protocol_slot_ms(proto);
    struct timeval tv;
    gettimeofday(&tv, NULL);
    int64_t now_ms  = (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
    int64_t next_ms = (now_ms / period_ms) * period_ms + period_ms;
    if (match_parity) {
        while ((((next_ms / period_ms) % 2) == 0) != want_even) next_ms += period_ms;
    }
    int64_t delta_ms = next_ms - now_ms;
    if (delta_ms < 0) delta_ms = 0;
    return (int)((delta_ms + 999) / 1000);   // round up to whole seconds for display
}

// ---------------------------------------------------------------------------
// CQ slot auto-selection
// ---------------------------------------------------------------------------

// Scan the current heard-station table and return the audio frequency (Hz)
// of the nearest unoccupied 50-Hz slot to FT8_TX_CQ_DEFAULT_FREQ_HZ (1500 Hz).
// Each heard station's slot is marked occupied together with one guard slot on
// each side, giving 150 Hz of clearance around active signals.
//
// If nothing has been decoded yet (empty table), all bins appear free and
// 1500 Hz is returned immediately.  If every bin is occupied (extremely packed
// band), falls back to FT8_TX_CQ_DEFAULT_FREQ_HZ.
//
// Heap-allocated internally to avoid ~11 KB of stack pressure in the LVGL
// event-handler context where this is called (cq_btn_cb). PSRAM, not plain
// malloc: this fires every RX slot during CQ-tone-clash checking, and a
// transient ~11 KB internal-RAM bite that often was a real contributor to
// the WiFi co-processor link dying under load (see CLAUDE.md "config import
// /export buffers" fix - same bug class).
// Shared by the clear-slot scan and by the UI's occupancy strip: one place
// that decides what "occupied" means, so the picker can never show the
// operator a slot the automatic scan would disagree about. *n_stations_out is
// how many decoded stations went into the mask (0 = nothing heard yet, so
// everything looks free - worth saying out loud in the UI rather than
// implying the band is empty). Returns 0 on OOM, which reads as "all clear";
// callers that care should treat n_stations 0 as "unknown", not "empty".
// One snapshot pass, BOTH windows (Roy KI0ER, 2026-08-07: "the operator can now
// see which offset to choose BEFORE arming, because only the operator knows
// which time window they are going to pounce on"). Two stations only collide if
// they transmit in the SAME slot, so the honest picture is one mask per parity -
// the old single strip could only show our own window once something was armed,
// which left the operator reactive with ~15 s to re-pick.
//
// A station whose slot cannot be determined (no last_utc) lands in BOTH masks:
// claiming a window is free on missing evidence is how you transmit over someone.
static void build_tone_occupancy_split(uint64_t *even_out, uint64_t *odd_out,
                                       int *n_slots_out, int *n_stations_out)
{
    const int n_slots = (FT8_AUDIO_SCAN_MAX_HZ - FT8_AUDIO_SCAN_MIN_HZ)
                        / FT8_AUDIO_SLOT_HZ;
    if (n_slots_out)    *n_slots_out    = n_slots;
    if (n_stations_out) *n_stations_out = 0;
    if (even_out) *even_out = 0;
    if (odd_out)  *odd_out  = 0;

    ft8_call_t *calls = heap_caps_malloc(FT8_CALL_TABLE_SIZE * sizeof(ft8_call_t),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!calls) return;

    int n = 0;
    ft8_screen_get_all(calls, FT8_CALL_TABLE_SIZE, &n);
    const int period_ms = ft8_op_mode_slot_ms();

    uint64_t ev = 0, od = 0;
    for (int i = 0; i < n; i++) {
        int bin = ((int)calls[i].last_freq - FT8_AUDIO_SCAN_MIN_HZ)
                  / FT8_AUDIO_SLOT_HZ;
        // Guard bands: the signal's own slot plus one each side - 150 Hz of
        // clearance around active signals, same as always.
        uint64_t bits = 0;
        for (int g = bin - 1; g <= bin + 1; g++)
            if (g >= 0 && g < n_slots) bits |= (1ULL << g);

        if (calls[i].last_utc > 0) {
            // Nearest-slot rounding, same as the decode list's E/O column: the
            // stored last_utc is a whole second, and a bare /period truncation
            // flips the parity of anything logged a hair before its slot.
            int64_t sidx = ((int64_t)calls[i].last_utc * 1000 + period_ms / 2) / period_ms;
            if ((sidx % 2) == 0) ev |= bits; else od |= bits;
        } else {
            ev |= bits; od |= bits;
        }
    }
    free(calls);
    if (even_out) *even_out = ev;
    if (odd_out)  *odd_out  = od;
    if (n_stations_out) *n_stations_out = n;
}

void ft8_tx_get_tone_occupancy_split(uint64_t *even_out, uint64_t *odd_out,
                                     int *n_slots_out, int *n_stations_out)
{
    build_tone_occupancy_split(even_out, odd_out, n_slots_out, n_stations_out);
}

// The our-parity view the automatic pickers use: our window's mask when the
// parity is knowable (something armed/running, or a TXCQ EVEN/ODD choice), the
// union of both otherwise - unchanged semantics, now derived from the split.
static uint64_t build_tone_occupancy(int *n_slots_out, int *n_stations_out)
{
    uint64_t ev = 0, od = 0;
    build_tone_occupancy_split(&ev, &od, n_slots_out, n_stations_out);
    bool our_even = false;
    if (ft8_tx_get_parity_lock(&our_even)) return our_even ? ev : od;
    return ev | od;
}

uint64_t ft8_tx_get_tone_occupancy(int *n_slots_out, int *n_stations_out)
{
    return build_tone_occupancy(n_slots_out, n_stations_out);
}

int ft8_find_clear_tone_hz_near(int center_hz)
{
    int n_slots = 0, n = 0;
    uint64_t occupied = build_tone_occupancy(&n_slots, &n);

    // Walk outward from the centre bin for the nearest clear slot. Prefer the
    // lower bin when both equidistant (-r first).
    int centre = (center_hz - FT8_AUDIO_SCAN_MIN_HZ) / FT8_AUDIO_SLOT_HZ;
    if (centre < 0) centre = 0;
    if (centre >= n_slots) centre = n_slots - 1;
    for (int r = 0; r <= n_slots / 2; r++) {
        int b1 = centre - r;
        if (b1 >= 0 && b1 < n_slots && !(occupied & (1ULL << b1))) {
            int freq = FT8_AUDIO_SCAN_MIN_HZ + b1 * FT8_AUDIO_SLOT_HZ;
            ESP_LOGI(TAG, "clear-tone scan: clear at %d Hz (r=%d, %d stations heard)", freq, r, n);
            return freq;
        }
        if (r > 0) {
            int b2 = centre + r;
            if (b2 < n_slots && !(occupied & (1ULL << b2))) {
                int freq = FT8_AUDIO_SCAN_MIN_HZ + b2 * FT8_AUDIO_SLOT_HZ;
                ESP_LOGI(TAG, "clear-tone scan: clear at %d Hz (r=%d, %d stations heard)", freq, r, n);
                return freq;
            }
        }
    }

    ESP_LOGW(TAG, "clear-tone scan: all %d slots occupied - staying at %d Hz",
             n_slots, center_hz);
    return center_hz;
}

int ft8_find_clear_tone_hz(void)
{
    return ft8_find_clear_tone_hz_near(FT8_TX_CQ_DEFAULT_FREQ_HZ);
}

// --- TX tone preference / hold (see ft8_tx.h for the semantics) --------------
int ft8_tx_get_tone_pref_hz(void) { return s_tone_pref_hz; }
bool ft8_tx_get_tone_hold(void)   { return s_tone_hold; }

void ft8_tx_set_tone_pref_hz(int hz)
{
    if (hz < FT8_TX_TONE_MIN_HZ || hz > FT8_TX_TONE_MAX_HZ) return;
    s_tone_pref_hz = hz;
    settings_set_tx_tone_hz((uint16_t)hz);   // debounced NVS flush
    ESP_LOGI(TAG, "TX tone preference -> %d Hz (hold %s)",
             hz, s_tone_hold ? "ON" : "off");
}

void ft8_tx_set_tone_hold(bool on)
{
    s_tone_hold = on;
    settings_set_tx_tone_hold(on);
    ESP_LOGI(TAG, "TX tone hold %s (%d Hz)", on ? "ON" : "off", s_tone_pref_hz);
}

int ft8_tx_pick_tone_hz(void)
{
    if (s_tone_hold) {
        ESP_LOGI(TAG, "TX tone held at %d Hz - no clear-slot scan", s_tone_pref_hz);
        return s_tone_pref_hz;
    }
    return ft8_find_clear_tone_hz_near(s_tone_pref_hz);
}

int ft8_tx_pick_heartbeat_tone_hz(void)
{
    if (s_tone_hold) return s_tone_pref_hz;

    // Not ft8_find_clear_tone_hz_near(): that one walks the whole passband and
    // would leave the heartbeat part of it when the part is busy.
    int n_slots = 0, n = 0;
    const uint64_t occupied = build_tone_occupancy(&n_slots, &n);
    const int mid = (FT8_TX_HB_MIN_HZ + FT8_TX_HB_MAX_HZ) / 2;
    int best = mid, best_d = INT_MAX;
    for (int hz = FT8_TX_HB_MIN_HZ; hz + FT8_AUDIO_SLOT_HZ <= FT8_TX_HB_MAX_HZ;
         hz += FT8_AUDIO_SLOT_HZ) {
        const int bin = (hz - FT8_AUDIO_SCAN_MIN_HZ) / FT8_AUDIO_SLOT_HZ;
        if (bin < 0 || bin >= n_slots || (occupied & (1ULL << bin))) continue;
        const int d = hz > mid ? hz - mid : mid - hz;
        if (d < best_d) { best_d = d; best = hz; }
    }
    ESP_LOGI(TAG, "heartbeat tone: %d Hz (%s, %d stations heard)", best,
             best_d == INT_MAX ? "all slots busy" : "clear", n);
    return best;
}

ft8_clash_t ft8_tx_clash_level(void)
{
    // Grab the armed freq and target call under the lock, then release before
    // calling ft8_screen_get_all() (which takes its own mutex).
    lock();
    if (s_state == FT8_TX_IDLE) { unlock(); return FT8_CLASH_NONE; }
    int our_hz      = s_armed.audio_freq_hz;
    ft8_tx_kind_t kind = s_armed.kind;
    char target[FT8_CALL_MAX_LEN];
    strncpy(target, s_armed.target_call, sizeof(target) - 1);
    target[sizeof(target) - 1] = '\0';
    unlock();

    // PSRAM: called every 1 s from the FT8 screen's clock timer while a TX is
    // armed/active, far too frequent for an ~11 KB internal-RAM allocation.
    ft8_call_t *calls = heap_caps_malloc(FT8_CALL_TABLE_SIZE * sizeof(ft8_call_t),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!calls) return FT8_CLASH_NONE;
    int n = 0;
    ft8_screen_get_all(calls, FT8_CALL_TABLE_SIZE, &n);

    const int n_slots = (FT8_AUDIO_SCAN_MAX_HZ - FT8_AUDIO_SCAN_MIN_HZ) / FT8_AUDIO_SLOT_HZ;
    int our_bin = (our_hz - FT8_AUDIO_SCAN_MIN_HZ) / FT8_AUDIO_SLOT_HZ;

    // Parity filter (Roy KI0ER field report, 2026-08-07: "FREQ BUSY appeared even
    // though the ODD strip showed my offset in green"): this check predates the
    // v1.3.4 occupancy parity fix and never received it, so a station heard only
    // in the OPPOSITE window still raised the warning - which is exactly when it
    // is wrong, because that station cannot collide with us.
    bool our_even = false;
    bool parity_known = ft8_tx_get_parity_lock(&our_even);
    const int period_ms = ft8_op_mode_slot_ms();

    // Track the STRONGEST colliding station rather than stopping at the first:
    // one loud neighbour must outrank three faint ones for the display's sake.
    bool clash = false;
    int  worst_snr = -128;
    if (our_bin >= 0 && our_bin < n_slots) {
        for (int i = 0; i < n; i++) {
            // For a REPLY, the target station IS expected at this frequency —
            // skip them. A second station at the same bin (pile-up) is still a clash.
            if (kind == FT8_TX_KIND_REPLY && target[0] &&
                strncmp(calls[i].call, target, sizeof(calls[i].call)) == 0)
                continue;
            if (parity_known && calls[i].last_utc > 0) {
                int64_t sidx = ((int64_t)calls[i].last_utc * 1000 + period_ms / 2) / period_ms;
                if ((((sidx % 2) == 0)) != our_even) continue;   // opposite window
            }
            int their_bin = ((int)calls[i].last_freq - FT8_AUDIO_SCAN_MIN_HZ) / FT8_AUDIO_SLOT_HZ;
            if (abs(their_bin - our_bin) <= 1) {
                clash = true;
                if (calls[i].last_snr_db > worst_snr) worst_snr = calls[i].last_snr_db;
                // No early break any more - the loudest collider decides the
                // level, and the table is already in hand.
            }
        }
    }
    free(calls);
    if (!clash) return FT8_CLASH_NONE;
    return (worst_snr >= FT8_CLASH_STRONG_SNR_DB) ? FT8_CLASH_STRONG : FT8_CLASH_WEAK;
}

// Unchanged contract for the ENGINE: any collision at all. relocate_cq_tone_if_
// clashing() must keep moving a CQ off an occupied slot however weak the
// occupant, so grading belongs to the display and nowhere else.
bool ft8_tx_is_clashing(void)
{
    return ft8_tx_clash_level() != FT8_CLASH_NONE;
}

// ---------------------------------------------------------------------------
// Message building
// ---------------------------------------------------------------------------

bool ft8_tx_build_request(ft8_tx_kind_t kind,
                          const char *target_call,
                          int target_audio_freq_hz,
                          int64_t target_last_utc,
                          const char *extra,
                          ft8_tx_request_t *out_req,
                          char *out_err, size_t out_err_len)
{
    if (out_err && out_err_len) out_err[0] = '\0';
    if (!out_req) return false;
    memset(out_req, 0, sizeof(*out_req));

    SETTINGS_ON_HEAP(s);
    settings_load_all(s);
    if (!s->my_callsign[0] || !s->my_grid[0]) {
        if (out_err) snprintf(out_err, out_err_len,
                              "Set your callsign and grid first (Settings)");
        return false;
    }

    const char *call_to;
    if (kind == FT8_TX_KIND_CQ) {
        call_to = "CQ";
    } else {
        if (!target_call || !target_call[0]) {
            if (out_err) snprintf(out_err, out_err_len, "No target callsign");
            return false;
        }
        call_to = target_call;
        strncpy(out_req->target_call, target_call, sizeof(out_req->target_call) - 1);
    }

    /* Third field: explicit extra overrides my_grid for QSO exchange messages.
     *
     * ⛔ THE GRID GOES OUT AS FOUR CHARACTERS, NEVER SIX.
     *
     * FT8's standard message and JS8's heartbeat both carry a 4-character
     * locator; neither has a field for the subsquare. Passing the stored grid
     * straight through does not merely lose the extra two characters - in JS8
     * it loses the CALLSIGN. js8_text_rest_is_grid() tests strlen()==4, so
     * "JO65TR" is not recognised as a grid, is not stripped, and then passes
     * the "looks like a callsign" test (it has letters and digits), so it is
     * taken AS the callsign and the real one is discarded:
     *
     *   'CQ OZ2LAV JO65TR' -> frame -> 'CQ JO65TR'
     *
     * Measured on the field Tab5 (OZ2LAV, JO65TR) 2026-10-10: the round-trip
     * guard refused every CQ, so the station could not call CQ at all. The
     * guard was right; the input was wrong.
     *
     * ⚠ The stored setting is NOT truncated - wspr_rx.c and ft8_screen_view.c
     * feed it to maidenhead_to_latlon() for distance, where the subsquare is
     * worth having. Only the transmitted form is cut.
     *
     * wspr_tx.c:151 already did exactly this, with the same reasoning. The
     * idiom existed; FT8/JS8 just never adopted it. */
    char grid4[5];
    snprintf(grid4, sizeof(grid4), "%.4s", s->my_grid);
    const char *third = extra ? extra : grid4;
    if (!third[0]) {
        if (out_err) snprintf(out_err, out_err_len, "No grid set (Settings)");
        return false;
    }

    // Slot parity: REPLY/ROGER_RPT/73 all fire on the slot opposite to when
    // the target last transmitted (target_last_utc). CQ fires on any slot
    // unless the caller overrides use_parity+want_even_slot afterwards.
    bool needs_parity = (kind == FT8_TX_KIND_REPLY    ||
                         kind == FT8_TX_KIND_ROGER_RPT ||
                         kind == FT8_TX_KIND_73);

    out_req->kind           = kind;
    out_req->audio_freq_hz  = target_audio_freq_hz;
    out_req->protocol       = cur_proto();
    out_req->want_even_slot = needs_parity ? !slot_is_even(target_last_utc, out_req->protocol) : false;
    out_req->use_parity     = needs_parity && (target_last_utc != 0);
    // Render first, then encode: JS8 encodes FROM the line (see
    // encode_request_tones), and the line is also what the operator reads.
    snprintf(out_req->display_text, sizeof(out_req->display_text),
             "%s %s %s", call_to, s->my_callsign, third);
    // Encode now — never at burst time. Errors surface here in the UI, not
    // mid-burst where there's nothing we can do about them.
    if (!encode_request_tones(out_req, out_req->display_text,
                              call_to, s->my_callsign, third, out_err, out_err_len)) {
        return false;
    }
    if (extra) strncpy(out_req->extra_field, extra, sizeof(out_req->extra_field) - 1);

    static const char * const kind_names[] = { "reply", "CQ", "roger-rpt", "73" };
    ESP_LOGI(TAG, "built %s: '%s' @ %d Hz%s",
             kind_names[kind], out_req->display_text, out_req->audio_freq_hz,
             out_req->use_parity
                 ? (out_req->want_even_slot ? " (EVEN)" : " (ODD)")
                 : " (any slot)");
    return true;
}

bool ft8_tx_build_request_fd(ft8_tx_kind_t kind,
                             const char *target_call,
                             int target_audio_freq_hz,
                             int64_t target_last_utc,
                             const char *class_section,
                             ft8_tx_request_t *out_req,
                             char *out_err, size_t out_err_len)
{
    if (out_err && out_err_len) out_err[0] = '\0';
    if (!out_req) return false;
    memset(out_req, 0, sizeof(*out_req));

    if (kind != FT8_TX_KIND_REPLY && kind != FT8_TX_KIND_ROGER_RPT) {
        if (out_err) snprintf(out_err, out_err_len, "Bad kind for Field Day message");
        return false;
    }
    /* ⛔ The FD exchange is an FT8 message type (0.3/0.4) and this builder
     * forces FTX_PROTOCOL_FT8 below. For FT4 that is harmless - the operator
     * gets an FT8 burst on an FT8-length slot. For JS8 it is NOT: the slot
     * engine is decoding JS8, so the burst would be unintelligible to the
     * JS8 stations the operator believes they are working, and to us. Refuse,
     * rather than transmit an FT8 frame under a JS8 label. */
    if (ftx_protocol_is_js8(ft8_op_mode_protocol())) {
        if (out_err) snprintf(out_err, out_err_len,
                              "Field Day has no JS8 message - switch to FT8");
        return false;
    }
    if (!target_call || !target_call[0]) {
        if (out_err) snprintf(out_err, out_err_len, "No target callsign");
        return false;
    }
    if (!class_section || !class_section[0]) {
        if (out_err) snprintf(out_err, out_err_len, "No Field Day class/section");
        return false;
    }

    SETTINGS_ON_HEAP(s);
    settings_load_all(s);
    if (!s->my_callsign[0]) {
        if (out_err) snprintf(out_err, out_err_len, "Set your callsign first (Settings)");
        return false;
    }

    strncpy(out_req->target_call, target_call, sizeof(out_req->target_call) - 1);

    ftx_message_t msg;
    ftx_message_rc_t rc = ftx_message_encode_arrl_fd(&msg, ft8_hash_if(), target_call, s->my_callsign, class_section);
    if (rc != FTX_MESSAGE_RC_OK) {
        if (out_err) snprintf(out_err, out_err_len,
                              "Can't encode Field Day message (rc=%d)", (int)rc);
        return false;
    }

    out_req->kind           = kind;
    out_req->audio_freq_hz  = target_audio_freq_hz;
    out_req->want_even_slot = !slot_is_even(target_last_utc, FTX_PROTOCOL_FT8);
    out_req->use_parity     = (target_last_utc != 0);
    // ARRL Field Day exchange has no FT4 wire format - always FT8, regardless
    // of the operator's current FT8/FT4 sub-mode selection.
    out_req->protocol       = FTX_PROTOCOL_FT8;
    ft8_encode(msg.payload, out_req->tones);
    snprintf(out_req->display_text, sizeof(out_req->display_text),
             "%s %s %s", target_call, s->my_callsign, class_section);
    strncpy(out_req->extra_field, class_section, sizeof(out_req->extra_field) - 1);

    ESP_LOGI(TAG, "built FD %s: '%s' @ %d Hz%s",
             kind == FT8_TX_KIND_REPLY ? "reply" : "roger-rpt",
             out_req->display_text, out_req->audio_freq_hz,
             out_req->use_parity ? (out_req->want_even_slot ? " (EVEN)" : " (ODD)") : " (any slot)");
    return true;
}

bool ft8_tx_build_request_text(const char *message_text,
                               int audio_freq_hz,
                               ft8_tx_request_t *out_req,
                               char *out_err, size_t out_err_len)
{
    if (out_err && out_err_len) out_err[0] = '\0';
    if (!out_req) return false;
    memset(out_req, 0, sizeof(*out_req));
    if (!message_text || !message_text[0]) {
        if (out_err) snprintf(out_err, out_err_len, "Empty message");
        return false;
    }

    // Defensive normalisation: whitespace is SYNTAX in a 77-bit message, not
    // formatting. A stray leading space breaks "CQ" detection outright (field-hit:
    // a preset saved as " CQ JP ...", 2026-07-15), and a doubled interior space
    // is worse - it encodes cleanly as a DIFFERENT message and keys the radio
    // (field-hit: Don WB0LQW's "CQ  POTA WB0LQW" went out as "CQ  <...> +00",
    // 2026-08-14). Normalise into a local copy so every caller is covered
    // regardless of where the text came from.
    char trimmed[32];   // matches out_req->display_text; FT8 messages are short
    {
        strncpy(trimmed, message_text, sizeof(trimmed) - 1);
        trimmed[sizeof(trimmed) - 1] = '\0';
        ft8_msg_normalize(trimmed);
        if (!trimmed[0]) {
            if (out_err) snprintf(out_err, out_err_len, "Empty message");
            return false;
        }
        /* ⛔ A SAVED PRESET CAN STILL CARRY A SIX-CHARACTER GRID.
         *
         * Truncating my_grid where the default preset is built (ft8_cq_modal)
         * fixes new text only. A preset the operator saved earlier keeps the
         * six-character locator in its STRING, and would still be refused by
         * the round-trip guard below - the instance fixed, the class not.
         *
         * So cut it here as well, where every text path passes: if the last
         * token is a full LL##LL locator, drop the subsquare. Both FT8's
         * standard message and JS8's heartbeat carry four characters, so
         * nothing that could have been transmitted is lost.
         *
         * Only the LAST token, and only a complete 6-character locator - a
         * CQ qualifier ("CQ POTA OZ1LAV JO65") must not be touched, and a
         * 4-character grid is already right. */
        {
            char *last = strrchr(trimmed, ' ');
            char *tok  = last ? last + 1 : trimmed;
            if (strlen(tok) == 6 &&
                tok[0] >= 'A' && tok[0] <= 'R' && tok[1] >= 'A' && tok[1] <= 'R' &&
                tok[2] >= '0' && tok[2] <= '9' && tok[3] >= '0' && tok[3] <= '9' &&
                tok[4] >= 'A' && tok[4] <= 'X' && tok[5] >= 'A' && tok[5] <= 'X') {
                ESP_LOGI(TAG, "grid '%s' -> '%.4s' (the wire carries 4 characters)",
                         tok, tok);
                tok[4] = '\0';
            }
        }
        message_text = trimmed;
    }

    out_req->kind          = FT8_TX_KIND_CQ;
    out_req->audio_freq_hz = audio_freq_hz;
    out_req->use_parity    = false;
    out_req->want_even_slot = false;
    out_req->protocol      = cur_proto();
    snprintf(out_req->display_text, sizeof(out_req->display_text), "%s", message_text);

    /* JS8 has its own round-trip guard, and it is a stronger one: the frame
     * carries exactly the fields js8_text.c renders, so text -> frame -> text
     * is an identity for everything with a JS8 form. The one documented
     * exception is a CQ suffix ("CQ POTA OZ1LAV" -> "CQ OZ1LAV"), which JS8's
     * Heartbeat has no field for - the same class of loss FT8's guard already
     * permits for tokens the 77-bit packer drops. */
    if (ftx_protocol_is_js8(out_req->protocol)) {
        uint8_t frame[JS8_FRAME_BYTES];
        uint8_t itype = 0;
        if (!js8_text_to_frame(message_text, frame, &itype)) {
            if (out_err) snprintf(out_err, out_err_len,
                                  "'%s' has no JS8 form", message_text);
            ESP_LOGW(TAG, "JS8 encode refused: '%s'", message_text);
            return false;
        }
        char seen[JS8_TEXT_MAX] = "";
        if (!js8_frame_to_text(frame, seen, sizeof(seen))) {
            if (out_err) snprintf(out_err, out_err_len,
                                  "'%s' would not survive transmission", message_text);
            ESP_LOGW(TAG, "JS8 round-trip guard: '%s' packed but will not render", message_text);
            return false;
        }
        if (strcmp(message_text, seen) != 0) {
            SETTINGS_ON_HEAP(s);
            settings_load_all(s);
            if (!ft8_msg_roundtrip_ok(message_text, seen, s->my_callsign)) {
                if (out_err) snprintf(out_err, out_err_len,
                                      "'%s' would go out as '%s' - not transmitted",
                                      message_text, seen);
                ESP_LOGW(TAG, "JS8 round-trip guard REFUSED: '%s' -> '%s'",
                         message_text, seen);
                return false;
            }
        }
        js8_encode(frame, itype, out_req->protocol, out_req->tones);
        ESP_LOGI(TAG, "built JS8 text: '%s' @ %d Hz", out_req->display_text, audio_freq_hz);
        return true;
    }

    ftx_message_t msg;
    ftx_message_rc_t rc = ftx_message_encode(&msg, ft8_hash_if(), message_text);
    if (rc != FTX_MESSAGE_RC_OK) {
        if (out_err) snprintf(out_err, out_err_len,
                              "Can't encode '%s' (rc=%d)", message_text, (int)rc);
        return false;
    }

    // Decode the payload back the way the far end will, and refuse to key if it
    // no longer means what the operator typed. ftx_message_encode() succeeding
    // proves only that SOMETHING encoded - Don's message encoded perfectly and
    // transmitted for 12.6 s as a signal report to a hashed callsign. The check
    // is deliberately about meaning, not bytes: the protocol legitimately drops
    // tokens it has no room for ("CQ POTA PJ4/K1ABC" goes out as "CQ PJ4/K1ABC"),
    // and refusing those would be worse than the fault being guarded against.
    {
        char seen[64] = "";
        ftx_message_offsets_t offs;
        SETTINGS_ON_HEAP(s);
        settings_load_all(s);
        if (ftx_message_decode(&msg, ft8_hash_if(), seen, &offs) != FTX_MESSAGE_RC_OK) {
            if (out_err) snprintf(out_err, out_err_len,
                                  "'%s' would not survive transmission", message_text);
            ESP_LOGW(TAG, "round-trip guard: '%s' encoded but will not decode", message_text);
            return false;
        }
        if (!ft8_msg_roundtrip_ok(message_text, seen, s->my_callsign)) {
            if (out_err) snprintf(out_err, out_err_len,
                                  "'%s' would go out as '%s' - not transmitted",
                                  message_text, seen);
            ESP_LOGW(TAG, "round-trip guard REFUSED: '%s' -> receivers would see '%s'",
                     message_text, seen);
            return false;
        }
    }

    encode_tones(msg.payload, out_req->tones, out_req->protocol);

    ESP_LOGI(TAG, "built text CQ: '%s' @ %d Hz", out_req->display_text, audio_freq_hz);
    return true;
}

// ---------------------------------------------------------------------------
// Arm / disarm / abort / status
// ---------------------------------------------------------------------------

/* ── QDX transmit (Mark Hammond N8MH's QDX TX, 2026-11-18/19) ────────────
 * A QDX takes no TA; tones: it transmits the USB audio it is given. So on a
 * QDX a burst is:
 *   1. cat_qdx_tx_enter:    Q9 0 + the TRUE dial, both read back
 *   2. cat_qdx_key_down:    QDX model bands + band guard at the keying site,
 *                           then TX;
 *   3. qdx_usb_tx_play_fsk: the CPFSK symbols as 48 kHz USB audio, timed by
 *                           the sample count
 *   4. cat_qdx_key_up:      RX; (always, three tries)
 *   5. cat_qdx_tx_exit:     IQ mode back on, VFO back under the dial (always)
 * The QMX's TA path, its PC;/SW; power sampling and SWR trip do not apply: a
 * QDX has no TA and no power readback. Antenna Tune on a QDX is one steady
 * 1500 Hz tone through the same path (tune_modal.c).
 * s_qdx_tx_busy: a burst or a tune owns the QDX transmit path. */
#define QDX_TUNE_HZ   1500u
#define QDX_TUNE_S      15u   /* Mark 2026-11-19: long key-down is hard on the QDX finals */
static volatile bool     s_qdx_tx_busy     = false;
static volatile bool     s_qdx_tune_active = false;
static volatile bool     s_qdx_tune_stop   = false;
static volatile uint32_t s_qdx_tune_dial   = 0;
static volatile int64_t  s_qdx_tune_t0_us  = 0;

static void qdx_tune_task(void *arg)
{
    (void)arg;
    const uint32_t dial = s_qdx_tune_dial;
    cat_poll_hold(CAT_HOLD_TX_BURST);
    char gerr[160] = "";
    if (cat_qdx_tx_enter(dial) == ESP_OK) {
        const uint32_t rf = dial + QDX_TUNE_HZ;
        if (cat_qdx_key_down(dial, rf, rf, "Antenna Tune", gerr, sizeof gerr) == ESP_OK) {
            ESP_LOGI(TAG, "QDX Tune: keyed, %u Hz tone (RF %lu Hz), up to %u s",
                     (unsigned)QDX_TUNE_HZ, (unsigned long)rf, (unsigned)QDX_TUNE_S);
            static const uint8_t tone0[1] = { 0 };
            esp_err_t perr = ESP_OK;
            (void)qdx_usb_tx_play_fsk(tone0, 1, (float)QDX_TUNE_HZ, 1.0f,
                                      QDX_TUNE_S * QDX_USB_TX_RATE_HZ, &s_qdx_tune_stop, &perr);
        } else {
            ESP_LOGE(TAG, "QDX Tune not keyed: %s", gerr[0] ? gerr : "TX; failed");
            if (gerr[0]) ui_toast_alert_ms(gerr, 10000);
        }
        /* Always: also covers a TX; that landed but reported an error. */
        if (cat_qdx_key_up() != ESP_OK)
            ESP_LOGE(TAG, "QDX Tune: RX; NOT confirmed sent");
    } else {
        ESP_LOGE(TAG, "QDX Tune: the radio did not confirm native mode - not keyed");
        ui_toast_alert_ms("QDX Tune refused: the radio did not confirm the dial", 8000);
    }
    cat_qdx_tx_exit(dial);   /* always: also undoes a half-done enter */
    cat_poll_release(CAT_HOLD_TX_BURST);
    ESP_LOGI(TAG, "QDX Tune: ended after %lld ms",
             (long long)((esp_timer_get_time() - s_qdx_tune_t0_us) / 1000));
    s_qdx_tx_busy     = false;
    s_qdx_tune_active = false;
    psram_task_park();
}

bool ft8_tx_qdx_tune_start(char *err, size_t err_len)
{
    if (err && err_len) err[0] = 0;
    if (!cat_is_qdx() || !qdx_usb_tx_ready()) {
        if (err) snprintf(err, err_len, "QDX transmit is not available");
        return false;
    }
    if (s_qdx_tune_active || s_qdx_tx_busy || s_state == FT8_TX_ACTIVE) {
        if (err) snprintf(err, err_len, "A transmission is already in progress");
        return false;
    }
    if (cat_user_pause_active()) {
        if (err) snprintf(err, err_len, "Radio released - take it back first");
        return false;
    }
    if (cat_poll_held_by_other(CAT_HOLD_TX_BURST)) {
        if (err) snprintf(err, err_len, "Another transmission holds the radio");
        return false;
    }
    const uint32_t d = cat_get_frequency();
    if (!cat_qdx_tx_band_ok(d + QDX_TUNE_HZ, d + QDX_TUNE_HZ)) {
        if (err) snprintf(err, err_len, "Tune: %lu kHz is outside the %s bands",
                          (unsigned long)(d / 1000), cat_qdx_model_label());
        return false;
    }
    s_qdx_tune_dial   = d;
    s_qdx_tune_stop   = false;
    s_qdx_tune_active = true;
    s_qdx_tx_busy     = true;
    s_qdx_tune_t0_us  = esp_timer_get_time();
    (void)psram_task_reap();
    if (!psram_task_create_reapable(qdx_tune_task, "qdx_tune", 8192, NULL, 2, 1)) {
        s_qdx_tune_active = false;
        s_qdx_tx_busy     = false;
        if (err) snprintf(err, err_len, "Could not start the tune task");
        return false;
    }
    return true;
}
void ft8_tx_qdx_tune_stop(void)   { s_qdx_tune_stop = true; }
bool ft8_tx_qdx_tune_active(void) { return s_qdx_tune_active; }
int  ft8_tx_qdx_tune_left_s(void)
{
    if (!s_qdx_tune_active) return 0;
    int64_t el = (esp_timer_get_time() - s_qdx_tune_t0_us) / 1000000;
    return el >= (int64_t)QDX_TUNE_S ? 0 : (int)(QDX_TUNE_S - el);
}

/* The RF width a frame occupies above its base tone: tones x spacing
 * (FT8 8 x 6.25 = 50 Hz, FT4 4 x 20.83 = 84, JS8 Turbo 8 x 20 = 160). The
 * band checks test base .. base + this, so the top tone is inside too. */
static uint32_t ftx_span_hz(ftx_protocol_t p)
{
    const float w = (float)ftx_protocol_num_tones(p) * ftx_protocol_tone_spacing_hz(p);
    return (uint32_t)(w + 0.999f);
}

/* A QDX cannot be set to a mode: whatever MD; reports, its USB audio is its
 * digital mode. cat.c reads firmware before 1.08's MD3 as USB too. */
static bool qdx_mode_is_digital(const char *mode)
{
    return strcmp(mode, "USB") == 0 || strcmp(mode, "CW") == 0 ||
           strcmp(mode, "DiGi") == 0;
}

static void qdx_ft8_burst(const ft8_tx_request_t *req, int nn, int64_t symbol_period_us,
                          float tone_spacing_hz, int slot_ms, uint32_t tx_dial)
{
#if !FT8_TX_SEND_LIVE
    ESP_LOGI(TAG, "[DRY RUN] QDX %s burst '%s' on %lu Hz + %d Hz - radio not keyed",
             ftx_protocol_name(req->protocol), req->display_text,
             (unsigned long)tx_dial, req->audio_freq_hz);
    (void)nn; (void)symbol_period_us; (void)tone_spacing_hz; (void)slot_ms;
    return;
#else
    if (s_qdx_tune_active) {
        ESP_LOGW(TAG, "QDX %s burst skipped: Tune is transmitting",
                 ftx_protocol_name(req->protocol));
        return;
    }
    /* Tune may still be winding down - wait for it. */
    for (int w = 0; w < 200 && s_qdx_tx_busy; w++) vTaskDelay(pdMS_TO_TICKS(10));
    s_qdx_tx_busy = true;
    cat_poll_hold(CAT_HOLD_TX_BURST);
    const int64_t t0 = esp_timer_get_time();
    bool keyed = false;
    int  sent  = 0;

    if (cat_qdx_tx_enter(tx_dial) != ESP_OK) {
        ESP_LOGE(TAG, "QDX TX: the radio did not confirm native mode on %lu Hz - NOT keying",
                 (unsigned long)tx_dial);
        ft8_status_set("QDX TX refused: radio did not confirm the dial");
        ui_toast_alert_ms("QDX TX refused: the radio did not confirm the TX dial", 8000);
    } else {
        char gerr[160] = "";
        const uint32_t rf_lo = tx_dial + (uint32_t)req->audio_freq_hz;
        const uint32_t rf_hi = rf_lo + ftx_span_hz(req->protocol);
        esp_err_t e = cat_qdx_key_down(tx_dial, rf_lo, rf_hi, ftx_protocol_name(req->protocol),
                                       gerr, sizeof gerr);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "QDX TX not keyed (0x%x): %s", e, gerr[0] ? gerr : "TX; failed");
            if (gerr[0]) { ui_toast_alert_ms(gerr, 15000); ft8_status_set("%s", gerr); }
        } else {
            keyed = true;
            struct timeval tvk;
            gettimeofday(&tvk, NULL);
            int64_t key_ms = (int64_t)tvk.tv_sec * 1000 + tvk.tv_usec / 1000;
            ESP_LOGI(TAG, "QDX %s key down at +%lld ms into the slot (switch-over %lld ms)",
                     ftx_protocol_name(req->protocol), (long long)(key_ms % slot_ms),
                     (long long)((esp_timer_get_time() - t0) / 1000));
            ft8_status_set("TX %s", req->display_text);
            esp_err_t perr = ESP_OK;
            const uint32_t sps = (uint32_t)(symbol_period_us * (int64_t)QDX_USB_TX_RATE_HZ / 1000000);
            sent = qdx_usb_tx_play_fsk(req->tones, nn, (float)req->audio_freq_hz,
                                       tone_spacing_hz, sps, &s_abort_requested, &perr);
            if (perr != ESP_OK)
                ESP_LOGW(TAG, "QDX TX audio: first error %s", esp_err_to_name(perr));
            if (sent < nn) {
                s_last_abort_ms = (int)((esp_timer_get_time() - t0) / 1000);
                ESP_LOGW(TAG, "QDX TX stopped at symbol %d/%d%s", sent, nn,
                         s_abort_requested ? " (abort requested)" : "");
            }
        }
        /* RX; whenever TX; might have been sent - and also when it was not,
         * which costs nothing and covers a write that landed but reported
         * an error. */
        if (cat_qdx_key_up() != ESP_OK)
            ESP_LOGE(TAG, "QDX TX: RX; NOT confirmed sent - check the QDX is receiving");
    }
    cat_qdx_tx_exit(tx_dial);   /* always: also undoes a half-done enter */
    cat_poll_release(CAT_HOLD_TX_BURST);
    s_qdx_tx_busy = false;
    s_last_complete = keyed && sent >= nn;
    ESP_LOGI(TAG, "QDX %s burst %s: '%s' (%d/%d symbols, %lld ms)",
             ftx_protocol_name(req->protocol),
             !keyed ? "NOT SENT" : (sent < nn ? "ABORTED" : "complete"),
             req->display_text, sent, nn,
             (long long)((esp_timer_get_time() - t0) / 1000));
#endif
}

bool ft8_tx_arm(const ft8_tx_request_t *req, char *out_err, size_t out_err_len)
{
    if (out_err && out_err_len) out_err[0] = '\0';
    if (!req) return false;
#if KX3_PORT_FT8_TX_ENABLED
    if (cat_kx3_update_held()) {
        if (out_err && out_err_len) snprintf(out_err, out_err_len, "Firmware update in progress");
        return false;
    }
    audio_tx_digital_protocol_t pcm_protocol;
    if (!kx3_ftx_protocol(req->protocol, &pcm_protocol)) {
        if (out_err && out_err_len) snprintf(out_err, out_err_len,
            "Unsupported KX3 transmit protocol");
        return false;
    }
#endif

#if KX3_PORT_RECEIVE_ONLY && !KX3_PORT_FT8_TX_ENABLED
    if (out_err && out_err_len) {
        snprintf(out_err, out_err_len, "KX3 port is receive-only");
    }
    ESP_LOGW(TAG, "TX arm rejected: KX3 receive-only build");
    return false;
#endif

    /* QDX: the tones go over USB audio (qdx_ft8_burst), so it can transmit
     * only once its playback interface is claimed. The model bands are
     * refused here, at the tap, with the reason on screen - and again at
     * key-down (cat_qdx_key_down). */
    const bool sim_arm = settings_get_sim_mode_en();
    const bool qdx_arm = cat_is_qdx() && !sim_arm;
    if (qdx_arm) {
        if (!qdx_usb_tx_ready()) {
            if (out_err) snprintf(out_err, out_err_len,
                                  "QDX TX unavailable: its USB audio output did not open");
            return false;
        }
        const uint32_t d  = cat_get_frequency();
        const uint32_t lo = d + (uint32_t)req->audio_freq_hz;
        if (!cat_qdx_tx_band_ok(lo, lo + ftx_span_hz(req->protocol))) {
            if (out_err && out_err_len)
                snprintf(out_err, out_err_len,
                         "QDX TX: %lu.%03lu MHz is outside the %s bands",
                         (unsigned long)(d / 1000000), (unsigned long)((d / 1000) % 1000),
                         cat_qdx_model_label());
            return false;
        }
    }

    lock();
    bool already_active = (s_state == FT8_TX_ACTIVE);
#if KX3_PORT_FT8_TX_ENABLED
    already_active |= s_state == FT8_TX_ARMED &&
        (ftx_protocol_is_js8(req->protocol) || ftx_protocol_is_js8(s_armed.protocol));
#endif
    unlock();
    if (already_active) {
        if (out_err) snprintf(out_err, out_err_len, "Transmission already in progress");
        return false;
    }

    // SWR protection latched by an earlier burst. Refuse everything - including
    // the QSO machine's automatic re-arms - until the operator clears it.
#if !KX3_PORT_FT8_TX_ENABLED
    if (s_swr_tripped) {
        if (out_err) snprintf(out_err, out_err_len,
                              "SWR protection tripped at %.1f:1 - check the antenna",
                              (double)s_swr_trip_value);
        return false;
    }
#endif

    // The operator has released the radio to its own front panel. Arming here
    // would key it from under their hands mid-menu: the TX burst writes TX;/TA;
    // straight to the CDC pipe and does NOT go through the paused poll task, so
    // the pause has to be enforced at this end too.
    if (cat_user_pause_active()) {
        if (out_err) snprintf(out_err, out_err_len, "Radio released - take it back first");
        return false;
    }

    // ---- Digi-mode pre-flight (slow path - runs OUTSIDE the lock, so the
    // status getter / UI indicator stay responsive while this blocks the
    // calling task for up to ~1s). See ft8_tx.h doc comment + plan §5 for
    // why this happens here (seconds of lead time) and not at burst time
    // (where any settle delay would shift the slot-synchronised TX start).
    // Skipped entirely under the FT8 simulation-mode hard interlock (see
    // ft8_sim.h) - cat_set_mode() below is a real CAT write, and sim mode's
    // whole point is that NOTHING here touches a possibly-connected QMX.
    //
    // ⛔ Read via the narrow accessor, NOT settings_load_all() (#409) - this
    // function runs on whatever task called ft8_tx_arm(), which includes the
    // httpd worker task (10 KB stack) via the web UI's tone-apply re-arm path.
    // A whole qmx_settings_t on that stack rebooted the Tab5 every time.
    bool sim = settings_get_sim_mode_en();
    /* No radio, no arm: the mode below would be the one cached from a lost
     * link (wspr_tx.c, Mark N8MH 2026-12-05). */
    if (!sim_arm && FT8_TX_SEND_LIVE && !cat_is_ready()) {
        ESP_LOGW(TAG, "arm: no radio connected - not arming");
        if (out_err) snprintf(out_err, out_err_len, "No radio connected");
        return false;
    }
    const char *mode = sim ? "DiGi" : cat_get_mode_str();
    if (qdx_arm && qdx_mode_is_digital(mode)) {
        /* A QDX cannot be set to a mode (MD writes are not on its allowlist)
         * and its USB audio IS its digital mode: nothing to switch. */
    } else if (strcmp(mode, "DiGi") != 0) {
        ESP_LOGI(TAG, "arm: %s mode is '%s' - switching to Digi...", cat_radio_name(), mode);
        cat_set_mode("FT8");   // hamlib_mode_to_digit() maps this to digit '6' = DiGi
        bool confirmed = false;
        for (int i = 0; i < FT8_TX_MODE_POLL_TRIES; i++) {
            vTaskDelay(pdMS_TO_TICKS(FT8_TX_MODE_POLL_MS));
            if (strcmp(cat_get_mode_str(), "DiGi") == 0) { confirmed = true; break; }
        }
        if (!confirmed) {
            ESP_LOGW(TAG, "arm: %s would not confirm Digi mode (still '%s')",
                     cat_radio_name(), cat_get_mode_str());
            if (out_err) snprintf(out_err, out_err_len,
                                  "%s won't switch to Digi mode - check the radio", cat_radio_name());
            return false;
        }
        ESP_LOGI(TAG, "arm: %s confirmed Digi mode", cat_radio_name());
    }

#if KX3_PORT_FT8_TX_ENABLED
    if (!sim) {
        cat_kx3_status_t kx3;
        cat_get_kx3_status(&kx3);
        if (!cat_is_ready() || !audio_tx_ready()) {
            if (out_err) snprintf(out_err, out_err_len,
                                  "KX3 CAT or USB audio is not ready");
            return false;
        }
        if (cat_kx3_cw_busy() || cat_kx3_is_transmitting()) {
            if (out_err) snprintf(out_err, out_err_len, "Radio transmitter is busy");
            return false;
        }
        if (kx3.data_submode != 0) {
            if (out_err) snprintf(out_err, out_err_len,
                                  "Select KX3 DATA A mode first");
            return false;
        }
    }
#endif

    lock();
    if (s_state == FT8_TX_ACTIVE) {
        // A burst could have started while we were blocked in pre-flight
        // above (e.g. a previously-armed request fired). Don't clobber it.
        unlock();
        if (out_err) snprintf(out_err, out_err_len, "Transmission already in progress");
        return false;
    }
    s_armed = *req;
#if KX3_PORT_FT8_TX_ENABLED
    s_last_complete = false;
    s_last_abort_ms = 0; /* Disarming an unsent frame is not completion. */
    s_pcm_dial_hz = cat_get_frequency();
    s_abort_requested = false;
#endif
    /* ⛔ STAMPED HERE, CHECKED IN ft8_tx_run(). A request armed in sim mode
     * must never key the radio for real: sim was read when the burst RAN, so a
     * reply to a phantom armed just before sim went OFF went out on 40 m into
     * a 20 m antenna (shack sim, 2026-11-26, SWR latch). `sim` is read above. */
    s_armed.armed_in_sim = sim;
    s_state = FT8_TX_ARMED;
    unlock();

    const char *parity_desc;
    if (req->kind == FT8_TX_KIND_CQ) {
        parity_desc = req->use_parity
                    ? (req->want_even_slot ? "CQ - EVEN slots only" : "CQ - ODD slots only")
                    : "CQ - next slot (any parity)";
    } else {
        parity_desc = req->want_even_slot ? "reply - needs EVEN slot" : "reply - needs ODD slot";
    }
    ESP_LOGI(TAG, "ARMED: '%s' (%s)", req->display_text, parity_desc);
    return true;
}

void ft8_tx_disarm(void)
{
    lock();
    if (s_state == FT8_TX_ARMED) {
        ESP_LOGI(TAG, "disarmed: '%s'", s_armed.display_text);
        s_state = FT8_TX_IDLE;
        memset(&s_armed, 0, sizeof(s_armed));
    }
    unlock();
}

void ft8_tx_request_abort(void)
{
    // Plain volatile flag, checked only between symbol sends inside
    // ft8_tx_run() - same cooperative pattern as cat.c's s_poll_paused.
    // No lock needed: at worst a stale request (state already IDLE) sets a
    // flag that ft8_tx_run() clears on its next entry without ever reading it.
    ESP_LOGI(TAG, "abort requested");
    s_abort_requested = true;
#if KX3_PORT_FT8_TX_ENABLED
    audio_tx_digital_abort();
#endif
}

ft8_tx_state_t ft8_tx_get_status(char *text, size_t text_len, int *secs_until)
{
    lock();
    ft8_tx_state_t st = s_state;
    int secs = 0;

    if (text && text_len) {
        if (st == FT8_TX_IDLE) {
            text[0] = '\0';
        } else {
            strncpy(text, s_armed.display_text, text_len - 1);
            text[text_len - 1] = '\0';
        }
    }
    if (st == FT8_TX_ARMED) {
        secs = ft8_tx_seconds_until_slot(s_armed.use_parity,
                                  s_armed.want_even_slot,
                                  s_armed.protocol);
    }
    unlock();

    if (secs_until) *secs_until = secs;
    return st;
}

int ft8_tx_get_tone_hz(void)
{
    lock();
    int hz = (s_state == FT8_TX_IDLE) ? 0 : s_armed.audio_freq_hz;
    unlock();
    return hz;
}

bool ft8_tx_get_parity_lock(bool *want_even)
{
    lock();
    bool locked = (s_state != FT8_TX_IDLE) && s_armed.use_parity;
    if (locked && want_even) *want_even = s_armed.want_even_slot;
    unlock();
    return locked;
}

// ---------------------------------------------------------------------------
// Slot-loop integration
// ---------------------------------------------------------------------------

bool ft8_tx_should_run_this_slot(int64_t slot_start_ms, ft8_tx_request_t *out)
{
    if (!out) return false;

#if KX3_PORT_RECEIVE_ONLY && !KX3_PORT_FT8_TX_ENABLED
    (void)slot_start_ms;
    return false;
#endif

    // Belt and braces against a pause that arrived AFTER something was armed:
    // ft8_tx_arm() already refuses while the radio is released, but a request
    // armed a slot earlier is still sitting there waiting for its boundary, and
    // that boundary must not key a radio the operator is holding.
    if (cat_user_pause_active()) return false;

#if KX3_PORT_FT8_TX_ENABLED
    struct timeval tv_slot;
    gettimeofday(&tv_slot, NULL);
    int64_t now_slot_ms = (int64_t)tv_slot.tv_sec * 1000 + tv_slot.tv_usec / 1000;
#endif

    lock();
    bool fire = false;
    // Fire when: no parity requirement, OR parity matches.
    // use_parity is always true for REPLY; for CQ it's true only when the
    // operator has set an explicit EVEN/ODD TX preference.
    //
    // Parity is computed from the ARMED request's own protocol period
    // (s_armed.protocol), not a hardcoded /15. slot_start_ms is always an
    // exact multiple of that period (wait_for_slot_boundary_ms in ft8_test.c
    // quantizes it), so slot_start_ms/period_ms is an exact integer slot
    // index whose parity flips on EVERY real slot. This matters for FT4
    // (7.5 s period): the old version took whole-second slot_sec and divided
    // by the FT8-only constant 15, which for a 7.5 s grid truncates the
    // half-second and produces a broken even-even-odd-odd PAIRED pattern
    // instead of alternating every slot (seen on-air as CQ firing on two
    // consecutive slots, then silent for two, repeating) - this is what fixed
    // that. For FT8 (period exactly 15000 ms) the result is numerically
    // identical to the old formula, so FT8 behaviour is unchanged.
    int period_ms = ftx_protocol_slot_ms(s_armed.protocol);
    bool is_even = ((slot_start_ms / period_ms) % 2) == 0;
    if (s_state == FT8_TX_ARMED &&
#if KX3_PORT_FT8_TX_ENABLED
        (s_armed.armed_in_sim ||
         kx3_ftx_slot_fits(s_armed.protocol, slot_start_ms, now_slot_ms)) &&
#endif
        (!s_armed.use_parity || is_even == s_armed.want_even_slot)) {
        *out = s_armed;
#if KX3_PORT_FT8_TX_ENABLED
        s_pcm_slot_start_ms = slot_start_ms;
#endif
        s_state = FT8_TX_ACTIVE;
        fire = true;
    }
    unlock();

    if (fire) {
        /* ⭐ HOW LATE ARE WE, EXACTLY. Randy N4OPI, 2026-10-04: two stations
         * emailed him that his transmissions were 2 and 2.5 s late, which he
         * had never had in ten years on a PC. Part of that is the late-fire
         * rescue doing its job, but nobody had measured the BASELINE - what a
         * plain CQ, with nothing to wait for, costs between the boundary and
         * the first symbol.
         *
         * ⛔ Measure it HERE, from the same clock that defines slot_start_ms.
         * The first attempt derived it by cross-referencing the decode task's
         * "slot N UTC x" line against this one, and that is wrong: the decode
         * runs a slot BEHIND the capture, so those two anchors are ~15 s apart
         * and the subtraction silently produced a plausible number. One
         * gettimeofday() against the boundary we were handed cannot drift that
         * way. */
        struct timeval tvn;
        gettimeofday(&tvn, NULL);
        int64_t now_ms = (int64_t)tvn.tv_sec * 1000 + tvn.tv_usec / 1000;
        ESP_LOGI(TAG, "slot @%lldms: armed request '%s' matches - going ACTIVE "
                      "(+%lld ms into the slot)",
                 (long long)slot_start_ms, out->display_text,
                 (long long)(now_ms - slot_start_ms));
    }
    return fire;
}

bool ft8_tx_slot_would_run(int64_t slot_start_ms)
{
    // Same parity/state test as ft8_tx_should_run_this_slot(), minus the
    // ARMED -> ACTIVE transition - a pure query for the hold-for-decode gate.
    lock();
    int period_ms = ftx_protocol_slot_ms(s_armed.protocol);
    bool is_even = ((slot_start_ms / period_ms) % 2) == 0;
    bool would = (s_state == FT8_TX_ARMED &&
                  (!s_armed.use_parity || is_even == s_armed.want_even_slot));
    unlock();
    return would;
}

// ---------------------------------------------------------------------------
// Burst executor
// ---------------------------------------------------------------------------

// Sends one CAT command - or, in dry-run/simulation mode, just logs it with
// a microsecond timestamp relative to t0. Centralising this keeps the burst
// sequencing identical between dry-run/sim and live modes; only the actual
// wire write differs. `buf` is a fully-formatted literal (no '%' survives
// from e.g. "TA1234.56;"), so passing it through cat_send_raw_cmd's
// printf-style interface as "%s" is safe.
//
// `sim` is the FT8 simulation-mode hard interlock (see ft8_sim.h): when
// true, NOT ONE byte reaches the CDC-ACM link, regardless of FT8_TX_SEND_LIVE
// - this is the only thing standing between "practice mode" and actually
// keying up a real, possibly-connected QMX.
static void tx_cmd(int64_t t0, bool sim, const char *fmt, ...)
{
    char buf[40];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (sim) {
        ESP_LOGI(TAG, "[SIM t+%6lldus] %s", (long long)(esp_timer_get_time() - t0), buf);
        return;
    }
#if FT8_TX_SEND_LIVE
    esp_err_t err = cat_send_raw_cmd("%s", buf);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "send failed (0x%x): %s - continuing burst (radio may be disconnected)", err, buf);
    }
#else
    ESP_LOGI(TAG, "[DRY RUN t+%6lldus] %s", (long long)(esp_timer_get_time() - t0), buf);
#endif
}

// ⛔ THE ONE CAT WRITE WHOSE FAILURE HAS A PHYSICAL CONSEQUENCE.
//
// tx_cmd() logs a failed send and carries on, which is right for the 79 tone
// updates - a dropped tone is one bad symbol. It is NOT right for the command
// that STOPS TRANSMITTING. A single transient CDC failure there leaves the
// radio KEYED, with nothing in the firmware ever trying again, and this project
// already documents that transient CDC TX failures happen (cat.c's poll task
// tolerates ~20 in a row before giving up).
//
// Roy KI0ER, 2026-08-19: "the QMX Panadapter told the QMX radio that it should
// stop TX, but the QMX radio did not stop TX" - his radio stayed keyed until he
// power-cycled it, with the Tab5 UI running normally throughout. That is
// exactly the shape of one dropped RX; and no retry. Not confirmed from his log
// (the ring had rotated past the event), so this is a real gap being closed on
// its own merits rather than a proven diagnosis.
//
// Retries hard and says so loudly if it never gets through - a silent failure
// here is the operator transmitting without knowing.
static bool tx_cmd_critical(int64_t t0, bool sim, const char *cmd)
{
    if (sim) { ESP_LOGI(TAG, "[SIM t+%6lldus] %s", (long long)(esp_timer_get_time() - t0), cmd); return true; }
#if FT8_TX_SEND_LIVE
    for (int i = 0; i < FT8_TX_STOP_RETRIES; i++) {
        esp_err_t err = cat_send_raw_cmd("%s", cmd);
        if (err == ESP_OK) {
            if (i) ESP_LOGW(TAG, "%s succeeded on attempt %d - radio is back in receive", cmd, i + 1);
            return true;
        }
        ESP_LOGW(TAG, "%s FAILED (0x%x), attempt %d/%d - retrying",
                 cmd, err, i + 1, FT8_TX_STOP_RETRIES);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    // Hand it to the poll task, which owns the pipe and keeps trying on every
    // cycle that succeeds. Roy KI0ER's log shows why this matters more than the
    // retries above: his link came back ~2 s AFTER the burst had given up, and
    // nothing re-sent RX;, so the radio transmitted until he power-cycled it.
    ESP_LOGE(TAG, "⚠ %s NEVER GOT THROUGH - handing to CAT to re-assert", cmd);
    cat_request_force_rx();
    return false;
#else
    ESP_LOGI(TAG, "[DRY RUN t+%6lldus] %s", (long long)(esp_timer_get_time() - t0), cmd);
    return true;
#endif
}

// Sleep until t0 + offset_us, if that's still in the future. Anchoring every
// target to the fixed t0 (rather than chaining vTaskDelay calls) keeps 79
// sends from drifting cumulatively over the ~12.6s burst.
static void sleep_until(int64_t t0, int64_t offset_us)
{
    int64_t target = t0 + offset_us;
    int64_t now = esp_timer_get_time();
    if (target > now) {
        vTaskDelay(pdMS_TO_TICKS((uint32_t)((target - now) / 1000)));
    }
}

int ft8_tx_last_abort_ms(void) { return s_last_abort_ms; }
bool ft8_tx_last_complete(void) { return s_last_complete; }

void ft8_tx_run(const ft8_tx_request_t *req)
{
    if (!req) return;
#if KX3_PORT_RECEIVE_ONLY && !KX3_PORT_FT8_TX_ENABLED
    ESP_LOGE(TAG, "TX run blocked: KX3 receive-only build");
    return;
#endif
#if KX3_PORT_FT8_TX_ENABLED
    s_last_abort_ms = 0; /* Only a complete PCM frame sets this to -1. */
#else
    s_abort_requested = false;
    s_last_abort_ms = -1;
#endif
    s_last_complete = false;

    // FT8 simulation-mode hard interlock (see ft8_sim.h): when on, this
    // function still runs its full real-time-accurate sequence (so
    // ft8_qso.c's slot timing and state transitions behave identically to a
    // real burst), but every cat_* call is replaced with a log line - no
    // byte ever reaches the CDC-ACM link, so a real, connected QMX can never
    // be keyed while practicing against phantom stations. Checked once per
    // burst (not cached) so toggling the drawer switch mid-session takes
    // effect on the very next TX.
    //
    bool sim = settings_get_sim_mode_en();

    // Per-protocol timing/encoding, captured once from req->protocol (never
    // re-read from the live ft8_op_mode_get() mid-burst - see ft8_tx.h).
    const bool    is_ft4         = (req->protocol == FTX_PROTOCOL_FT4);
    const int     nn             = is_ft4 ? FT4_NN : FT8_NN;
    /* ⛔ ASKED, NOT TERNARIED. These two lines used to read
     *   is_ft4 ? FT4_... : FT8_...
     * which is the exact shape constants.h warns about: a two-way ternary
     * cannot express a six-way fact, and it put every JS8 submode on FT8's
     * 160 ms / 6.25 Hz. Turbo would have keyed 79 symbols at a third of its
     * rate and nobody would ever have decoded it. */
    const int64_t symbol_period_us = ftx_protocol_symbol_period_us(req->protocol);
    const float   tone_spacing_hz  = ftx_protocol_tone_spacing_hz(req->protocol);
    const int     slot_ms          = ftx_protocol_slot_ms(req->protocol);

    /* ⛔ JS8 would reach here with FT8's timing - which is CORRECT for Normal,
     * 1920 samples per symbol and 79 symbols - but with FT8's TONES, because
     * ft8_encode() above has no JS8 branch. The frame would be unintelligible
     * and would look like a JS8 transmission on the band.
     *
     * ftx_protocol_is_implemented() is what keeps that from happening, and the
     * check is here as well as at the mode selector: this is the last point
     * before the radio is keyed. */
    if (!ftx_protocol_is_implemented(req->protocol)) {
        ESP_LOGE(TAG, "refusing to transmit %s - not implemented in this build",
                 ftx_protocol_name(req->protocol));
        return;
    }

#if KX3_PORT_FT8_TX_ENABLED
    if (!sim) {
        audio_tx_digital_protocol_t pcm_protocol;
        const bool radio_allowed = !req->armed_in_sim && ft8_hop_wait_confirmed(1000);
        /* Match JS8Call's nominal start delay, using the claimed slot rather
         * than modulo time (a late call must not jump to the following slot).
         * STOP remains live throughout this wait. */
        if (ftx_protocol_is_js8(req->protocol)) {
            const int64_t target = s_pcm_slot_start_ms +
                                  ftx_protocol_start_delay_ms(req->protocol);
            struct timeval tv;
            do {
                gettimeofday(&tv, NULL);
                int64_t now = (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
                if (now >= target || s_abort_requested) break;
                vTaskDelay(pdMS_TO_TICKS(10));
            } while (true);
        }
        struct timeval current;
        gettimeofday(&current, NULL);
        const int64_t now_ms = (int64_t)current.tv_sec * 1000 + current.tv_usec / 1000;
        const bool fits = kx3_ftx_slot_fits(req->protocol, s_pcm_slot_start_ms, now_ms);
        cat_kx3_status_t kx3;
        cat_get_kx3_status(&kx3);
        const char *kx3_mode = cat_get_mode_str();
        if (!kx3_ftx_protocol(req->protocol, &pcm_protocol) || !fits ||
            !radio_allowed || s_abort_requested ||
            (ftx_protocol_is_js8(req->protocol) && cat_get_frequency() != s_pcm_dial_hz) ||
            !cat_is_ready() || !audio_tx_ready() || !kx3_mode ||
            strcmp(kx3_mode, "DiGi") != 0 || kx3.data_submode != 0) {
            ft8_status_set("TX skipped: KX3 mode, link, simulation or band changed");
            ESP_LOGW(TAG, "KX3 PCM TX skipped before key-down");
            lock();
            s_state = FT8_TX_IDLE;
            memset(&s_armed, 0, sizeof(s_armed));
            unlock();
            return;
        }
        int64_t started_us = esp_timer_get_time();
        ft8_status_set("TX %s", req->display_text);
        bool complete = audio_tx_digital_run(
            pcm_protocol, req->tones, (size_t)nn,
            (float)req->audio_freq_hz, &s_abort_requested);
        audio_tx_digital_stats_t pcm;
        audio_tx_digital_test_stats(&pcm);
        if (!complete) {
            s_last_abort_ms = (int)(pcm.frames_sent * 1000ULL /
                                    KX3_AUDIO_SAMPLE_RATE);
            if (pcm.rx_unconfirmed)
                ft8_status_set("KX3 RX unconfirmed - waiting for CAT recovery");
            else
                ft8_status_set("TX stopped: %s", req->display_text);
            ESP_LOGW(TAG, "KX3 %s PCM TX stopped after %d ms: '%s'",
                     ftx_protocol_label(req->protocol), s_last_abort_ms,
                     req->display_text);
        } else {
            s_last_abort_ms = -1;
            s_last_complete = true;
            ESP_LOGI(TAG, "KX3 %s PCM TX complete: '%s' (%lld ms)",
                     ftx_protocol_label(req->protocol), req->display_text,
                     (long long)((esp_timer_get_time() - started_us) / 1000));
        }
        lock();
        s_state = FT8_TX_IDLE;
        memset(&s_armed, 0, sizeof(s_armed));
        unlock();
        s_abort_requested = false;
        return;
    }
#endif

    if (sim) s_last_abort_ms = -1;

    // Final pre-flight: a cheap *cached-string* read (cat_get_mode_str()
    // just returns the digit from the last MD; poll response - no CAT round
    // trip), not a re-check-and-fix. If the operator changed modes after
    // arming, abort cleanly *before* TX; - a corrective cat_set_mode() here
    // would shift the burst start off the slot boundary and desync every
    // receiving decoder. Invariant: start exactly on time, or not at all.
    // Skipped entirely in sim mode - there's no real radio mode to drift.
    const char *mode = sim ? "DiGi" : cat_get_mode_str();
    /* ⛔ BAND GUARD (T48), in the same pre-flight and for the same stated
     * reason: "start exactly on time, or not at all". A burst spans
     * ftx_span_hz() above its base (FT8 50 Hz, FT4 84, JS8 Turbo 160) -
     * checked, because a dial at the top band edge puts the top tone outside
     * while the base is inside. */
    char band_err[160] = "";
    /* ⛔ A HOP AT THE BOUNDARY KEYED 8 ms AFTER ITS FA WRITE (sim, 2026-11-26).
     * Whether a real QMX had retuned by then was never measured, so key-down
     * now waits until the radio itself reports the hop's band (FA poll, every
     * 150 ms), up to 1 s, and skips the slot otherwise. A late start shifts
     * the whole burst, as the hold-for-decode late fire already does. The FA
     * answer proves the radio took the write; it is not an RF measurement.
     * After that, cat_get_frequency() is the radio's own report, and the band
     * guard judges it, not the hop's target. No-op when no hop is pending. */
    const bool hop_confirmed = sim || ft8_hop_wait_confirmed(1000);
    const uint32_t tx_dial = sim ? 0u : cat_get_frequency();
    const bool band_ok = sim ? true
        : tx_band_guard_allows(tx_dial + (uint32_t)req->audio_freq_hz,
                               tx_dial + (uint32_t)req->audio_freq_hz + ftx_span_hz(req->protocol),
                               ftx_protocol_name(req->protocol),
                               band_err, sizeof band_err);
    /* A QDX keys through qdx_ft8_burst(), and only with its playback claimed. */
    const bool qdx_burst = cat_is_qdx() && !settings_get_sim_mode_en();
    if (!hop_confirmed) {
        ESP_LOGW(TAG, "TX skipped before key-down: the radio did not confirm the band hop within 1 s");
        ft8_status_set("TX skipped: band hop not confirmed");
    } else if (req->armed_in_sim && !sim) {
        /* See the stamp in ft8_tx_arm(). Sim went OFF after this was armed. */
        ESP_LOGW(TAG, "TX refused before key-down: '%s' was armed in simulation mode, "
                      "which is now off - not keyed", req->display_text);
        ft8_status_set("TX refused: armed in simulation");
    } else if (!sim && FT8_TX_SEND_LIVE && !cat_is_ready()) {
        /* ⛔ NO RADIO, NO BURST (2026-11-26, sibling of the WSPR fix). The
         * mode string and dial are CACHED, so with the QMX gone they still
         * pass, the key-down fails silently and the stop's force-RX then logs
         * "the radio may still be transmitting" for a radio that is absent. */
        ESP_LOGW(TAG, "TX skipped before key-down: no radio (CAT link down)");
        ft8_status_set("TX skipped: no radio");
    } else if (!band_ok) {
        ESP_LOGE(TAG, "TX aborted before key-up: %s", band_err);
        ui_toast_alert_ms(band_err, 15000);
        ft8_status_set("%s", band_err);
    } else if (qdx_burst && !qdx_usb_tx_ready()) {
        ESP_LOGE(TAG, "TX aborted before key-up: the QDX's USB audio output is not open");
        ft8_status_set("QDX TX unavailable: its USB audio output is not open");
    } else if (strcmp(mode, "DiGi") != 0 && !(qdx_burst && qdx_mode_is_digital(mode))) {
        ESP_LOGW(TAG, "TX aborted before key-up: mode drifted to '%s' (need DiGi)", mode);
    } else if (qdx_burst) {
        qdx_ft8_burst(req, nn, symbol_period_us, tone_spacing_hz, slot_ms, tx_dial);
    } else {
        ESP_LOGI(TAG, "TX burst starting (%s): '%s' base=%d Hz%s",
                 ftx_protocol_name(req->protocol), req->display_text, req->audio_freq_hz,
                 sim ? (is_ft4 ? "  [FT4 - simulation mode]"
                               : "  [SIMULATION - radio not keyed]")
                     : (FT8_TX_SEND_LIVE ? "" : "  [DRY RUN - logging only, radio not keyed]"));

        // Exclusive use of the CDC-ACM link for the whole burst - an
        // interleaved FA;/MD;/FW; poll mid-sequence could desync our timing
        // or garble the stream. Cooperative flag only (see cat.c) - never
        // vTaskSuspend, which risks deadlocking on the driver's internal
        // mutex if the poll task is suspended mid-transfer. Not needed in
        // sim mode - nothing here touches the CDC link.
        if (!sim) cat_poll_hold(CAT_HOLD_TX_BURST);

        int64_t t0 = esp_timer_get_time();
        // DT-follow-partner: shift the burst to land on the partner's beat when
        // they're significantly off the band's timing (ft8_qso sets the offset).
        // Anchored to the SLOT BOUNDARY (not "now"), so it's consistent whether
        // we were triggered right at the boundary or mid-slot via the
        // reply-on-immediate path; clamped to >= now (can't transmit into the
        // past, so an "early" partner just gets the boundary). No-op when 0.
        if (s_follow_offset_us != 0) {
            struct timeval tv;
            gettimeofday(&tv, NULL);
            int64_t now_unix_us = (int64_t)tv.tv_sec * 1000000LL + tv.tv_usec;
            int64_t period_us   = (int64_t)(is_ft4 ? 7500000 : 15000000);
            int64_t boundary_esp = t0 - (now_unix_us % period_us);   // esp_timer at the boundary
            int64_t target = boundary_esp + s_follow_offset_us;
            if (target > t0) {
                t0 = target;
                ESP_LOGI(TAG, "DT-follow: burst shifted %+d ms to partner's beat",
                         s_follow_offset_us / 1000);
            }
        }
        sleep_until(t0, 0);       // wait for the (boundary+follow) start; no-op when follow==0
        /* ⭐ THE SECOND HALF OF THE SAME QUESTION (see "going ACTIVE" above).
         * That line says how late the slot loop REACHED the TX check; this one
         * says how late the radio is actually keyed. The difference between the
         * two is everything this function does in between - the poll hold, the
         * DT-follow shift and sleep_until. Without both points, a baseline of
         * ~0.9 s cannot be attributed to either, and attributing it to the
         * wrong one is how the first estimate went wrong. */
        {
            struct timeval tvk;
            gettimeofday(&tvk, NULL);
            int64_t key_ms = (int64_t)tvk.tv_sec * 1000 + tvk.tv_usec / 1000;
            int     per_ms = slot_ms;
            ESP_LOGI(TAG, "key down at +%lld ms into the slot",
                     (long long)(key_ms % per_ms));
        }
        tx_cmd(t0, sim, "TX;");   // key down - radio's own envelope shaping

        // Live power/SWR: fire ONE non-blocking PC;SW; once the PA has settled
        // (symbol 6 ≈ 1 s in), then read the async response a few symbols later
        // (symbol 14). Both steps fit inside the 160 ms inter-symbol slack (the
        // send is a CDC write measured at ~250 us (M2, 2026-10-14 - the "50 ms"
        // this line used to quote is the write's TIMEOUT, not its cost); the read just parses
        // buffers), so symbol timing is undisturbed - unlike cat_query_power_swr()'s
        // ~600 ms blocking wait, which is why that one only runs at burst end.
        // Result populates s_last_* so the "TRANSMITTING:" line shows the CURRENT
        // burst's reading from ~2 s in. Skipped in sim mode (no real link).
        bool ps_sent = false, ps_have = false;
        int  ps_read_at = 0;
        // Diagnostic only (Randy N4OPI, 2026-09-16: web PWR sometimes takes
        // "as much as 6 seconds", sometimes "never updates during the current
        // TX cycle"). The post-burst query a few lines below already logs
        // every attempt; this mid-burst cycle never did, so a slow or failed
        // burst was silent right up to whatever the NEXT successful read
        // happened to show. ps_attempts counts every send/read round; the
        // per-round line below reports why each one did or didn't land, and
        // the summary after the symbol loop reports the outcome for the whole
        // burst in one line, cheap to grep for.
        int   ps_attempts = 0;
        int   ps_first_ok_symbol = -1;
        int64_t ps_first_ok_ms = -1;
        // SWR protection limit, sampled once per burst so a settings change
        // mid-transmission cannot alter the rules half way through.
        float swr_limit = 0.0f;
        {
            uint8_t lim_x10 = settings_get_swr_limit_x10();
            if (lim_x10 > 0) swr_limit = (float)lim_x10 / 10.0f;
        }

        bool aborted = false;
        for (int i = 0; i < nn; i++) {
            if (s_abort_requested) {
                ESP_LOGW(TAG, "TX abort requested at symbol %d/%d - keying up now", i, nn);
                aborted = true;
                // How far into the burst we got, so the slot loop can decide
                // whether enough of the slot is left to be worth listening to
                // (see ft8_tx_last_abort_ms and #136).
                s_last_abort_ms = (int)((esp_timer_get_time() - t0) / 1000);
                break;
            }
            // Update status every ~10 symbols so the UI shows TX progress.
            if (i == 0 || i % 10 == 0) {
                ft8_status_set("%s[%d/%d] %s", sim ? "SIM TX " : "TX ", i + 1, nn, req->display_text);
            }
            float freq = (float)req->audio_freq_hz + (float)req->tones[i] * tone_spacing_hz;
            sleep_until(t0, (int64_t)i * symbol_period_us);
            tx_cmd(t0, sim, "TA%.2f;", (double)freq);
            // Live power/SWR mid-burst query is FT8-only timing (tuned to FT8's
            // 160 ms symbol slack at symbols 6/14) and is skipped for FT4 on
            // those grounds alone - see the note on the branch below. This
            // comment used to add "forced sim anyway - !sim is always false here
            // when is_ft4", contradicting the correction eight lines below it.
#if FT8_TX_SEND_LIVE
            // FT8 only. FT4's symbol period is 48 ms, and a mid-burst query
            // does not fit in the slack, so it would shift symbol timing.
            // ⚠ THE REASON THIS COMMENT USED TO GIVE WAS WRONG: it said "a CDC
            // write is bounded at 50 ms", which is the TIMEOUT argument passed to
            // cdc_acm_host_data_tx_blocking(), not what a write costs. M2
            // measured 1800 writes on 2026-10-14: p50 250 us, p99 1.9 ms, max
            // 3.6 ms (cat_ta_latency_probe, docs/js8-feasibility.md fact 1). The
            // WRITE was never the problem here. What does not fit is the ROUND
            // TRIP - send PC;SW;, wait for the radio to answer - and that cost
            // has NOT been measured. So the behaviour stands on an unmeasured
            // assumption now rather than a mismeasured one; do not "fix" it by
            // enabling FT4 sampling until the round trip is timed. FT4 relies on the post-burst check below,
            // which still latches the transmitter off for every LATER burst -
            // the fault is caught one burst later, not never.
            // (Comments here and in ft8_test.c used to claim FT4 TX was
            // force-routed through the simulation interlock. It is not - `sim`
            // is settings' sim_mode_en and nothing else - so this branch really
            // did run for live FT4 bursts. Corrected 2026-08-09.)
            if (!sim && !is_ft4) {
                // Sample repeatedly, not once: with SWR protection armed this
                // reading is a safety input, and one sample 2 s into a 12.7 s
                // burst would let a fault run for the other 10 s. The cycle is
                // send at symbol N, read at N+8 (~1.3 s), repeat - each step
                // still fits the 160 ms inter-symbol slack, same as before.
                if (!ps_sent && i >= 6) {
                    cat_pwr_swr_async_send();
                    ps_sent = true;
                    ps_read_at = i + 8;
                    ps_attempts++;
                    ESP_LOGI(TAG, "live pwr/swr: attempt %d sent at symbol %d/%d (t=%ldms)",
                             ps_attempts, i, nn, (long)((esp_timer_get_time() - t0) / 1000));
                } else if (ps_sent && i >= ps_read_at) {
                    float pw = -1.0f, sw = -1.0f;
                    esp_err_t rd_err = cat_pwr_swr_async_read(&pw, &sw);
                    int64_t t_ms = (esp_timer_get_time() - t0) / 1000;
                    if (rd_err == ESP_OK && pw >= 0.0f && sw >= 0.0f) {
                        s_last_power_w   = pw;
                        s_last_swr       = sw;
                        s_last_pwr_swr_us = esp_timer_get_time(); s_last_pwr_swr_gen = cat_link_gen();
                        if (ps_first_ok_symbol < 0) {
                            ps_first_ok_symbol = i;
                            ps_first_ok_ms = t_ms;
                        }
                        ps_have = true;
                        ESP_LOGI(TAG, "live TX power=%.1fW SWR=%.2f (attempt %d, symbol %d/%d, t=%ldms)",
                                 (double)pw, (double)sw, ps_attempts, i, nn, (long)t_ms);
                        // Trip: cut the burst short and latch. Only a reading
                        // with real power behind it counts - SW; can report a
                        // meaningless ratio when the PA is not actually loaded.
                        if (swr_limit > 0.0f && sw >= swr_limit && pw > 0.1f) {
                            ESP_LOGE(TAG, "SWR PROTECTION: %.2f:1 >= %.1f:1 limit at symbol %d/%d "
                                          "- aborting burst and latching TX off",
                                     (double)sw, (double)swr_limit, i, nn);
                            s_swr_trip_value = sw;
                            s_swr_tripped    = true;
                            aborted = true;
                            break;
                        }
                    } else {
                        // Either still waiting (rd_err == ESP_ERR_TIMEOUT, the
                        // QMX hasn't answered yet) or it answered but one field
                        // came back negative/unparseable - cat_pwr_swr_async_read()
                        // already logs the raw pc/sw strings on a genuine OK, so
                        // this line is what is missing on every OTHER outcome.
                        ESP_LOGW(TAG, "live pwr/swr: attempt %d not usable at symbol %d/%d "
                                      "(t=%ldms, err=0x%x, pw=%.1f, sw=%.2f) - retrying",
                                 ps_attempts, i, nn, (long)t_ms, rd_err, (double)pw, (double)sw);
                    }
                    ps_sent = false;   // re-arm the next send/read cycle
                }
            } else if (sim && !ps_have && i == nn / 4) {
                /* ⛔ THIS USED TO CATCH LIVE FT4 AND INVENT A POWER READING.
                 *
                 * The condition above is `!sim && !is_ft4`, so its `else` is
                 * `sim || is_ft4` - and a LIVE FT4 burst therefore wrote the
                 * simulation placeholder (5.0 W / 1.20) into the live
                 * s_last_power_w / s_last_swr, on a radio that was really
                 * keyed. Gyula HA3HZ, 2026-08-30: "on Tab5 the max. power is
                 * always 5.0W - while QMX indicates higher. This only happens
                 * with FT4." His log has zero "radio not keyed" lines and shows
                 * `sim TX power=5.0W (placeholder, not measured)` on bursts that
                 * were genuinely on the air, while his FT8 bursts logged real
                 * `live TX power=5.3..5.5W`.
                 *
                 * Same rule as never writing 599 into an ADIF record: a number
                 * nobody measured must not be presented as a measurement. FT4
                 * is not sampled mid-burst (48 ms symbols; the PC;SW; ROUND TRIP
                 * does not fit - ⚠ this used to cite a "50 ms CDC write bound",
                 * which is a timeout, not a cost, and M2 has since measured the
                 * write at 250 us; see the symbol loop above), so the honest
                 * answer is no
                 * reading at all - see #300 for why the post-burst query is not
                 * a substitute either. */
                // Simulated burst (settings' sim mode): no real PA to query,
                // so populate the same s_last_*
                // fields with a fixed placeholder reading at roughly the same
                // point in the burst a real reading would land, so the UI's
                // live PWR/SWR line behaves identically either way.
                s_last_power_w    = FT8_TX_SIM_POWER_W;
                s_last_swr        = FT8_TX_SIM_SWR;
                s_last_pwr_swr_us = esp_timer_get_time(); s_last_pwr_swr_gen = cat_link_gen();
                ps_have = true;
                ESP_LOGI(TAG, "sim TX power=%.1fW SWR=%.2f (placeholder, not measured)",
                         (double)FT8_TX_SIM_POWER_W, (double)FT8_TX_SIM_SWR);
            }
#endif
        }

#if FT8_TX_SEND_LIVE
        // Diagnostic summary for the whole burst - see ps_attempts' own
        // comment above. One line, cheap to grep for ("live pwr/swr: burst
        // summary"), and the thing to look at first for "sometimes never
        // updates": if ps_first_ok_symbol never got set, every attempt this
        // burst was rejected, not just slow.
        if (!sim && !is_ft4) {
            if (ps_first_ok_symbol >= 0) {
                ESP_LOGI(TAG, "live pwr/swr: burst summary - %d attempt(s), first usable "
                              "reading at symbol %d/%d (t=%ldms)",
                         ps_attempts, ps_first_ok_symbol, nn, (long)ps_first_ok_ms);
            } else {
                ESP_LOGW(TAG, "live pwr/swr: burst summary - %d attempt(s), NO usable "
                              "reading this burst - display kept the previous one",
                         ps_attempts);
            }
        }
#endif

        if (!aborted) {
            // Let the final symbol play out its full period before keying
            // up - otherwise we'd truncate the last tone for receivers.
            sleep_until(t0, (int64_t)nn * symbol_period_us);
        }
        // Either way - whether all symbols played or we broke out early
        // on an abort request - key up immediately now. This is the part
        // that must ALWAYS run: the radio must never be left transmitting.
        {
            char keyup[24];
            snprintf(keyup, sizeof(keyup), "TA%.0f;", (double)FT8_TX_KEYUP_TONE_HZ);
            tx_cmd_critical(t0, sim, keyup);   // drops the envelope
        }
        vTaskDelay(pdMS_TO_TICKS(FT8_TX_ENVELOPE_SETTLE_MS));

        // Query power/SWR while still keyed - SW; returns no reading once
        // back in Receive mode. Do this for both normal and aborted bursts.
        // Skipped entirely in sim mode - there's nothing to query.
        float power_w = -1.0f, swr = -1.0f;
#if FT8_TX_SEND_LIVE
        if (!sim) {
            esp_err_t pswr_err = cat_query_power_swr(&power_w, &swr);
            ESP_LOGI(TAG, "post-burst PC/SW query: err=0x%x power=%.1f swr=%.2f",
                     pswr_err, (double)power_w, (double)swr);
            if (power_w >= 0.0f && swr >= 0.0f) {
                ESP_LOGI(TAG, "TX power=%.1fW SWR=%.2f", (double)power_w, (double)swr);
                // ⛔ RANDY N4OPI'S "DISPLAYS A FRACTION OF THE ACTUAL POWER" -
                // caught in the diagnostic capture added for this, 2026-09-16.
                // This query runs AFTER the envelope-drop keyup tone and its
                // settle delay (FT8_TX_ENVELOPE_SETTLE_MS), by which point the
                // QMX's PA has often already started ramping down - so on an
                // FT8 burst (which the mid-burst sampler above already read
                // consistently and accurately, symbol 14 onward, every ~1.3s)
                // this backstop reading sometimes lands on a genuinely-lower
                // instantaneous power as the RF is winding down, not a wrong
                // measurement of a wrong thing. Real captured example: mid-burst
                // read 3.7W/SWR 1.20 at symbol 77/79 (t=12334ms), then this
                // query ~340ms later read 0.0W/SWR 1.22 - both true readings of
                // the antenna at their own instant, but the second one is not
                // what the burst actually ran at, and it was unconditionally
                // overwriting the good value every single burst, so the display
                // was a coin toss between the two.
                //
                // So: only let this update the DISPLAYED figures when nothing
                // better already came from mid-burst this transmission (FT4 has
                // no mid-burst sampler at all - #300 - so it always lands here).
                // The SWR-protection trip below stays UNCONDITIONAL regardless -
                // a fault appearing only in this last instant must still latch,
                // and power_w > 0.1f already excludes a winding-down near-zero
                // reading from ever tripping it.
                if (!ps_have) {
                    s_last_power_w = power_w;
                    s_last_swr = swr;
                    s_last_pwr_swr_us = esp_timer_get_time(); s_last_pwr_swr_gen = cat_link_gen();
                }
                // Post-burst trip. Catches what the mid-burst sampler could not:
                // an FT4 burst (no mid-burst query at all), a fault that only
                // appeared near the end, or a burst too short to sample. The
                // burst is already over, so this protects every LATER one.
                if (swr_limit > 0.0f && swr >= swr_limit && power_w > 0.1f && !s_swr_tripped) {
                    ESP_LOGE(TAG, "SWR PROTECTION: post-burst %.2f:1 >= %.1f:1 limit "
                                  "- latching TX off", (double)swr, (double)swr_limit);
                    s_swr_trip_value = swr;
                    s_swr_tripped    = true;
                }
            }
        }
#endif

        tx_cmd_critical(t0, sim, "RX;");   // back to receive - must not be a single try

#if FT8_TX_SEND_LIVE
        if (!sim && power_w >= 0.0f && swr > 4.0f) {
            ESP_LOGW(TAG, "SWR protection trip (SWR=%.2f) — cycling TX/RX to clear latch",
                     (double)swr);
            /* ⚠ NOT band-guarded, and deliberately. This is reachable only
             * from inside a burst that already passed the guard a few seconds
             * ago, on the same dial and the same tone, and its whole job is
             * to clear a tripped SWR latch. A refusal here would leave the
             * radio latched - a worse outcome than the 150 ms it keys for.
             * Listed with this reason in tools/check_tx_guard.py. */
            cat_send_raw_cmd("TX;");
            vTaskDelay(pdMS_TO_TICKS(150));
            cat_send_raw_cmd("RX;");
            ESP_LOGI(TAG, "SWR latch clear cycle done");
        }
#endif

        if (!sim) cat_poll_release(CAT_HOLD_TX_BURST);

        s_last_complete = !aborted;
        ESP_LOGI(TAG, "TX burst %s%s: '%s' (%lld ms on-air)",
                 sim ? "[SIM] " : "", aborted ? "ABORTED" : "complete", req->display_text,
                 (long long)((esp_timer_get_time() - t0) / 1000));
    }

    lock();
    s_state = FT8_TX_IDLE;
    memset(&s_armed, 0, sizeof(s_armed));
    unlock();
    s_abort_requested = false;
}
