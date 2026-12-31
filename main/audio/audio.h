#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "kx3_port.h"

/**
 * @brief Initialize the audio subsystem.
 *
 * Phase 3.2: UAC host driver + stream open at 48 kHz / 2 ch / 24-bit
 *            (auto-discovered from device descriptors).
 * Phase 3.3: ring-buffered int16 stereo samples for downstream consumption.
 *
 * Must be called AFTER bsp_usb_host_start() has been invoked.
 */
esp_err_t audio_init(void);

/**
 * @brief Read decoded audio samples (interleaved int16 L/R) from the ring buffer.
 *
 * @param[out] dst              Destination buffer (host-allocated)
 * @param[in]  max_pairs        Max stereo pairs the caller can accept
 * @param[in]  timeout_ms       How long to wait if buffer is empty (0 = no wait)
 * @return Number of stereo pairs actually written into dst (may be 0)
 */
size_t audio_read_samples(int16_t *dst, size_t max_pairs, uint32_t timeout_ms);

/** @brief Stereo pairs currently buffered in the ring (latency indicator). */
size_t audio_ring_backlog_pairs(void);

/* Restricts the KX3 notch bank to its qualified 48 kHz/16-bit stereo source. */
bool audio_kx3_spur_compatible(void);
/* Push interleaved int16 I/Q pairs into the sample ring from a NON-USB source.
 * line_in.c uses this; the UAC path writes the ring directly. The two can
 * never run together - see rx_source_t - so there is one producer either way,
 * and everything downstream is unchanged. */
void audio_push_pairs(const int16_t *iq, size_t pairs);

/* #298: tell the audio layer the dial moved, so each sample can be attributed
 * to the frequency it was actually captured at. Called from ui_update_frequency
 * - every tune path already goes through there. */
void     audio_note_dial_hz(uint32_t hz);
/* The dial the most recently READ samples were captured under. */
uint32_t audio_dial_for_last_read(void);

/** @brief Running total of stereo pairs dropped on ring-full since boot. */
uint32_t audio_get_dropped_total(void);

// True while a UAC device is open (streaming or mid-setup). Read by the
// stale-QMX detector so it never replugs a connecting/connected device.
bool audio_uac_active(void);

/**
 * @brief Measured USB capture rate, averaged over five seconds.
 *
 * Returns zero until the first complete measurement window is available.
 * This is producer-side timing, independent of any downstream consumer.
 */
uint32_t audio_rx_source_rate_hz(void);

/** @brief True when the KX3 bridge's 48 kHz stereo playback interface is open. */
bool audio_tx_ready(void);
/* Exclusive use of the bridge playback endpoint for one producer. */
bool audio_tx_claim_playback(void);
void audio_tx_release_playback(void);

/* Supervised KX3 transmit calibration range. The bridge always boots at the
 * minimum. Tab5 applies its -18dB boot default; further changes are session-local.
 * On2026-10-18 the assembled PCB gave4ALC bars at MIC10,1W,SWR1.0 with this
 * level. Keep the full TX-level control in the KX3 Settings menu. */
#define KX3_TX_OUTPUT_MIN_DB (-37)
#define KX3_TX_OUTPUT_MAX_DB (-12)
int audio_tx_output_db(void);
esp_err_t audio_tx_set_output_db(int db);

/**
 * Queue interleaved 16-bit stereo PCM for the bridge DAC output.
 *
 * This only moves audio. It never keys the radio or sends CAT commands.
 * Callers must provide continuous 48 kHz stereo frames while active and must
 * explicitly send silence before ending a test or transmission.
 */
esp_err_t audio_tx_write_frames(const int16_t *stereo, size_t frames,
                                uint32_t timeout_ms);

/**
 * Start a 30-second 1 kHz, -1.2 dBFS stereo playback-path test.
 *
 * The test does not key the KX3. The radio TX-audio cable must remain
 * disconnected while the codec output is measured with a scope.
 */
bool audio_tx_test_start(void);
bool audio_tx_test_active(void);

#if KX3_PORT_TX_BENCH_ENABLED
/**
 * Start the bounded KX3 keyed hardware-acceptance test.
 *
 * Requires the radio already in DATA A mode, CAT and playback online, and no
 * other playback test active. It sends a 1 kHz, -1.2 dBFS stereo tone for
 * three seconds, with silence before RX; and a separate five-second CAT
 * watchdog. This is intentionally not the normal digital-mode TX engine.
 */
bool audio_tx_keyed_test_start(void);
bool audio_tx_keyed_test_active(void);
/** Same tone for 1..30 seconds; >3s uses a two-second renewable CAT watchdog. */
bool audio_tx_keyed_test_start_duration(uint32_t seconds);
/** Request early stop; the task queues silence and confirms RX before going idle. */
void audio_tx_keyed_test_stop(void);

typedef enum {
    AUDIO_TX_DIGITAL_FT8 = 0,
    AUDIO_TX_DIGITAL_FT4 = 1,
    AUDIO_TX_DIGITAL_WSPR = 2,
    AUDIO_TX_DIGITAL_JS8 = 3,
    AUDIO_TX_DIGITAL_JS8_FAST = 4,
    AUDIO_TX_DIGITAL_JS8_TURBO = 5,
    AUDIO_TX_DIGITAL_JS8_SLOW = 6,
} audio_tx_digital_protocol_t;

typedef struct {
    bool active;
    audio_tx_digital_protocol_t protocol;
    uint32_t total_frames;
    uint32_t frames_sent;
    uint32_t blocks_sent;
    uint32_t late_blocks;
    uint32_t max_late_us;
    uint32_t max_submit_gap_us;
    uint32_t peak_pending;
    uint32_t queue_empty;
    uint32_t write_errors;
    uint32_t watchdog_errors;
    bool rx_unconfirmed;  /* Last burst finished without positive CAT RX readback. */
} audio_tx_digital_stats_t;

/* Regular FT8/FT4/JS8 and RTTY use 10 ms blocks at 48 kHz. The calling
 * task owns playback and the context until the last transfer completes.
 * Check its own STOP and radio guards outside the USB driver locks. */
typedef struct {
    bool (*running)(const volatile void *context);
    const volatile void *context;
    audio_tx_digital_stats_t *stats;  /* optional for interactive RTTY */
} audio_tx_stream_t;

bool audio_tx_usb_wait(const audio_tx_stream_t *stream, bool expect_audio, bool drain);

static inline bool audio_tx_submits_transfer(unsigned blocks_sent)
{
    return blocks_sent % 4U == 3U;
}

static inline unsigned audio_tx_pad_blocks(unsigned blocks_sent)
{
    return (4U - blocks_sent % 4U) % 4U;
}

/* Submit the first 40 ms at +30 ms, prime two more immediately, then
 * settle into the 10 ms cadence with the fourth transfer at +80 ms. */
static inline unsigned audio_tx_pacing_ms(unsigned blocks_sent)
{
    if (blocks_sent >= 4 && blocks_sent < 12) return 0;
    return blocks_sent == 12 ? 20 : 10;
}

/* Bench waveform retained for hardware diagnostics. It sends the fixed, valid
 * message "CQ K1ABC FN20" through the same canonical continuous-phase GFSK
 * PCM backend used by the regular FT8/FT4 operator controls. */
bool audio_tx_digital_test_start(audio_tx_digital_protocol_t protocol);
bool audio_tx_digital_test_active(void);
void audio_tx_digital_test_stats(audio_tx_digital_stats_t *out);

/* Run one already-encoded, slot-scheduled FT8/FT4/WSPR/JS8 message synchronously over
 * the KX3 USB playback interface.  This is the normal transmitter backend;
 * callers retain ownership of QSO sequencing and slot selection. */
bool audio_tx_digital_run(audio_tx_digital_protocol_t protocol,
                          const uint8_t *tones, size_t tone_count,
                          float base_hz, const volatile bool *cancel);
void audio_tx_digital_abort(void);
#endif

/**
 * @brief Request a soft audio reset on the next live sample batch.
 *
 * Sets the same flag the UAC stream-restart path sets, causing
 * ui_flat_mode_reset() to fire when the next non-empty audio poll
 * arrives.  Safe to call from any task.
 */
void audio_request_reset(void);

/* QDX TX monitor (Mark Hammond N8MH, 2026-11-19). A keyed QDX sends exact
 * zeros on its receive stream. start() is called at a QDX key-down, and
 * stop_log() at key-up logs what share of the receive pairs were exact zeros
 * while keyed: under 99 % means the QDX was not solidly keyed for part of the
 * burst. Diagnostic only; it changes nothing. */
void audio_tx_monitor_start(void);
void audio_tx_monitor_stop_log(const char *what);

// Drop any partial 6-byte I/Q frame held from a previous UAC session. Called
// when a session starts or ends - a new stream begins on a frame boundary, and
// carrying a fragment across would misalign the interleave from the first
// sample. See the s_carry notes in audio.c.
void audio_reset_frame_alignment(void);

// Stop and close the USB audio stream deliberately, on our way out - see
// util/usb_shutdown.h. Sets the streaming interface back to alt 0, which is how
// the radio is told to stop producing isochronous audio. Safe with nothing open.
void audio_usb_shutdown(void);
