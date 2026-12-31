#pragma once
/* QDX USB audio OUT: the FT8 transmit tones (QDX FT8 TX, 2026-11-18).
 *
 * The recipe is Mini-FT8's (github.com/wcheng95/Mini-FT8 by AG6AQ and
 * N6HAN, MIT licence - the notice is in docs/qdx-port.md, "Licence and
 * credits"; proven on air
 * with a QDX): the QDX's playback interface (iface 4, alt 1, 48 kHz, 24-bit
 * stereo) is opened and claimed at enumeration with
 * FLAG_STREAM_SUSPEND_AFTER_START, because the driver's aligned transfer
 * buffers cannot be allocated later on a fragmented heap. A transmission only
 * resumes it, writes continuous-phase FSK tones and suspends it again.
 *
 * This module never keys the radio. CAT TX;/RX; and the band guard are the
 * caller's (ft8_tx.c, through cat_qdx_key_down() in cat.c). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "usb/uac_host.h"

#define QDX_USB_TX_STREAMING_ENABLED 1
#define QDX_USB_TX_RATE_HZ 48000u
/* The QDX playback interface, from its USB descriptors. */
#define QDX_USB_TX_PLAYBACK_IFACE 4u
#define QDX_USB_TX_PLAYBACK_ALT 1u
#define QDX_USB_TX_PLAYBACK_EP_OUT 0x03u /* report only; not runtime-validated */
#define QDX_USB_TX_BITS 24u
#define QDX_USB_TX_CHANNELS 2u

/* Called by the descriptor probe on audio_task: remember a compatible alt. */
void qdx_usb_tx_note_alt(uint8_t addr, uint8_t iface, uint8_t alt_no,
                         const uac_host_dev_alt_param_t *alt);
/* audio_task, after the probe has closed its own handle: open and claim the
 * playback interface, suspended. Logs and leaves TX unavailable on failure. */
void qdx_usb_tx_prepare(void);
/* audio_task, on disconnect / shutdown: stop and close the playback handle. */
void qdx_usb_tx_invalidate(void);

/* True when a QDX playback interface is open and ready to carry tones. */
bool qdx_usb_tx_ready(void);

/* Tone level, percent of 24-bit full scale (5..100, default 100). Takes
 * effect at the next frame. Runtime A/B for the QDX output-power hunt. */
void qdx_usb_tx_set_level_pct(int pct);
int  qdx_usb_tx_level_pct(void);
/* The QDX's playback volume control, 0..100 (default 100; -1 = do not set).
 * Applied before each frame. */
void qdx_usb_tx_set_volume_pct(int pct);
int  qdx_usb_tx_volume_pct(void);

/* Play one FSK frame, blocking, from the calling (TX) task.
 *   tones[n]         tone index per symbol (0..7 for FT8)
 *   base_hz          audio frequency of tone 0
 *   spacing_hz       tone spacing (6.25 Hz for FT8)
 *   samples_per_sym  at 48 kHz (7680 for FT8's 160 ms)
 *   abort_flag       polled every block; true stops early
 * Symbol timing comes from the sample count, not from timers. Returns the
 * number of symbols fully sent; *out_err gets the first write error. */
int qdx_usb_tx_play_fsk(const uint8_t *tones, int n, float base_hz,
                        float spacing_hz, uint32_t samples_per_sym,
                        volatile bool *abort_flag, esp_err_t *out_err);

/* Play a stream of tone segments, blocking, from the calling TX task (RTTY,
 * 2026-11-20). Each segment is one frequency for an exact
 * number of 48 kHz samples; hz <= 0 is silence. Phase is continuous across
 * segments, so FSK has no clicks. next() is called on this task whenever
 * the current segment ends; it returns false when the stream is over (a
 * block of silence then flushes the ring). It must not block.
 *   max_ms      hard stop: the stream is cut this long after it starts
 *               (plus the same 700 ms slack play_fsk allows)
 *   abort_flag  polled every block (6 ms); true stops early
 * Returns the samples played; *out_err gets the first write error. Keys
 * nothing: TX;/RX; and the band guard are the caller's. */
/* ramp: samples of raised-cosine amplitude at EACH end of a tone segment,
 * 0 = hard on/off (FSK - RTTY leaves it 0). Capped at half the segment.
 * Added 2026-11-25 for QDX CW key clicks; whether the QDX passes the audio
 * amplitude to its RF at all is what the test build is for. */
typedef struct { float hz; uint32_t samples; uint32_t ramp; } qdx_tx_seg_t;
typedef bool (*qdx_tx_seg_fn)(void *ctx, qdx_tx_seg_t *seg);
uint64_t qdx_usb_tx_play_segments(qdx_tx_seg_fn next, void *ctx, uint32_t max_ms,
                                  volatile bool *abort_flag, esp_err_t *out_err);
