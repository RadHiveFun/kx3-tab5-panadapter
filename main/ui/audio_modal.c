/* The audio window - see audio_modal.h. Fonts are big on purpose (Sam W7STF). */
#include "audio_modal.h"
#include "ui_theme.h"
#include "ui.h"
#include "audio/rx_audio.h"
#include "audio/line_in.h"
#include "cat/cat.h"
#include "feat/rx_rec.h"
#include "ui/voice_view.h"
#include "storage/settings.h"
#include "display/display.h"
#include "util/psram_task.h"
#include "esp_attr.h"
#include "esp_system.h"
#include "esp_log.h"
#include "lvgl.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "audio_modal";

#define PANEL_W    1160
#define PANEL_H    696
#define PAD        20
#define CONTENT_W  (PANEL_W - 2 * PAD - 4)
#define BODY_Y     88
#define BODY_H     564
#define TAB_N      3

static lv_obj_t *s_modal;
static lv_obj_t *s_body[TAB_N];
static lv_obj_t *s_tab_btn[TAB_N];
static int       s_tab;

/* Listen */
static lv_obj_t *s_sw_audio, *s_sw_hpmute, *s_note;
static lv_obj_t *s_sld_vol, *s_lbl_vol, *s_sld_af, *s_lbl_af, *s_sld_rf, *s_lbl_rf, *s_lbl_rf_sub;
static lv_obj_t *s_btn_mute, *s_lbl_mute, *s_btn_rec, *s_lbl_rec, *s_lbl_agc;
/* Sound */
static lv_obj_t *s_sld_gain, *s_lbl_gain, *s_sld_attack, *s_lbl_attack;
static lv_obj_t *s_sld_release, *s_lbl_release, *s_lbl_off, *s_sw_bin, *s_sound_note;
static lv_obj_t *s_sld_width, *s_lbl_width, *s_sld_blend, *s_lbl_blend, *s_sld_ovlp, *s_lbl_ovlp;
/* Input */
static lv_obj_t *s_dd_src, *s_lbl_src_note, *s_sld_lin, *s_lbl_lin, *s_bar, *s_lbl_level;
static lv_obj_t *s_btn_save;
static rx_source_t s_src_pending;

static lv_timer_t *s_level_timer;
static lv_timer_t *s_resolve_timer;
static int         s_resolve_ticks;

typedef struct {
    const char *cap;
    uint8_t     attack_ms;   /* ignored when off */
    uint16_t    release_ms;  /* ignored when off */
    bool        off;
    bool        hang;        /* CW only, see agc_layout() */
} agc_preset_t;
static const agc_preset_t AGC_PRESETS[] = {
    { "Fast", 1,  30, false, false },
    { "Med",  3, 150, false, false },
    { "Slow", 5, 400, false, false },
    { "Off",  0,   0, true,  false },
    /* Fast attack, the gain HELD through the gaps of a word, then a fast
     * let-go (rx_audio.c AGC_HANG_S). Outside CW it behaves as Slow. */
    { "Hang", 1, 400, false, true  },
};
#define AGC_N    5
#define AGC_SLOW 2
#define AGC_OFF  3
#define AGC_HANG 4
static lv_obj_t *s_btn_agc[AGC_N];

/* ---- building blocks ------------------------------------------------------ */

static lv_obj_t *make_label(lv_obj_t *p, const char *text, const lv_font_t *font,
                            uint32_t col, int x, int y)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

static lv_obj_t *make_btn(lv_obj_t *p, const char *text, int w, int h, int x, int y,
                          lv_event_cb_t cb, void *ud, lv_obj_t **lbl_out)
{
    lv_obj_t *b = lv_button_create(p);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, 8, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x3a4149), 0);
    lv_obj_set_style_border_color(b, lv_color_hex(0x5a6169), 0);
    lv_obj_set_style_border_width(b, 2, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    lv_obj_center(l);
    if (lbl_out) *lbl_out = l;
    return b;
}

static void btn_colour(lv_obj_t *b, uint32_t bg, uint32_t border)
{
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_border_color(b, lv_color_hex(border), 0);
}

static lv_obj_t *make_slider(lv_obj_t *p, int x, int y, int w, int min, int max,
                             lv_event_cb_t cb)
{
    lv_obj_t *s = lv_slider_create(p);
    lv_obj_set_size(s, w, 30);
    lv_obj_set_pos(s, x, y);
    lv_slider_set_range(s, min, max);
    lv_obj_set_ext_click_area(s, 20);
    lv_obj_add_event_cb(s, cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s, cb, LV_EVENT_RELEASED, NULL);
    return s;
}

static lv_obj_t *make_switch(lv_obj_t *p, int x, int y, lv_event_cb_t cb)
{
    lv_obj_t *sw = lv_switch_create(p);
    lv_obj_set_size(sw, 96, 52);
    lv_obj_set_pos(sw, x, y);
    lv_obj_set_style_bg_color(sw, lv_color_hex(0x33475c), LV_PART_MAIN);
    lv_obj_set_style_bg_color(sw, lv_color_hex(0x2e9e5b), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_ext_click_area(sw, 14);
    lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);
    return sw;
}

static void set_checked(lv_obj_t *o, bool on)
{
    if (on) lv_obj_add_state(o, LV_STATE_CHECKED);
    else    lv_obj_clear_state(o, LV_STATE_CHECKED);
}

static lv_obj_t *s_btn_voice;

/* A disabled control must LOOK disabled: the theme does not dim these. */
static void set_live(lv_obj_t *o, bool on)
{
    if (on) lv_obj_clear_state(o, LV_STATE_DISABLED);
    else    lv_obj_add_state(o, LV_STATE_DISABLED);
    const lv_opa_t opa = on ? LV_OPA_COVER : LV_OPA_40;
    lv_obj_set_style_opa(o, opa, LV_PART_MAIN);
    if (lv_obj_check_type(o, &lv_slider_class) || lv_obj_check_type(o, &lv_switch_class)) {
        lv_obj_set_style_opa(o, opa, LV_PART_INDICATOR);
        lv_obj_set_style_opa(o, opa, LV_PART_KNOB);
    }
}

/* ---- Listen --------------------------------------------------------------- */

static bool mode_is_cw(void)
{
    const char *m = ui_get_mode_str();
    return m && strstr(m, "CW") != NULL;
}

/* Hang is offered only in CW: elsewhere it does nothing Slow does not. */
static void agc_layout(void)
{
    const int n = mode_is_cw() ? AGC_N : AGC_N - 1;
    const int w = (CONTENT_W - 188 - (n - 1) * 12) / n;
    for (int i = 0; i < AGC_N; i++) {
        if (i >= n) { lv_obj_add_flag(s_btn_agc[i], LV_OBJ_FLAG_HIDDEN); continue; }
        lv_obj_clear_flag(s_btn_agc[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(s_btn_agc[i], w, 68);
        lv_obj_set_x(s_btn_agc[i], 188 + i * (w + 12));
    }
}

static int agc_current(void)
{
    if (settings_get_rxaud_agc_off()) return AGC_OFF;
    if (rx_audio_get_agc_hang())      return mode_is_cw() ? AGC_HANG : AGC_SLOW;
    const uint8_t  a = settings_get_rxaud_agc_attack_ms();
    const uint16_t r = settings_get_rxaud_agc_release_ms();
    for (int i = 0; i < 3; i++)
        if (AGC_PRESETS[i].attack_ms == a && AGC_PRESETS[i].release_ms == r) return i;
    return -1;
}

static void vol_label(int pct)
{
    lv_label_set_text_fmt(s_lbl_vol, "Tab5 speaker  %d%%%s", pct,
                          rx_audio_is_muted() ? "  (muted)" : "");
}

/* Everything that can change without a touch on this window. */
static void refresh(void)
{
    const bool on    = rx_audio_is_enabled();
    const bool muted = rx_audio_is_muted();
    lv_label_set_text(s_lbl_mute, muted ? "Unmute" : "Mute");
    btn_colour(s_btn_mute, muted ? 0xA02828 : 0x3a4149, muted ? 0xD04848 : 0x5a6169);
    const bool rec = rx_rec_is_on();
    lv_label_set_text(s_lbl_rec, rec ? "Stop" : "Record");
    btn_colour(s_btn_rec, rec ? 0xA02828 : 0x3a4149, rec ? 0xD04848 : 0x5a6169);

    set_checked(s_sw_audio, on);
    set_checked(s_sw_hpmute, settings_get_hp_mute_en());
    lv_label_set_text(s_note,
                      !on ? "RX audio is off."
                      : rx_audio_restart_pending() ? "RX audio was switched on after boot - restart for sound."
                      : "");

    lv_slider_set_value(s_sld_vol, rx_audio_get_volume(), LV_ANIM_OFF);
    vol_label(rx_audio_get_volume());
    set_live(s_sld_vol, on);

#if KX3_PORT_RECEIVE_ONLY
    /* Use the same CAT snapshot and units as KX3 settings. The upstream
     * AF dB scale and positive RF gain are specific to the QMX. */
    cat_kx3_status_t k;
    cat_get_kx3_status(&k);
    const bool ready = cat_is_ready() && !cat_kx3_rx_blocked_by_tx();
    const bool af_ok = ready && k.af_gain_raw != CAT_KX3_UNKNOWN;
    const bool rf_ok = ready && k.rf_gain_db != CAT_KX3_UNKNOWN;
    set_live(s_sld_af, af_ok);
    set_live(s_sld_rf, rf_ok);
    if (af_ok) {
        lv_slider_set_value(s_sld_af, k.af_gain_raw, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_lbl_af, "KX3 AF gain  %d%%", (k.af_gain_raw * 100 + 127) / 255);
    } else lv_label_set_text(s_lbl_af, "KX3 AF gain  --");
    if (rf_ok) {
        lv_slider_set_value(s_sld_rf, k.rf_gain_db, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_lbl_rf, "KX3 RF gain  %d dB", k.rf_gain_db);
    } else lv_label_set_text(s_lbl_rf, "KX3 RF gain  --");

#else
    const int rf = cat_get_rf_gain();
    if (rf >= 0) {
        lv_slider_set_value(s_sld_rf, rf, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_lbl_rf, "QMX RF gain  %d dB", rf);
    } else {
        lv_label_set_text(s_lbl_rf, "QMX RF gain  --");
    }
    const int af = cat_get_af_gain();
    if (af >= 0) {
        int db = af / 4;
        if (db > CAT_AF_GAIN_DB_MAX) db = CAT_AF_GAIN_DB_MAX;
        lv_slider_set_value(s_sld_af, db, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_lbl_af, "Radio AF gain  %d dB", db);
        settings_set_qmx_vol_db((uint8_t)db);     /* the web page shows this */
    } else {
        lv_label_set_text(s_lbl_af, "Radio AF gain  --");
    }

    /* A QDX has no audio output of its own, and AG/RG are refused on it
     * (cat.c): greyed, like everything else it cannot do (operator 12-26). */
    lv_obj_t *radio_rows[] = { s_lbl_af, s_sld_af, s_lbl_rf, s_sld_rf, s_lbl_rf_sub };
    const bool qdx = cat_is_qdx();
    set_live(s_btn_voice, !qdx);          /* voice_tx.c refuses a QDX */
    for (size_t i = 0; i < sizeof radio_rows / sizeof radio_rows[0]; i++) {
        set_live(radio_rows[i], !qdx);
    }
    if (qdx) {
        lv_label_set_text(s_lbl_af, "Radio AF gain  not on a QDX");
        lv_label_set_text(s_lbl_rf, "RF gain  not on a QDX");
    }

#endif
    agc_layout();
    const int agc = agc_current();
    for (int i = 0; i < AGC_N; i++) {
        btn_colour(s_btn_agc[i], i == agc ? 0x2a4a2a : 0x3a4149, i == agc ? 0x5ad05a : 0x5a6169);
        set_live(s_btn_agc[i], on);
    }
    lv_label_set_text(s_lbl_agc, agc < 0 ? "AGC\nCustom" : "AGC");

    /* Sound tab */
    lv_slider_set_value(s_sld_gain, settings_get_rxaud_gain_d10(), LV_ANIM_OFF);
    lv_label_set_text_fmt(s_lbl_gain, "%d", settings_get_rxaud_gain_d10() * 10);
    lv_slider_set_value(s_sld_attack, settings_get_rxaud_agc_attack_ms(), LV_ANIM_OFF);
    lv_label_set_text_fmt(s_lbl_attack, "%d ms", (int)settings_get_rxaud_agc_attack_ms());
    lv_slider_set_value(s_sld_release, settings_get_rxaud_agc_release_ms(), LV_ANIM_OFF);
    lv_label_set_text_fmt(s_lbl_release, "%d ms", (int)settings_get_rxaud_agc_release_ms());
    set_live(s_sld_gain, on);
    set_live(s_sld_attack, on);
    set_live(s_sld_release, on);
    lv_label_set_text(s_lbl_off, agc == AGC_OFF ? "AGC is off - AGC ceiling is a manual gain." : "");

    const bool bin = rx_audio_get_binaural_enabled();
    set_checked(s_sw_bin, bin);
    set_live(s_sw_bin, on);
    const int w = settings_get_rxaud_pan_width_x10();
    const int b = settings_get_rxaud_pan_blend_x100();
    const int o = settings_get_rxaud_pan_ovlp_x100();
    lv_slider_set_value(s_sld_width, w, LV_ANIM_OFF);
    lv_slider_set_value(s_sld_blend, b, LV_ANIM_OFF);
    lv_slider_set_value(s_sld_ovlp, o, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_lbl_width, "%d.%d", w / 10, w % 10);
    lv_label_set_text_fmt(s_lbl_blend, "0.%02d", b);
    lv_label_set_text_fmt(s_lbl_ovlp, "0.%02d", o);
    set_live(s_sld_width, on && bin);
    set_live(s_sld_blend, on && bin);
    set_live(s_sld_ovlp, on && bin);
    lv_label_set_text(s_sound_note, on ? "" : "RX audio is off - switch it on in Listen.");
}

static void audio_sw_cb(lv_event_t *e)
{
    const bool on = lv_obj_has_state((lv_obj_t *)lv_event_get_target(e), LV_STATE_CHECKED);
    rx_audio_set_enabled(on);
    ESP_LOGI(TAG, "RX audio %s", on ? "enabled" : "disabled");
    if (on && rx_audio_restart_pending())
        ui_notice("Restart needed",
                  "RX audio is switched on, but it will not play until the Tab5 "
                  "is restarted. The audio hardware can only be started at boot, "
                  "before USB and WiFi claim the memory it needs.\n\n"
                  "Your radio will need a power cycle after that restart, as it "
                  "does after any Tab5 restart.");
    refresh();
}

static void hpmute_cb(lv_event_t *e)
{
    settings_set_hp_mute_en(lv_obj_has_state((lv_obj_t *)lv_event_get_target(e), LV_STATE_CHECKED));
}

static void vol_cb(lv_event_t *e)
{
    const int v = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    rx_audio_set_volume((uint8_t)v);              /* persists itself */
    vol_label(v);
}

#if KX3_PORT_RECEIVE_ONLY
static void af_cb(lv_event_t *e)
{
    const int raw = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    lv_label_set_text_fmt(s_lbl_af, "KX3 AF gain  %d%%", (raw * 100 + 127) / 255);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED && cat_kx3_set_af_gain_raw(raw) != ESP_OK) {
        refresh();
        ui_toast("KX3 AF gain unavailable");
    }
}

static void rf_cb(lv_event_t *e)
{
    const int db = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    lv_label_set_text_fmt(s_lbl_rf, "KX3 RF gain  %d dB", db);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
        if (cat_kx3_set_rf_gain_db(db) == ESP_OK) ui_flat_mode_reset();
        else {
            refresh();
            ui_toast("KX3 RF gain unavailable");
        }
    }
}

#else
static void af_cb(lv_event_t *e)
{
    const int db = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    lv_label_set_text_fmt(s_lbl_af, "Radio AF gain  %d dB", db);
    cat_request_af_gain(db * 4);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
        cat_sidetone_mirror_from_af_gain(db * 4);
        settings_set_qmx_vol_db((uint8_t)db);
    }
}

static void rf_cb(lv_event_t *e)
{
    const int db = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    lv_label_set_text_fmt(s_lbl_rf, "QMX RF gain  %d dB", db);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) {   /* one write, not a stream */
        cat_request_rf_gain(db);
        ui_flat_mode_reset();                          /* the noise floor moved */
    }
}

#endif
static void agc_cb(lv_event_t *e)
{
    const agc_preset_t *p = &AGC_PRESETS[(int)(intptr_t)lv_event_get_user_data(e)];
    settings_set_rxaud_agc_off(p->off);
    rx_audio_set_agc_off(p->off);
    rx_audio_set_agc_hang(p->hang);
    settings_set_rxaud_agc_hang(p->hang);
    if (!p->off) {
        settings_set_rxaud_agc_attack_ms(p->attack_ms);
        rx_audio_set_agc_attack_ms(p->attack_ms);
        settings_set_rxaud_agc_release_ms(p->release_ms);
        rx_audio_set_agc_release_ms(p->release_ms);
    }
    ESP_LOGI(TAG, "AGC preset '%s'", p->cap);
    refresh();
}

static void mute_cb(lv_event_t *e)
{
    (void)e;
    rx_audio_set_muted(!rx_audio_is_muted());
    refresh();
}

static void rec_cb(lv_event_t *e)
{
    (void)e;
    if (rx_rec_is_on())        rx_rec_stop();
    else if (!rx_rec_start())  ui_toast("Cannot record: no SD card");
    refresh();
}

static void close_modal(void);

static void voice_cb(lv_event_t *e)
{
    (void)e;
    close_modal();
    voice_view_show();
}

static void build_listen(lv_obj_t *b)
{
    make_label(b, "RX audio", &lv_font_montserrat_32, 0xdddddd, 0, 8);
    s_sw_audio = make_switch(b, 190, 0, audio_sw_cb);
    make_label(b, "Mute speaker for headphones", &lv_font_montserrat_32, 0xdddddd, 400, 8);
    s_sw_hpmute = make_switch(b, 930, 0, hpmute_cb);
    s_note = make_label(b, "", &lv_font_montserrat_24, 0xFFC864, 0, 62);

    s_lbl_vol = make_label(b, "", &lv_font_montserrat_32, 0xdddddd, 0, 100);
    s_sld_vol = make_slider(b, 500, 104, 590, 0, 100, vol_cb);
    s_lbl_af = make_label(b, "", &lv_font_montserrat_32, 0xdddddd, 0, 184);
    s_sld_af = make_slider(b, 500, 188, 590, 0, KX3_PORT_RECEIVE_ONLY ? 255 : CAT_AF_GAIN_DB_MAX, af_cb);
    s_lbl_rf = make_label(b, "", &lv_font_montserrat_32, 0xdddddd, 0, 260);
    s_lbl_rf_sub = make_label(b, KX3_PORT_RECEIVE_ONLY ? "relative to maximum gain" : "radio's own audio", &lv_font_montserrat_20, 0x9aa4ae, 0, 300);
    s_sld_rf = make_slider(b, 500, 272, 590, KX3_PORT_RECEIVE_ONLY ? -60 : 0,
                           KX3_PORT_RECEIVE_ONLY ? 0 : 99, rf_cb);

    s_lbl_agc = make_label(b, "AGC", &lv_font_montserrat_32, 0xdddddd, 0, 358);
    for (int i = 0; i < AGC_N; i++)
        s_btn_agc[i] = make_btn(b, AGC_PRESETS[i].cap, 220, 68, 188 + i * 232, 360,
                                agc_cb, (void *)(intptr_t)i, NULL);

    s_btn_mute = make_btn(b, "Mute", 358, 84, 0, 480, mute_cb, NULL, &s_lbl_mute);
    s_btn_rec  = make_btn(b, "Record", 358, 84, 379, 480, rec_cb, NULL, &s_lbl_rec);
    s_btn_voice = make_btn(b, "Voice TX", 358, 84, 758, 480, voice_cb, NULL, NULL);
}

/* ---- Sound ---------------------------------------------------------------- */

static void gain_cb(lv_event_t *e)
{
    const int v = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    settings_set_rxaud_gain_d10((uint8_t)v);
    rx_audio_apply_agc_ceiling();
    lv_label_set_text_fmt(s_lbl_gain, "%d", v * 10);
}

static void attack_cb(lv_event_t *e)
{
    const int v = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    settings_set_rxaud_agc_attack_ms((uint8_t)v);
    rx_audio_set_agc_attack_ms((uint8_t)v);
    lv_label_set_text_fmt(s_lbl_attack, "%d ms", v);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) refresh();   /* AGC is Custom now */
}

static void release_cb(lv_event_t *e)
{
    const int v = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    settings_set_rxaud_agc_release_ms((uint16_t)v);
    rx_audio_set_agc_release_ms((uint16_t)v);
    lv_label_set_text_fmt(s_lbl_release, "%d ms", v);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) refresh();
}

static void bin_cb(lv_event_t *e)
{
    rx_audio_set_binaural_enabled(lv_obj_has_state((lv_obj_t *)lv_event_get_target(e),
                                                   LV_STATE_CHECKED));
    refresh();
}

static void width_cb(lv_event_t *e)
{
    const int v = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    settings_set_rxaud_pan_width_x10((uint8_t)v);
    rx_audio_set_pan_width((float)v / 10.0f);
    lv_label_set_text_fmt(s_lbl_width, "%d.%d", v / 10, v % 10);
}

static void blend_cb(lv_event_t *e)
{
    const int v = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    settings_set_rxaud_pan_blend_x100((uint8_t)v);
    rx_audio_set_pan_blend((float)v / 100.0f);
    lv_label_set_text_fmt(s_lbl_blend, "0.%02d", v);
}

static void ovlp_cb(lv_event_t *e)
{
    const int v = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    settings_set_rxaud_pan_ovlp_x100((uint8_t)v);
    rx_audio_set_pan_overlap((float)v / 100.0f);
    lv_label_set_text_fmt(s_lbl_ovlp, "0.%02d", v);
}

static void sound_row(lv_obj_t *b, const char *cap, int y, int min, int max,
                      lv_event_cb_t cb, lv_obj_t **sld, lv_obj_t **val)
{
    make_label(b, cap, &lv_font_montserrat_28, 0xdddddd, 0, y);
    *sld = make_slider(b, 300, y + 2, 660, min, max, cb);
    *val = make_label(b, "", &lv_font_montserrat_28, 0xdddddd, 990, y);
}

static void build_sound(lv_obj_t *b)
{
    sound_row(b, "AGC ceiling", 4,   5, 150, gain_cb,    &s_sld_gain,    &s_lbl_gain);
    sound_row(b, "AGC attack",  66,  1, 50,  attack_cb,  &s_sld_attack,  &s_lbl_attack);
    sound_row(b, "AGC release", 128, 10, 500, release_cb, &s_sld_release, &s_lbl_release);
    s_lbl_off = make_label(b, "", &lv_font_montserrat_24, 0xFFC864, 0, 182);
    lv_obj_t *line = lv_obj_create(b);
    lv_obj_remove_style_all(line);
    lv_obj_set_size(line, CONTENT_W, 2);
    lv_obj_set_pos(line, 0, 220);
    lv_obj_set_style_bg_color(line, lv_color_hex(0x555555), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    make_label(b, "Binaural CW", &lv_font_montserrat_32, 0xdddddd, 0, 244);
    s_sw_bin = make_switch(b, 300, 236, bin_cb);
    sound_row(b, "Width",   310, 0, 30,  width_cb, &s_sld_width, &s_lbl_width);
    sound_row(b, "Blend",   372, 0, 50,  blend_cb, &s_sld_blend, &s_lbl_blend);
    sound_row(b, "Overlap", 434, 0, 100, ovlp_cb,  &s_sld_ovlp,  &s_lbl_ovlp);
    s_sound_note = make_label(b, "", &lv_font_montserrat_28, 0xFFC864, 0, 504);
}

/* ---- Input ---------------------------------------------------------------- */

/* The order is rx_source_t. */
#if KX3_PORT_RECEIVE_ONLY
#define SRC_OPTIONS "KX3 sound-card adapter (USB)\nGeneric IQ  (not yet)\nLine in  -  3.5 mm jack\nInternal mics  (not yet)"
#else
#define SRC_OPTIONS "QMX / QDX  (USB)\nGeneric IQ  (not yet)\nLine in  -  3.5 mm jack\nInternal mics  (not yet)"
#endif

static RTC_NOINIT_ATTR uint32_t s_reopen_magic;
#define REOPEN_MAGIC 0x7210A5D1u

bool audio_modal_reopen_pending(void)
{
    const bool p = (s_reopen_magic == REOPEN_MAGIC);
    s_reopen_magic = 0;                 /* one shot: consumed before it is acted on */
    return p;
}

static void source_note(const char *text, uint32_t col)
{
    lv_label_set_text(s_lbl_src_note, text);
    lv_obj_set_style_text_color(s_lbl_src_note, lv_color_hex(col), 0);
}

/* The dropdown and the Save button from what is stored. */
static void source_reset(void)
{
    s_src_pending = settings_get_rx_source();
    lv_dropdown_set_selected(s_dd_src, (uint32_t)s_src_pending);
    source_note("Chosen once at boot. The jack and the radio cannot both be live - "
                "the USB host and the audio input need the same memory.", 0x9aa4ae);
    lv_obj_add_flag(s_btn_save, LV_OBJ_FLAG_HIDDEN);
}

static void source_cb(lv_event_t *e)
{
    const rx_source_t want = (rx_source_t)lv_dropdown_get_selected((lv_obj_t *)lv_event_get_target(e));
    if (!rx_source_implemented(want)) {
        source_reset();
        source_note("That source is not implemented yet - it is listed so you can see "
                    "the hardware supports it.", 0xFFA040);
        return;
    }
    if (want == settings_get_rx_source()) {
        source_reset();
        return;
    }
    s_src_pending = want;
    source_note("Press Save to change the input. The Tab5 restarts, because the source "
                "is chosen at boot.", 0xFFC864);
    lv_obj_clear_flag(s_btn_save, LV_OBJ_FLAG_HIDDEN);
}

static void source_list_open_cb(lv_event_t *e)
{
    lv_obj_t *list = lv_dropdown_get_list((lv_obj_t *)lv_event_get_target(e));
    if (!list) return;
    lv_obj_set_style_text_font(list, &lv_font_montserrat_28, 0);
    ui_dropdown_list_unfold(list);
}

static void save_restart_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(250));
    display_set_brightness(0);          /* go dark before the restart */
    vTaskDelay(pdMS_TO_TICKS(80));
    esp_restart();
}

static void save_cb(lv_event_t *e)
{
    (void)e;
    if (s_src_pending == settings_get_rx_source()) return;
    settings_set_rx_source(s_src_pending);
    settings_flush();
    if (rx_source_is_real(s_src_pending)) s_reopen_magic = REOPEN_MAGIC;
    ESP_LOGW(TAG, "input source changed to %d - restarting", (int)s_src_pending);
    close_modal();
    psram_task_create(save_restart_task, "src_restart", 3072, NULL, 3, tskNO_AFFINITY);
}

static void lin_cb(lv_event_t *e)
{
    const int v = line_in_gain_db_normalize(lv_slider_get_value((lv_obj_t *)lv_event_get_target(e)));
    settings_set_line_in_gain_db(v);
    if (line_in_running()) line_in_set_gain_db(v);
    lv_label_set_text_fmt(s_lbl_lin, "%u dB", (unsigned)v);
}

/* Live peak, only while the window is open and the Input tab shows. */
static void level_cb(lv_timer_t *t)
{
    (void)t;
    if (s_tab != AUDIO_TAB_INPUT) return;
    if (!line_in_running()) {
        lv_bar_set_value(s_bar, -60, LV_ANIM_OFF);
        lv_label_set_text(s_lbl_level, "jack not active");
        return;
    }
    const float db = line_in_peak_dbfs();
    int v = (int)db;
    if (v < -60) v = -60;
    if (v > 0) v = 0;
    lv_bar_set_value(s_bar, v, LV_ANIM_OFF);
    const bool clip = line_in_clip_count() > 0;
    if (clip) lv_label_set_text(s_lbl_level, "CLIP - turn it down");
    else      lv_label_set_text_fmt(s_lbl_level, "%d dBFS", (int)db);
    const uint32_t col = (clip || v > -3) ? 0xE05050 : v > -12 ? 0xE0C040 : 0x40C040;
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(col), LV_PART_INDICATOR);
}

static lv_obj_t *wrap_label(lv_obj_t *p, const char *text, uint32_t col, int y)
{
    lv_obj_t *l = make_label(p, "", &lv_font_montserrat_24, col, 0, y);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, CONTENT_W);
    lv_label_set_text(l, text);
    return l;
}

static void build_input(lv_obj_t *b)
{
    make_label(b, "Audio source", &lv_font_montserrat_32, 0xdddddd, 0, 12);
    s_dd_src = lv_dropdown_create(b);
    lv_dropdown_set_options(s_dd_src, SRC_OPTIONS);
    lv_obj_set_size(s_dd_src, 700, 60);
    lv_obj_set_pos(s_dd_src, 300, 0);
    lv_obj_set_style_text_font(s_dd_src, &lv_font_montserrat_28, 0);
    lv_obj_add_event_cb(s_dd_src, source_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_dd_src, source_list_open_cb, LV_EVENT_READY, NULL);
    s_lbl_src_note = wrap_label(b, "", 0x9aa4ae, 70);

    wrap_label(b, "Jack wiring: 4-pole (TRRS) plug only. Signal on the ring nearest the plug "
                  "body, screen on the sleeve. A 3-pole plug shorts the input to ground and "
                  "reads nothing.", 0xdddddd, 142);

    make_label(b, "Line-in gain", &lv_font_montserrat_32, 0xdddddd, 0, 232);
    s_sld_lin = make_slider(b, 300, 236, 660, 0, LINE_IN_GAIN_DB_MAX, lin_cb);
    s_lbl_lin = make_label(b, "", &lv_font_montserrat_28, 0xdddddd, 990, 232);

    make_label(b, "Input level", &lv_font_montserrat_32, 0xdddddd, 0, 298);
    s_bar = lv_bar_create(b);
    lv_obj_set_size(s_bar, 660, 30);
    lv_obj_set_pos(s_bar, 300, 302);
    lv_bar_set_range(s_bar, -60, 0);
    s_lbl_level = make_label(b, "", &lv_font_montserrat_24, 0xdddddd, 300, 346);
    wrap_label(b, "Live peak, updated 10x a second. Raise the gain until speech or noise peaks "
                  "sit around -12 dB (amber), and back off if it says CLIP.", 0x9aa4ae, 396);

    s_btn_save = make_btn(b, "Save and restart", 420, 84, (CONTENT_W - 420) / 2, 478,
                          save_cb, NULL, NULL);
}

/* ---- the window ----------------------------------------------------------- */

/* The radio answers RF and AF gain later, or not at all: ask a few times. */
static void resolve_cb(lv_timer_t *t)
{
    (void)t;
#if KX3_PORT_RECEIVE_ONLY
    /* KX3 polls both gains already. Do not queue QMX queries. */
    cat_kx3_status_t k;
    cat_get_kx3_status(&k);
    if ((k.rf_gain_db != CAT_KX3_UNKNOWN && k.af_gain_raw != CAT_KX3_UNKNOWN) ||
        ++s_resolve_ticks >= 20) lv_timer_pause(s_resolve_timer);
#else
    if (cat_get_rf_gain() >= 0 && cat_get_af_gain() >= 0) {
        lv_timer_pause(s_resolve_timer);
        refresh();
        return;
    }
    if (++s_resolve_ticks >= 20) lv_timer_pause(s_resolve_timer);
    else if (s_resolve_ticks % 6 == 0) { cat_query_af_gain(); cat_query_rf_gain(); }
#endif
    refresh();
}

static void show_tab(int tab)
{
    s_tab = tab;
    for (int i = 0; i < TAB_N; i++) {
        if (i == tab) lv_obj_clear_flag(s_body[i], LV_OBJ_FLAG_HIDDEN);
        else          lv_obj_add_flag(s_body[i], LV_OBJ_FLAG_HIDDEN);
        btn_colour(s_tab_btn[i], i == tab ? 0x2a4a2a : 0x3a4149, i == tab ? 0x5ad05a : 0x5a6169);
    }
}

static void tab_cb(lv_event_t *e) { show_tab((int)(intptr_t)lv_event_get_user_data(e)); }

static void close_modal(void)
{
    if (!s_modal) return;
    lv_obj_add_flag(s_modal, LV_OBJ_FLAG_HIDDEN);
    lv_timer_pause(s_resolve_timer);
    lv_timer_pause(s_level_timer);
}

static void close_cb(lv_event_t *e) { (void)e; close_modal(); }

static void build(void)
{
    s_modal = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_modal);
    lv_obj_set_size(s_modal, 1280, 720);
    lv_obj_set_style_bg_color(s_modal, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_modal, UI_OPA_MODAL_SCRIM, 0);
    lv_obj_clear_flag(s_modal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_modal, close_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *panel = lv_obj_create(s_modal);
    lv_obj_set_size(panel, PANEL_W, PANEL_H);
    lv_obj_center(panel);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x1c2128), 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(0x555555), 0);
    lv_obj_set_style_border_width(panel, 2, 0);
    lv_obj_set_style_pad_all(panel, PAD, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);      /* a tap stays in the panel */

    static const char *const k_tab[TAB_N] = { "Listen", "Sound", "Input" };
    for (int i = 0; i < TAB_N; i++)
        s_tab_btn[i] = make_btn(panel, k_tab[i], 220, 68, i * 232, 0, tab_cb,
                                (void *)(intptr_t)i, NULL);
    lv_obj_t *close = make_btn(panel, "Close", 180, 68, CONTENT_W - 180, 0, close_cb, NULL, NULL);

    for (int i = 0; i < TAB_N; i++) {
        s_body[i] = lv_obj_create(panel);
        lv_obj_remove_style_all(s_body[i]);
        lv_obj_set_size(s_body[i], CONTENT_W, BODY_H);
        lv_obj_set_pos(s_body[i], 0, BODY_Y);
        lv_obj_clear_flag(s_body[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(s_body[i], LV_OBJ_FLAG_CLICKABLE);
    }
    build_listen(s_body[AUDIO_TAB_LISTEN]);
    build_sound(s_body[AUDIO_TAB_SOUND]);
    build_input(s_body[AUDIO_TAB_INPUT]);

    s_resolve_timer = lv_timer_create(resolve_cb, 500, NULL);
    s_level_timer = lv_timer_create(level_cb, 100, NULL);
    ui_kbd_set_buttons(s_btn_save, close);
}

void audio_modal_init(void)
{
    if (!s_modal) {
        build();
        close_modal();
    }
}

void audio_modal_show_tab(audio_tab_t tab)
{
    audio_modal_init();
#if !KX3_PORT_RECEIVE_ONLY
    cat_query_af_gain();
    cat_query_rf_gain();
#endif
    source_reset();
    const int lin = settings_get_line_in_gain_db();
    lv_slider_set_value(s_sld_lin, lin, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_lbl_lin, "%u dB", (unsigned)lin);
    set_live(s_sld_lin, line_in_running());
    refresh();
    show_tab(tab);
    s_resolve_ticks = 0;
    lv_timer_reset(s_resolve_timer);
    lv_timer_resume(s_resolve_timer);
    lv_timer_resume(s_level_timer);
    lv_obj_clear_flag(s_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_modal);
}

void audio_modal_show(void) { audio_modal_show_tab(AUDIO_TAB_LISTEN); }

bool audio_modal_is_open(void)
{
    return s_modal && !lv_obj_has_flag(s_modal, LV_OBJ_FLAG_HIDDEN);
}
