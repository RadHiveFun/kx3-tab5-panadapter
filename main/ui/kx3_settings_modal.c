#include "kx3_settings_modal.h"

#include "audio.h"
#include "cat.h"
#include "kx3_port.h"
#include "kx3_spur_filter.h"
#include "settings.h"
#include "ui.h"
#include "ui_theme.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include "lvgl.h"

static lv_obj_t *s_modal;
static lv_obj_t *s_cat_value;
static lv_obj_t *s_freq_value;
static lv_obj_t *s_mode_value;
static lv_obj_t *s_rit_value;
static lv_obj_t *s_bw_value;
static lv_obj_t *s_af_value;
static lv_obj_t *s_rf_value;
static lv_obj_t *s_preamp_value;
static lv_obj_t *s_atten_value;
static lv_obj_t *s_agc_value;
static lv_obj_t *s_nb_value;
static lv_obj_t *s_tx_level_value;
static lv_obj_t *s_amp_value;
static lv_obj_t *s_spur_value;
static lv_timer_t *s_refresh_timer;

static void refresh(lv_timer_t *timer);

typedef enum {
    ACT_BW_DOWN = 1,
    ACT_BW_UP,
    ACT_AF_DOWN,
    ACT_AF_UP,
    ACT_RF_DOWN,
    ACT_RF_UP,
    ACT_PREAMP_TOGGLE,
    ACT_ATTEN_TOGGLE,
    ACT_AGC_TOGGLE,
    ACT_NB_TOGGLE,
    ACT_NB_LEVEL_DOWN,
    ACT_NB_LEVEL_UP,
    ACT_RIT_DOWN,
    ACT_RIT_CLEAR,
    ACT_RIT_UP,
    ACT_TX_LEVEL_DOWN,
    ACT_TX_LEVEL_UP,
    ACT_SPUR_TOGGLE,
} control_action_t;

static int clamp_int(int value, int low, int high)
{
    if (value < low) return low;
    if (value > high) return high;
    return value;
}

static void report_request(esp_err_t err)
{
    if (err == ESP_OK) return;
    if (err == ESP_ERR_INVALID_STATE)
        ui_toast("KX3 is not connected");
    else if (err == ESP_ERR_NOT_FINISHED)
        ui_toast("Waiting for KX3 status");
    else
        ui_toast("That KX3 setting is out of range");
}

static int adjacent_bandwidth(int current, bool upward)
{
    static const int widths[] = {100, 200, 300, 500, 1000, 1800, 2400, 3000, 4000, 6000};
    const size_t count = sizeof(widths) / sizeof(widths[0]);
    if (upward) {
        for (size_t i = 0; i < count; ++i)
            if (widths[i] > current) return widths[i];
        return widths[count - 1];
    }
    for (size_t i = count; i > 0; --i)
        if (widths[i - 1] < current) return widths[i - 1];
    return widths[0];
}

static void control_cb(lv_event_t *event)
{
    control_action_t action =
        (control_action_t)(intptr_t)lv_event_get_user_data(event);
    cat_kx3_status_t status;
    cat_get_kx3_status(&status);
    esp_err_t err = ESP_ERR_NOT_FINISHED;

    switch (action) {
    case ACT_SPUR_TOGGLE:
        settings_set_kx3_spur_filter(!kx3_spur_enabled());
        refresh(NULL);
        return; // Local receive control works even with CAT disconnected.
    case ACT_BW_DOWN:
    case ACT_BW_UP:
        if (status.bandwidth_hz == CAT_KX3_UNKNOWN) break;
        err = cat_kx3_set_bandwidth_hz(adjacent_bandwidth(
            status.bandwidth_hz, action == ACT_BW_UP));
        break;
    case ACT_AF_DOWN:
    case ACT_AF_UP:
        if (status.af_gain_raw == CAT_KX3_UNKNOWN) break;
        err = cat_kx3_set_af_gain_raw(clamp_int(
            status.af_gain_raw + (action == ACT_AF_UP ? 8 : -8), 0, 255));
        break;
    case ACT_RF_DOWN:
    case ACT_RF_UP:
        if (status.rf_gain_db == CAT_KX3_UNKNOWN) break;
        err = cat_kx3_set_rf_gain_db(clamp_int(
            status.rf_gain_db + (action == ACT_RF_UP ? 5 : -5), -60, 0));
        break;
    case ACT_PREAMP_TOGGLE:
        if (status.preamp_on == CAT_KX3_UNKNOWN) break;
        err = cat_kx3_set_preamp(!status.preamp_on);
        break;
    case ACT_ATTEN_TOGGLE:
        if (status.attenuator_on == CAT_KX3_UNKNOWN) break;
        err = cat_kx3_set_attenuator(!status.attenuator_on);
        break;
    case ACT_AGC_TOGGLE:
        if (status.agc_speed == CAT_KX3_UNKNOWN) break;
        err = cat_kx3_set_agc_fast(status.agc_speed != 2);
        break;
    case ACT_NB_TOGGLE:
        if (status.noise_blanker_on == CAT_KX3_UNKNOWN) break;
        err = cat_kx3_set_noise_blanker(!status.noise_blanker_on);
        break;
    case ACT_NB_LEVEL_DOWN:
    case ACT_NB_LEVEL_UP:
        if (status.noise_blanker_level == CAT_KX3_UNKNOWN) break;
        err = cat_kx3_set_noise_blanker_level(clamp_int(
            status.noise_blanker_level +
                (action == ACT_NB_LEVEL_UP ? 1 : -1), 0, 21));
        break;
    case ACT_RIT_DOWN:
    case ACT_RIT_UP: {
        int current = status.rit_on ? status.rit_offset_hz : 0;
        int wanted = clamp_int(current + (action == ACT_RIT_UP ? 10 : -10),
                               -9999, 9999);
        err = cat_kx3_set_rit_hz(wanted);
        break;
    }
    case ACT_RIT_CLEAR:
        err = cat_kx3_set_rit_hz(0);
        break;
    case ACT_TX_LEVEL_DOWN:
    case ACT_TX_LEVEL_UP: {
        if (audio_tx_keyed_test_active() || audio_tx_digital_test_active()) {
            ui_toast("Wait for the transmission to finish");
            return;
        }
        int wanted = audio_tx_output_db() +
                     (action == ACT_TX_LEVEL_UP ? 3 : -3);
        wanted = clamp_int(wanted, KX3_TX_OUTPUT_MIN_DB,
                           KX3_TX_OUTPUT_MAX_DB);
        err = audio_tx_set_output_db(wanted);
        break;
    }
    default:
        break;
    }
    report_request(err);
}

bool kx3_settings_modal_is_open(void)
{
    return s_modal && !lv_obj_has_flag(s_modal, LV_OBJ_FLAG_HIDDEN);
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    if (!kx3_settings_modal_is_open()) return;

    const bool ready = cat_is_ready();
    const uint32_t hz = cat_get_frequency();
    const char *mode = cat_get_mode_str();
    cat_kx3_status_t status;
    cat_get_kx3_status(&status);

    lv_label_set_text(s_cat_value, ready ? "Connected" : "Waiting for KX3");
    if (hz) {
        lv_label_set_text_fmt(s_freq_value, "%" PRIu32 ".%03" PRIu32 ".%03" PRIu32 " Hz",
                              hz / 1000000U, (hz / 1000U) % 1000U, hz % 1000U);
    } else {
        lv_label_set_text(s_freq_value, "--");
    }
    lv_label_set_text(s_mode_value, (mode && mode[0]) ? mode : "--");
    if (status.rit_on)
        lv_label_set_text_fmt(s_rit_value, "%+d Hz", status.rit_offset_hz);
    else
        lv_label_set_text(s_rit_value, "Off");

    if (status.bandwidth_hz == CAT_KX3_UNKNOWN)
        lv_label_set_text(s_bw_value, "--");
    else
        lv_label_set_text_fmt(s_bw_value, "%d Hz", status.bandwidth_hz);

    if (status.af_gain_raw == CAT_KX3_UNKNOWN)
        lv_label_set_text(s_af_value, "--");
    else
        lv_label_set_text_fmt(s_af_value, "%d / 255  (%d%%)",
                              status.af_gain_raw,
                              (status.af_gain_raw * 100 + 127) / 255);

    if (status.rf_gain_db == CAT_KX3_UNKNOWN)
        lv_label_set_text(s_rf_value, "--");
    else if (status.rf_gain_db == 0)
        lv_label_set_text(s_rf_value, "Maximum (0 dB)");
    else
        lv_label_set_text_fmt(s_rf_value, "%d dB", status.rf_gain_db);

    if (status.preamp_on == CAT_KX3_UNKNOWN)
        lv_label_set_text(s_preamp_value, "--");
    else
        lv_label_set_text(s_preamp_value, status.preamp_on ? "On" : "Off");

    if (status.attenuator_on == CAT_KX3_UNKNOWN)
        lv_label_set_text(s_atten_value, "--");
    else
        lv_label_set_text(s_atten_value,
                          status.attenuator_on ? "On (-10 dB)" : "Off");

    if (status.agc_speed == CAT_KX3_UNKNOWN)
        lv_label_set_text(s_agc_value, "--");
    else if (status.agc_speed == 2)
        lv_label_set_text(s_agc_value, "Fast");
    else if (status.agc_speed == 4)
        lv_label_set_text(s_agc_value, "Slow");
    else
        lv_label_set_text_fmt(s_agc_value, "Raw %03d", status.agc_speed);

    if (status.noise_blanker_on == CAT_KX3_UNKNOWN) {
        lv_label_set_text(s_nb_value, "--");
    } else if (status.noise_blanker_level == CAT_KX3_UNKNOWN) {
        lv_label_set_text(s_nb_value,
                          status.noise_blanker_on ? "On" : "Off");
    } else {
        lv_label_set_text_fmt(s_nb_value, "%s (level %d)",
                              status.noise_blanker_on ? "On" : "Off",
                              status.noise_blanker_level);
    }

    lv_label_set_text(s_spur_value, kx3_spur_enabled() ? "ON" : "OFF");
    lv_label_set_text_fmt(s_tx_level_value, "%d dB",
                          audio_tx_output_db());
    static const char *amp_names[]={"Auto wait","Auto ready","Auto TX","Blocked","No bridge"};
    int amp=cat_kx3_amp_state();
    lv_label_set_text_fmt(s_amp_value,"%s %d mV",amp_names[amp],cat_kx3_amp_band_mv());
}

static void close_cb(lv_event_t *event)
{
    (void)event;
    if (s_refresh_timer) {
        lv_timer_delete(s_refresh_timer);
        s_refresh_timer = NULL;
    }
    if (s_modal) lv_obj_add_flag(s_modal, LV_OBJ_FLAG_HIDDEN);
}

static void swallow_cb(lv_event_t *event)
{
    (void)event;
}

static lv_obj_t *value_label(lv_obj_t *panel, const char *name,
                             int x, int y, int value_x, int value_width)
{
    lv_obj_t *key = lv_label_create(panel);
    lv_label_set_text(key, name);
    lv_obj_set_style_text_font(key, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(key, lv_color_hex(UI_COLOR_TEXT_MUTED), 0);
    lv_obj_set_pos(key, x, y);

    lv_obj_t *value = lv_label_create(panel);
    lv_obj_set_width(value, value_width);
    lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_font(value, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(value, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_pos(value, value_x, y - 1);
    return value;
}

static lv_obj_t *small_button(lv_obj_t *panel, const char *text, int x, int y,
                              control_action_t action)
{
    lv_obj_t *button = lv_btn_create(panel);
    lv_obj_set_size(button, 44, 38);
    lv_obj_set_pos(button, x, y - 8);
    lv_obj_set_style_bg_color(button, lv_color_hex(UI_COLOR_PRIMARY), 0);
    lv_obj_set_style_radius(button, 6, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_add_event_cb(button, control_cb, LV_EVENT_CLICKED,
                        (void *)(intptr_t)action);
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(label);
    return button;
}

static lv_obj_t *control_value(lv_obj_t *panel, const char *name, int y,
                               control_action_t down,
                               control_action_t tap,
                               control_action_t up)
{
    lv_obj_t *key = lv_label_create(panel);
    lv_label_set_text(key, name);
    lv_obj_set_style_text_font(key, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(key, lv_color_hex(UI_COLOR_TEXT_MUTED), 0);
    lv_obj_set_pos(key, 545, y);

    const bool has_nudges = down != 0 && up != 0;
    const int value_x = has_nudges ? 790 : 750;
    const int value_width = has_nudges ? 200 : 310;
    if (has_nudges) {
        small_button(panel, LV_SYMBOL_MINUS, 735, y, down);
        small_button(panel, LV_SYMBOL_PLUS, 1010, y, up);
    }

    lv_obj_t *value = lv_label_create(panel);
    lv_obj_set_size(value, value_width, 38);
    lv_obj_set_pos(value, value_x, y - 8);
    lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(value, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(value, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_color(value, lv_color_hex(0x303946), 0);
    lv_obj_set_style_bg_opa(value, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(value, 6, 0);
    lv_obj_set_style_pad_top(value, 7, 0);
    if (tap != 0) {
        lv_obj_add_flag(value, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(value, control_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)tap);
    }
    return value;
}

static lv_obj_t *left_control_value(lv_obj_t *panel, const char *name, int y,
                                    control_action_t down,
                                    control_action_t tap,
                                    control_action_t up)
{
    lv_obj_t *key = lv_label_create(panel);
    lv_label_set_text(key, name);
    lv_obj_set_style_text_font(key, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(key, lv_color_hex(UI_COLOR_TEXT_MUTED), 0);
    lv_obj_set_pos(key, 30, y);

    if (down) small_button(panel, LV_SYMBOL_MINUS, 145, y, down);
    if (up) small_button(panel, LV_SYMBOL_PLUS, 445, y, up);

    lv_obj_t *value = lv_label_create(panel);
    lv_obj_set_size(value, 240, 38);
    lv_obj_set_pos(value, 195, y - 8);
    lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(value, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(value, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_color(value, lv_color_hex(0x303946), 0);
    lv_obj_set_style_bg_opa(value, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(value, 6, 0);
    lv_obj_set_style_pad_top(value, 7, 0);
    if (tap != 0) {
        lv_obj_add_flag(value, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(value, control_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)tap);
    }
    return value;
}

static void build(void)
{
    if (s_modal) return;

    s_modal = lv_obj_create(lv_screen_active());
    lv_obj_set_size(s_modal, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_modal, 0, 0);
    lv_obj_set_style_bg_color(s_modal, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_modal, UI_OPA_MODAL_SCRIM, 0);
    lv_obj_set_style_border_width(s_modal, 0, 0);
    lv_obj_set_style_radius(s_modal, 0, 0);
    lv_obj_set_style_pad_all(s_modal, 0, 0);
    lv_obj_clear_flag(s_modal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_modal, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_modal, swallow_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *panel = lv_obj_create(s_modal);
    lv_obj_set_size(panel, 1100, 630);
    lv_obj_center(panel);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x1C2128), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(UI_COLOR_PRIMARY), 0);
    lv_obj_set_style_border_width(panel, 2, 0);
    lv_obj_set_style_radius(panel, 12, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(panel);
    lv_label_set_text(title, "KX3 settings");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 18);

    lv_obj_t *subtitle = lv_label_create(panel);
    lv_label_set_text(subtitle, "Radio and audio controls");
    lv_obj_set_style_text_font(subtitle, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(subtitle, lv_color_hex(UI_COLOR_TEXT_MUTED), 0);
    lv_obj_align(subtitle, LV_ALIGN_TOP_MID, 0, 58);

    s_cat_value  = value_label(panel, "CAT",   30, 112, 165, 330);
    s_freq_value = value_label(panel, "VFO A", 30, 162, 165, 330);
    s_mode_value = value_label(panel, "Mode",  30, 212, 165, 330);
    s_rit_value = left_control_value(panel, "RIT", 262,
                                     ACT_RIT_DOWN, ACT_RIT_CLEAR, ACT_RIT_UP);
    s_amp_value = left_control_value(panel,"XPA125B",312,0,0,0);

    s_bw_value = control_value(panel, "Bandwidth", 112,
                               ACT_BW_DOWN, 0, ACT_BW_UP);
    s_af_value = control_value(panel, "AF gain", 162,
                               ACT_AF_DOWN, 0, ACT_AF_UP);
    s_rf_value = control_value(panel, "RF gain", 212,
                               ACT_RF_DOWN, 0, ACT_RF_UP);
    s_preamp_value = control_value(panel, "Preamp", 262,
                                   0, ACT_PREAMP_TOGGLE, 0);
    s_atten_value = control_value(panel, "Attenuator", 312,
                                  0, ACT_ATTEN_TOGGLE, 0);
    s_agc_value = control_value(panel, "AGC", 362,
                                0, ACT_AGC_TOGGLE, 0);
    s_nb_value = control_value(panel, "Noise blanker", 412,
                               ACT_NB_LEVEL_DOWN, ACT_NB_TOGGLE,
                               ACT_NB_LEVEL_UP);

    lv_obj_t *transport = lv_label_create(panel);
    lv_label_set_text_fmt(transport, "CAT %d baud   |   USB audio %d kHz stereo",
                          KX3_CAT_BAUD_RATE, KX3_AUDIO_SAMPLE_RATE / 1000);
    lv_obj_set_style_text_font(transport, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(transport, lv_color_hex(0xB8C7D9), 0);
    lv_obj_set_pos(transport, 30, 365);

    lv_obj_t *note = lv_label_create(panel);
    lv_label_set_text(note, "Tap RIT to clear; +/- adjusts settings.\nCW page: radio decoder, keyer and sidetone.\nSet break-in on the KX3.");
    lv_obj_set_width(note, 470);
    lv_obj_set_style_text_align(note, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_text_font(note, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(note, lv_color_hex(UI_COLOR_TEXT_MUTED), 0);
    lv_obj_set_pos(note, 30, 405);

    s_tx_level_value = control_value(panel, "TX level", 462,
                                     ACT_TX_LEVEL_DOWN, 0,
                                     ACT_TX_LEVEL_UP);

    s_spur_value = control_value(panel, "RX spur filter", 512,
                                 0, ACT_SPUR_TOGGLE, 0);
    lv_obj_t *spur_note = lv_label_create(panel);
    lv_label_set_text(spur_note, "Spur filter also reduces signals at its notches.");
    lv_obj_set_style_text_font(spur_note, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(spur_note, lv_color_hex(UI_COLOR_TEXT_MUTED), 0);
    lv_obj_set_pos(spur_note, 30, 508);
    lv_obj_set_width(spur_note, 470);

    lv_obj_t *close = lv_btn_create(panel);
    lv_obj_set_size(close, 300, 60);
    lv_obj_align(close, LV_ALIGN_BOTTOM_MID, 0, -18);
    lv_obj_set_style_bg_color(close, lv_color_hex(UI_COLOR_PRIMARY), 0);
    lv_obj_set_style_radius(close, 8, 0);
    lv_obj_add_event_cb(close, close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *close_label = lv_label_create(close);
    lv_label_set_text(close_label, LV_SYMBOL_CLOSE "  Close");
    lv_obj_set_style_text_font(close_label, &lv_font_montserrat_26, 0);
    lv_obj_set_style_text_color(close_label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(close_label);
}

void kx3_settings_modal_show(void)
{
    build();
    lv_obj_clear_flag(s_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_modal);
    refresh(NULL);
    if (!s_refresh_timer) s_refresh_timer = lv_timer_create(refresh, 500, NULL);
}
