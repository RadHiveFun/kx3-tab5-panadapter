#pragma once
/* RTTY page - R006 (TODO-RTTY.md, docs/rtty-feasibility.md "R006 design").
 *
 * Same grid as the CW page: the panadapter spectrum and waterfall stay live
 * underneath, a 320 px pane on the left (CW_PANE_W - the spectrum mapping in
 * ui.c already narrows to it for any page with a left pane), and a 6-row
 * decoded-text area over the bottom of the waterfall, above the band-plan
 * strip. The pane carries the TX buttons (R010).
 *
 * Showing the page turns the decoder (rtty_rx) on; hiding it turns it off. */

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

void      rtty_screen_view_init(lv_obj_t *parent);
/* The dial the panadapter gets back after SSTV, WeFax or NAVTEX. Call before
 * _show(); 0 = the radio's last answer. */
void      rtty_screen_view_set_return_dial(uint32_t hz);
void      rtty_screen_view_show(void);
void      rtty_screen_view_hide(void);
/* F06: after psk31_mode_select(). LVGL thread. */
void      rtty_screen_view_variant_changed(void);
lv_obj_t *rtty_screen_view_get_container(void);
/* R030: screen y of the decoded-text box top. The log dialog stops its scrim
 * there, so the text stays tappable while it is open. */
int rtty_screen_view_text_top_y(void);
int rtty_screen_view_text_bottom_y(void);   /* ...and its bottom */

/* The waterfall area left visible by the pane and the text box (2 rects), for
 * ui.c's carpet shift; false while the page is not shown. See the CW page's
 * cw_screen_view_carpet_visible() for why. */
bool      rtty_screen_view_carpet_visible(lv_area_t a[2]);

/* A waterfall selection sets the decoder centre. KX3 keeps the dial fixed.
 * QMX moves the dial to place the selection at 1500 Hz audio. */
#define RTTY_TAP_AUDIO_HZ 1500
#define RTTY_TUNE_MIN_HZ  100000   /* below this a tap/keypad value is refused */
const char *rtty_screen_view_tap_hz(uint32_t tapped_hz);

/* MARK offset for spots, legacy clients and the QMX header. */
int       rtty_screen_view_mark_offset_hz(void);

/* The dial moved (knob, keypad, band, spot - any path). On the RTTY page the
 * decoder restarts, so AFC and acquisition search afresh round the lines, the
 * same as after a tap. No-op on other pages and while keyed. Any task. */
void      rtty_screen_view_dial_moved(void);

/* Explicit MARK tuning (spots and the QMX keypad) can move the radio dial. */
const char *rtty_screen_view_tune_mark_hz(uint32_t mark_hz);

/* The spectrum was slid by the pan gesture. Re-places the two tone markers
 * against the live drag offset, because they are LVGL objects over the page
 * container rather than pixels in the spectrum canvas, which rides along by
 * itself. No-op off the RTTY page. LVGL task only. */
void      rtty_screen_view_pan_moved(void);
