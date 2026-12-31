#pragma once
/* QDX CW receive decoder - the firmware side of cw_rx_core.c.
 *
 * The QMX decodes CW in the radio and the CW page reads it over CAT (TB;,
 * cw_decode.c). A QDX has no decoder, so on a QDX the Tab5 decodes the CW
 * itself from the I/Q it already receives and feeds the text into the SAME
 * line model (cw_decode_feed_text) - the CW page, the web page and the microSD
 * transcript need no change.
 *
 * Runs inside rx_audio_task (core 1), like the RTTY decoder, with its own
 * front end on the raw 48 kHz I/Q: mix the CW pitch to 0 Hz, decimate to
 * 6 kHz, hand to cw_rx_core. ONLY on a QDX and ONLY while the CW page is up
 * (operator, 2026-11-21: "CW page only is fine"). Paused while the QDX is
 * keyed and for a moment after, so our own transmission is not decoded.
 * RX only: nothing here can key. */

#include <stdbool.h>
#include <stdint.h>

/* Should the decoder run now? (QDX connected and the CW page visible.) */
bool cw_rx_wanted(void);

/* Feed one block of raw interleaved I/Q at DSP_SAMPLE_RATE_HZ. rx_audio_task
 * only. pairs <= DSP_FFT_SIZE. */
void cw_rx_fe_run(const int16_t *iq, int pairs);

/* Live readings for the log / API: speed, squelch measure (dB), AFC (Hz),
 * squelch open. False if the decoder has not run. */
bool cw_rx_status(int *wpm, float *snr_db, float *afc_hz, bool *open);
