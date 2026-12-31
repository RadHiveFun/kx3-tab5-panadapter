/* QDX CW transmit (2026-11-20). A QMX keys CW with its own keyer (CAT KY);
 * a QDX has no KY, but it transmits whatever single tone it is given over
 * USB audio. So on a QDX the Tab5 is the keyer: the CW page's text is turned
 * into Morse here, as a tone at the CW pitch for each element and silence
 * between them, and played through qdx_usb_tx_play_segments().
 *
 * RF lands on the dial: the QDX is set to (dial - pitch) and given a tone at
 * the pitch - the same pitch the Tab5's CW receive uses, so you transmit
 * where you hear the station.
 *
 * Proven by ear on an IC-7300 in Mark N8MH's port (2026-11-20), after the
 * whole-sample tone period removed a warble. The QDX rebuilds RF from the
 * tone's zero crossings, so the RF edges are the QDX's own: MEASURED on
 * build 9 (2026-11-26, IC-7300 wide filter, 4 CQs): a 5 ms audio ramp gave
 * the same 1.4 ms RF rise and the same off-tone edge energy (+11 dB) as
 * hard keying, and only made elements 4 ms shorter. The QDX keys from its
 * tone detector (firmware 1.06:
 * "more aggressive timeout for lack of audio to stop TX").
 *
 * ⛔ KEYS THE RADIO. cat_qdx_key_down() checks the QDX model's bands and the
 * band guard on the emitted RF before TX;. Every send is a human press on
 * the CW page; leaving the page cancels (cat_cw_poll_set_active). */
#pragma once
#include <stdbool.h>

#define QDX_CW_TX_MAX_S     120    /* hard key-down limit per transmission */
#define QDX_CW_TX_HANG_MS   1000   /* stay keyed this long for type-ahead */
#define QDX_CW_TX_WPM_DEF   20     /* when no speed was set */
/* Shape (2026-11-25, from Mark N8MH's IC-7300 recording of build 8):
 * weight = ms added to each element and taken from the next gap (measured
 * 7-11 ms short; build 9 with +10: dits 59 ms, dahs 179-182 ms at 20 WPM);
 * ramp = raised-cosine edge in the AUDIO. The ramp has NO effect on the QDX's
 * RF (see above), so it is 0; kept only for a radio that follows amplitude.
 * Both set at run time, not saved:
 *   {"action":"qdx_cw_shape","weight_ms":10,"ramp_ms":0} */
#define QDX_CW_TX_WEIGHT_MS_DEF 10
#define QDX_CW_TX_RAMP_MS_DEF   0

/* Append text; starts a transmission when idle. False when refused (queue
 * full, or the QDX cannot transmit) - the whole text, never half. */
bool qdx_cw_tx_push(const char *text);
/* Drop the queue and stop the element being sent. Returns chars dropped. */
int  qdx_cw_tx_cancel(void);
int  qdx_cw_tx_queued(void);     /* chars waiting, not yet keyed */
bool qdx_cw_tx_keyed(void);
/* Keyer speed for the QDX (the QMX's lives in the radio, KS). */
void qdx_cw_tx_set_wpm(int wpm);
int  qdx_cw_tx_wpm(void);
void qdx_cw_tx_set_shape(int weight_ms, int ramp_ms);   /* clamped 0-30, 0-10 */
int  qdx_cw_tx_weight_ms(void);
int  qdx_cw_tx_ramp_ms(void);
