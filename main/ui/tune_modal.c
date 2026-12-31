// Antenna Tune modal - full-screen overlay for QMX SWR Tune mode (MD8;,
// 1_04+ firmware only). Moved out of the settings drawer (2026-07-04) into
// its own window: a big live SWR/power readout, the Start/Stop Tune toggle,
// and a red Cancel that also safely exits an active tune before closing -
// this keys the radio for real, so it gets the same "can't dismiss without
// stopping the transmission" treatment as the rest of this file's safety
// logic. See docs/qmx-1_04-cat-comparison.md for the CAT-level design.

#include "tune_modal.h"
#include "swr_sweep.h"
#include "swr_sweep_view.h"
#include "ui_theme.h"
#include "ui.h"
#include "cat.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <string.h>
#include <stdio.h>
#include "tx_band_guard.h"   // T48: refuse to key outside the region's allocation
#include "tune_carrier.h"    // newer QMX firmware: MD8; gives no RF
#include "ft8_tx.h"          // QDX Tune: ft8_tx_qdx_tune_*

static const char *TAG = "tune_modal";

#define TUNE_TIMEOUT_MS 60000  // auto-exit if nobody stops Tune manually - don't leave the radio keyed indefinitely

static lv_obj_t   *s_modal      = NULL;
static lv_obj_t   *s_panel      = NULL;
static lv_obj_t   *s_status_lbl = NULL;   // big live SWR/power readout
static lv_obj_t   *s_action_btn = NULL;
static lv_obj_t   *s_action_lbl = NULL;
static lv_timer_t *s_timer      = NULL;   // live SWR/timeout poll while active
static bool        s_active     = false; // ground truth for "are we in a Tune session" -
                                          // NOT derived from the QMX's own MD; echo. Field-
                                          // tested 2026-07-03: the QMX kept echoing the
                                          // PRE-Tune mode digit via MD; the entire time it
                                          // was genuinely transmitting a tune carrier, so
                                          // trusting that echo as ground truth silently
                                          // detached our UI from an actually-still-
                                          // transmitting radio. This flag is set/cleared
                                          // only by our own button/timeout/Cancel logic.
static bool        s_carrier    = false; // this session is tune_carrier.c's, not MD8;
static char        s_prior_mode[8] = "USB";  // mode to restore to on exit
static uint32_t    s_enter_ms   = 0;         // esp_timer_get_time()/1000 at entry, for the timeout

static void status_reset_label(void)
{
    /* A QDX reports neither SWR nor power, so its idle line must not promise
     * them (Mark N8MH, build 7, 2026-11-25). 48 pt in a 620 px panel holds
     * about 23 characters - the running line is "QDX Tune: 1500 Hz   15s". */
    if (s_status_lbl) lv_label_set_text(s_status_lbl,
                                        cat_is_qdx() ? "QDX Tune: 1500 Hz"
                                                     : "SWR --    -- W");
}

// Stops the Tune session's UI/poll state. Does NOT send any CAT command -
// callers that need the radio to actually exit Tune must cat_request_mode()
// the prior mode themselves before calling this (see action_btn_cb/
// cancel_btn_cb/status_timer_cb below).
static void do_stop(const char *toast_msg)
{
    s_active = false;
    if (s_timer) { lv_timer_delete(s_timer); s_timer = NULL; }
    if (s_action_lbl) lv_label_set_text(s_action_lbl, "Start Tune");
    if (s_action_btn) lv_obj_set_style_bg_color(s_action_btn, lv_color_hex(UI_COLOR_PRIMARY), 0);
    status_reset_label();
    cat_tune_poll_set_active(false);
    if (toast_msg) ui_toast(toast_msg);
}

static void status_timer_cb(lv_timer_t *t)
{
    (void)t;
    /* QDX Tune: the tone task times itself out and ends on Stop; this only
     * shows the countdown and notices the end. A QDX has no PC;/SW;. */
    if (cat_is_qdx()) {
        if (!ft8_tx_qdx_tune_active()) {
            do_stop(NULL);
            return;
        }
        if (s_status_lbl) {
            char buf[64];
            snprintf(buf, sizeof(buf), "QDX Tune: 1500 Hz   %ds", ft8_tx_qdx_tune_left_s());
            lv_label_set_text(s_status_lbl, buf);
        }
        return;
    }
    if (s_carrier) {
        /* It times itself out, and reports why when it ends by itself. */
        if (!tune_carrier_tuning()) { do_stop(NULL); return; }
        if (!s_status_lbl) return;
        if (tune_carrier_state() != TUNE_CAR_KEYED) {
            lv_label_set_text(s_status_lbl, "Preparing...");
            return;
        }
        float cpw = -1.0f, cswr = -1.0f;
        cat_pwr_swr_async_read(&cpw, &cswr);
        char buf[64];
        if (cswr >= 1.0f)
            snprintf(buf, sizeof(buf), "SWR %.2f   %.1f W   %ds", (double)cswr,
                     (double)(cpw >= 0.0f ? cpw : 0.0f), tune_carrier_left_s());
        else
            snprintf(buf, sizeof(buf), "Tuning...   %ds", tune_carrier_left_s());
        lv_label_set_text(s_status_lbl, buf);
        return;
    }
    // No radio-side auto-exit detection: the QMX's MD; Get never actually
    // echoes mode digit 8 back (see s_active's comment above), so there is
    // no reliable CAT-only signal for "the radio left Tune on its own".
    // The safety timeout below is the only automatic exit.
    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    if (now_ms - s_enter_ms > TUNE_TIMEOUT_MS) {
        cat_request_mode(s_prior_mode);
        do_stop(LV_SYMBOL_WARNING " Tune timed out - exited automatically");
        return;
    }
    float pw = -1.0f, swr = -1.0f;
    cat_pwr_swr_async_read(&pw, &swr);
    if (s_status_lbl) {
        /* The seconds left on the safety stop, on BOTH screens. The web UI's
         * panel has carried this since it was built; this one did not, and the
         * operator noticed at once - the readout going still is otherwise
         * indistinguishable from a frozen display, and the radio is keyed the
         * whole time. Two screens, one rule. */
        uint32_t left_ms = (now_ms - s_enter_ms < TUNE_TIMEOUT_MS)
                         ? (TUNE_TIMEOUT_MS - (now_ms - s_enter_ms)) : 0;
        unsigned left_s  = (left_ms + 999) / 1000;
        char buf[64];
        if (swr >= 0.0f) {
            snprintf(buf, sizeof(buf), "SWR %.2f   %.1f W   %us", (double)swr,
                     (double)(pw >= 0.0f ? pw : 0.0f), left_s);
        } else {
            snprintf(buf, sizeof(buf), "Tuning...   %us", left_s);
        }
        lv_label_set_text(s_status_lbl, buf);
    }
}

static void action_btn_cb(lv_event_t *e)
{
    (void)e;
    /* QDX (Mark Hammond N8MH, 2026-11-18): Tune is one steady 1500 Hz tone
     * through the QDX transmit path (Q9 0, true dial, model bands, band
     * guard, TX;, USB audio). It is not MD8: a QDX has no tune mode. The band
     * checks run in ft8_tx_qdx_tune_start() and again at key-down in
     * cat_qdx_key_down(). */
    if (cat_is_qdx()) {
        if (s_active) {
            ft8_tx_qdx_tune_stop();
            do_stop(NULL);
            return;
        }
        char err[96];
        if (!ft8_tx_qdx_tune_start(err, sizeof err)) {
            ui_toast_alert_ms(err[0] ? err : "QDX Tune could not start", 8000);
            return;
        }
        s_active = true;
        s_enter_ms = (uint32_t)(esp_timer_get_time() / 1000);
        if (s_action_lbl) lv_label_set_text(s_action_lbl, "Stop Tune");
        if (s_action_btn) lv_obj_set_style_bg_color(s_action_btn, lv_color_hex(0xB03020), 0);
        if (!s_timer) s_timer = lv_timer_create(status_timer_cb, 500, NULL);
        return;
    }
    if (s_active) {
        if (s_carrier) tune_carrier_stop();
        else cat_request_mode(s_prior_mode);
        do_stop(NULL);  // status label + button already show the exit; no toast
        return;
    }
    if (swr_sweep_running()) { ui_toast("An SWR sweep is running"); return; }
    // Tune keys a steady carrier. Not while the operator has released the radio
    // to its own menu - the mode write would land in whatever they are doing.
    if (cat_user_pause_active()) {
        ui_toast("Radio released - take it back before tuning");
        return;
    }
    /* ⛔ BAND GUARD (T48). Tune keys a CARRIER, and in MD8 the emitted RF is
     * the dial itself - no audio offset, unlike the digital modes. Checked
     * before the mode write, not after: once the radio is in MD8 it is already
     * transmitting. */
    {
        char gerr[160];
        uint32_t d = cat_get_frequency() + (tune_carrier_needed() ? TUNE_CARRIER_TONE_HZ : 0);
        if (!tx_band_guard_allows(d, d, "Antenna Tune", gerr, sizeof gerr)) {
            ui_toast_alert_ms(gerr, 15000);
            return;
        }
    }
    s_carrier = tune_carrier_needed();
    if (s_carrier) {
        char cerr[160];
        if (!tune_carrier_start("Antenna Tune", cat_get_frequency(), true, TUNE_TIMEOUT_MS,
                                cerr, sizeof cerr)) {
            ui_toast_alert_ms(cerr, 8000);
            return;
        }
        s_active = true;
        if (s_status_lbl) lv_label_set_text(s_status_lbl, "Preparing...");
        if (s_action_lbl) lv_label_set_text(s_action_lbl, "Stop Tune");
        if (s_action_btn) lv_obj_set_style_bg_color(s_action_btn, lv_color_hex(0xB03020), 0);
        if (!s_timer) s_timer = lv_timer_create(status_timer_cb, 250, NULL);
        return;
    }
    const char *cur = cat_get_mode_str();
    strncpy(s_prior_mode, (cur && cur[0]) ? cur : "USB", sizeof(s_prior_mode) - 1);
    s_prior_mode[sizeof(s_prior_mode) - 1] = '\0';
    s_enter_ms = (uint32_t)(esp_timer_get_time() / 1000);
    s_active = true;
    cat_request_mode("TUNE");
    cat_tune_poll_set_active(true);
    if (s_action_lbl) lv_label_set_text(s_action_lbl, "Stop Tune");
    if (s_action_btn) lv_obj_set_style_bg_color(s_action_btn, lv_color_hex(0xB03020), 0);
    // No toast: the red "Stop Tune" button + the on-screen warning line +
    // the live SWR/power readout already make "transmitting" unmistakable.
    if (!s_timer) s_timer = lv_timer_create(status_timer_cb, 500, NULL);
}

// Cancel always leaves the radio in a known-safe (not transmitting) state
// before closing - never just hides the window out from under an active
// tune with no way back to the Stop button.
static void cancel_btn_cb(lv_event_t *e)
{
    (void)e;
    if (s_active && cat_is_qdx()) {
        ft8_tx_qdx_tune_stop();
        do_stop(NULL);
    } else if (s_active) {
        if (s_carrier) tune_carrier_stop();
        else cat_request_mode(s_prior_mode);
        do_stop(NULL);  // no toast - the window is closing anyway
    }
    if (s_modal) lv_obj_add_flag(s_modal, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t *s_sweep_btn;

static void sweep_btn_cb(lv_event_t *e)
{
    /* A QDX reports no SWR (swr_sweep.c refuses it too). */
    if (cat_is_qdx()) { ui_toast("SWR sweep is not available on a QDX"); return; }
    cancel_btn_cb(e);   /* stops a running tune first, then hides this window */
    swr_sweep_view_show();
}

static void modal_build(void)
{
    if (s_modal) return;
    lv_obj_t *scr = lv_screen_active();

    s_modal = lv_obj_create(scr);
    lv_obj_set_size(s_modal, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_modal, 0, 0);
    lv_obj_set_style_bg_color(s_modal, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_modal, UI_OPA_MODAL_SCRIM, 0);
    lv_obj_set_style_border_width(s_modal, 0, 0);
    lv_obj_set_style_radius(s_modal, 0, 0);
    lv_obj_set_style_pad_all(s_modal, 0, 0);
    lv_obj_clear_flag(s_modal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_modal, LV_OBJ_FLAG_HIDDEN);

    s_panel = lv_obj_create(s_modal);
    lv_obj_set_size(s_panel, 620, 460);
    lv_obj_align(s_panel, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(s_panel, lv_color_hex(0x1c2128), 0);
    lv_obj_set_style_bg_opa(s_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_panel, lv_color_hex(0x555555), 0);
    lv_obj_set_style_border_width(s_panel, 2, 0);
    lv_obj_set_style_radius(s_panel, 10, 0);
    lv_obj_set_style_pad_all(s_panel, 24, 0);
    lv_obj_clear_flag(s_panel, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(s_panel);
    lv_label_set_text(title, "Antenna Tune");
    lv_obj_set_style_text_color(title, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_48, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 0);

    lv_obj_t *warn = lv_label_create(s_panel);
    lv_label_set_text(warn, LV_SYMBOL_WARNING " Transmits a tune carrier while active");
    lv_obj_set_style_text_color(warn, lv_color_hex(0xFFA040), 0);
    lv_obj_set_style_text_font(warn, &lv_font_montserrat_24, 0);
    lv_obj_align(warn, LV_ALIGN_TOP_MID, 0, 64);

    s_status_lbl = lv_label_create(s_panel);
    lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(s_status_lbl, &lv_font_montserrat_48, 0);
    lv_obj_align(s_status_lbl, LV_ALIGN_TOP_MID, 0, 130);
    status_reset_label();

    s_action_btn = lv_btn_create(s_panel);
    lv_obj_set_size(s_action_btn, 320, 80);
    lv_obj_align(s_action_btn, LV_ALIGN_TOP_MID, 0, 210);
    lv_obj_set_style_bg_color(s_action_btn, lv_color_hex(UI_COLOR_PRIMARY), 0);
    lv_obj_set_style_radius(s_action_btn, 8, 0);
    lv_obj_add_event_cb(s_action_btn, action_btn_cb, LV_EVENT_CLICKED, NULL);
    s_action_lbl = lv_label_create(s_action_btn);
    lv_label_set_text(s_action_lbl, "Start Tune");
    lv_obj_set_style_text_color(s_action_lbl, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(s_action_lbl, &lv_font_montserrat_28, 0);
    lv_obj_center(s_action_lbl);

    // SWR graph (F47). Its own window; this one steps aside.
    lv_obj_t *sweep_btn = s_sweep_btn = lv_btn_create(s_panel);
    lv_obj_set_size(sweep_btn, 240, 72);
    lv_obj_align(sweep_btn, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_bg_color(sweep_btn, lv_color_hex(UI_COLOR_SURFACE_RAISED), 0);
    lv_obj_set_style_border_color(sweep_btn, lv_color_hex(UI_COLOR_BORDER), 0);
    lv_obj_set_style_border_width(sweep_btn, 2, 0);
    lv_obj_set_style_radius(sweep_btn, 8, 0);
    lv_obj_add_event_cb(sweep_btn, sweep_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *sweep_lbl = lv_label_create(sweep_btn);
    lv_label_set_text(sweep_lbl, "SWR sweep");
    lv_obj_set_style_text_color(sweep_lbl, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(sweep_lbl, &lv_font_montserrat_24, 0);
    lv_obj_center(sweep_lbl);

    // Red Cancel - bottom, matching the rest of this app's destructive/dismiss
    // button styling (wifi_config.c, ft8_tx_modal.c, etc.)
    lv_obj_t *cancel_btn = lv_btn_create(s_panel);
    lv_obj_set_size(cancel_btn, 240, 72);
    lv_obj_align(cancel_btn, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_set_style_bg_color(cancel_btn, lv_color_hex(0x962020), 0);
    lv_obj_set_style_border_color(cancel_btn, lv_color_hex(0xc04040), 0);
    lv_obj_set_style_border_width(cancel_btn, 2, 0);
    lv_obj_set_style_radius(cancel_btn, 8, 0);
    lv_obj_add_event_cb(cancel_btn, cancel_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cancel_lbl = lv_label_create(cancel_btn);
    lv_label_set_text(cancel_lbl, "Cancel");
    lv_obj_set_style_text_color(cancel_lbl, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(cancel_lbl, &lv_font_montserrat_24, 0);
    lv_obj_center(cancel_lbl);

    // Esc only, deliberately no Enter: this modal keys a carrier, and the
    // key worth having on a keyboard is the one that STOPS it. Nothing here
    // should be startable by a stray keypress.
    ui_kbd_set_buttons(NULL, cancel_btn);

    ESP_LOGI(TAG, "Tune modal built");
}

void tune_modal_init(void)
{
    modal_build();
}

void tune_modal_show(void)
{
    modal_build();  // no-op if already built (idempotent via s_modal guard)
    /* The idle line names the radio, but modal_build() runs at boot, before
     * any radio is identified, so a QDX saw the QMX's "SWR -- -- W" (Mark
     * N8MH, build 14). Set it again on every open while idle. */
    if (!s_active) status_reset_label();
    lv_obj_set_style_opa(s_sweep_btn, cat_is_qdx() ? LV_OPA_40 : LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_modal);
    ESP_LOGI(TAG, "Tune modal shown");
}
