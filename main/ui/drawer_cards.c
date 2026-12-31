#include <string.h>
#include <stdint.h>
#include "drawer_cards.h"
#include "drawer_icons.h"

#define INNER   (DRAWER_CARD_W - 2 * 14 - 2 * 2)
#define GOLD    0xf0b429
#define GOLD_FG 0x2a1c00
#define PILL_BG 0x1b2838
#define SW_W    76
#define SW_H    42
#define SW_DROP 44         /* a toggle beside the heading clears the star */
#define ICON_W  40
/* Gold is for the heading only; every other text on a card is this grey
 * (operator, 2026-12-27). ⛔ No text below montserrat_24: the cards had 20 and
 * 22 and he cannot read those. */
#define TEXT_FG 0xc9d8e6
#define FONT_BODY  (&lv_font_montserrat_24)
#define FONT_TITLE (&lv_font_montserrat_28)
/* marks our own objects so sync can find them */
#define FLAG_PILLS LV_OBJ_FLAG_USER_3
#define FLAG_STAR  LV_OBJ_FLAG_USER_4
#define FLAG_VEIL  LV_OBJ_FLAG_USER_2   /* see drawer_card_set_off() */
#define MAX_KIDS   32

static void pill_paint(lv_obj_t *b, bool sel)
{
    lv_obj_set_style_bg_color(b, lv_color_hex(sel ? GOLD : PILL_BG), 0);
    lv_obj_set_style_text_color(b, lv_color_hex(sel ? GOLD_FG : 0xffffff), 0);
}

static void pill_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    lv_obj_t *box = lv_obj_get_parent(b);
    lv_obj_t *dd = lv_obj_get_user_data(box);
    lv_dropdown_set_selected(dd, (uint32_t)lv_obj_get_index(b));
    lv_obj_send_event(dd, LV_EVENT_VALUE_CHANGED, NULL);   /* the existing handler */
    drawer_card_sync(lv_obj_get_parent(box));
}

/* FNV-1a of the option list, so a changed list is rebuilt. */
static uint32_t opt_hash(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

static void pills_build(lv_obj_t *box, lv_obj_t *dd)
{
    lv_obj_clean(box);
    const char *opts = lv_dropdown_get_options(dd);
    /* Columns from the widest option in pixels, not in characters. */
    lv_point_t sz;
    lv_text_get_size(&sz, opts, FONT_BODY, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    const int third = (INNER - 16) / 3, half = (INNER - 8) / 2;
    const int w = sz.x + 16 <= third ? third : sz.x + 16 <= half ? half : INNER;
    for (const char *p = opts; *p; ) {
        const char *e = strchr(p, '\n');
        const int len = e ? (int)(e - p) : (int)strlen(p);
        char text[64];
        lv_snprintf(text, sizeof(text), "%.*s", len, p);
        lv_obj_t *b = lv_button_create(box);
        lv_obj_set_size(b, w, LV_SIZE_CONTENT);
        lv_obj_set_style_min_height(b, 52, 0);
        lv_obj_set_style_radius(b, 26, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_set_style_pad_all(b, 2, 0);
        lv_obj_add_event_cb(b, pill_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_label_set_text(l, text);
        lv_obj_set_width(l, w - 12);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(l, FONT_BODY, 0);
        lv_obj_center(l);
        p += len + (e ? 1 : 0);
    }
}

void drawer_card_sync(lv_obj_t *sec)
{
    const uint32_t n = lv_obj_get_child_count(sec);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *box = lv_obj_get_child(sec, i);
        if (!lv_obj_has_flag(box, FLAG_PILLS)) continue;
        lv_obj_t *dd = lv_obj_get_user_data(box);
        const bool hide = lv_obj_has_flag(dd, LV_OBJ_FLAG_HIDDEN);
        if (hide != lv_obj_has_flag(box, LV_OBJ_FLAG_HIDDEN)) {
            if (hide) lv_obj_add_flag(box, LV_OBJ_FLAG_HIDDEN);
            else      lv_obj_clear_flag(box, LV_OBJ_FLAG_HIDDEN);
        }
        /* the hash lives on the first pill */
        const uint32_t h = opt_hash(lv_dropdown_get_options(dd));
        lv_obj_t *first = lv_obj_get_child(box, 0);
        if (!first || (uint32_t)(uintptr_t)lv_obj_get_user_data(first) != h) {
            pills_build(box, dd);
            first = lv_obj_get_child(box, 0);
            if (first) lv_obj_set_user_data(first, (void *)(uintptr_t)h);
        }
        const uint32_t sel = lv_dropdown_get_selected(dd);
        const uint32_t cnt = lv_obj_get_child_count(box);
        for (uint32_t k = 0; k < cnt; k++) pill_paint(lv_obj_get_child(box, k), k == sel);
    }
}

void drawer_card_set_star(lv_obj_t *sec, bool on)
{
    const uint32_t n = lv_obj_get_child_count(sec);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *b = lv_obj_get_child(sec, i);
        if (!lv_obj_has_flag(b, FLAG_STAR)) continue;
        lv_obj_t *img = lv_obj_get_child(b, 0);
        lv_image_set_src(img, on ? &drawer_icon_favon : &drawer_icon_fav);
        lv_obj_set_style_image_recolor(img, lv_color_hex(on ? GOLD : 0x6f8399), 0);
    }
}

void drawer_card_show_star(lv_obj_t *sec, bool show)
{
    const uint32_t n = lv_obj_get_child_count(sec);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *b = lv_obj_get_child(sec, i);
        /* the toggle beside the heading sits below the star only if there is one */
        if (i <= 1 && lv_obj_check_type(b, &lv_switch_class))
            lv_obj_set_style_margin_top(b, show ? SW_DROP : 0, 0);
        if (!lv_obj_has_flag(b, FLAG_STAR)) continue;
        if (show) lv_obj_clear_flag(b, LV_OBJ_FLAG_HIDDEN);
        else      lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
    }
}

/* The card's one control, if it has exactly one and that is a button, switch or
 * checkbox. Labels, the icon, hidden objects and the star do not count. */
static lv_obj_t *card_only_control(lv_obj_t *sec)
{
    lv_obj_t *found = NULL;
    const uint32_t n = lv_obj_get_child_count(sec);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(sec, i);
        if (lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN) || lv_obj_has_flag(c, FLAG_STAR) ||
            lv_obj_has_flag(c, FLAG_VEIL) || lv_obj_check_type(c, &lv_label_class) ||
            lv_obj_check_type(c, &lv_image_class)) continue;
        if (found || !(lv_obj_check_type(c, &lv_button_class) ||
                       lv_obj_check_type(c, &lv_switch_class) ||
                       lv_obj_check_type(c, &lv_checkbox_class))) return NULL;
        found = c;
    }
    return found;
}

/* A tap anywhere on such a card is a tap on that control (operator,
 * 2026-12-26). Looked up at tap time, because a card can show a second control
 * later (Bluetooth "Restart now"). LVGL sends no CLICKED after a scroll. */
static void card_tap_cb(lv_event_t *e)
{
    lv_obj_t *c = card_only_control(lv_event_get_current_target(e));
    if (!c || lv_obj_has_state(c, LV_STATE_DISABLED)) return;
    const lv_event_code_t code = lv_event_get_code(e);
    if (lv_obj_check_type(c, &lv_button_class)) {
        lv_obj_send_event(c, code, NULL);          /* PRESSED too, for the manual */
    } else if (code == LV_EVENT_CLICKED) {
        if (lv_obj_has_state(c, LV_STATE_CHECKED)) lv_obj_clear_state(c, LV_STATE_CHECKED);
        else                                       lv_obj_add_state(c, LV_STATE_CHECKED);
        lv_obj_send_event(c, LV_EVENT_VALUE_CHANGED, NULL);
    }
}

static lv_obj_t *card_find(lv_obj_t *sec, lv_obj_flag_t flag)
{
    const uint32_t n = lv_obj_get_child_count(sec);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(sec, i);
        if (lv_obj_has_flag(c, flag)) return c;
    }
    return NULL;
}

lv_obj_t *drawer_card_add_veil(lv_obj_t *sec, lv_event_cb_t tap_cb, int id)
{
    lv_obj_t *v = lv_obj_create(sec);
    lv_obj_remove_style_all(v);
    lv_obj_add_flag(v, LV_OBJ_FLAG_FLOATING | LV_OBJ_FLAG_HIDDEN | FLAG_VEIL);
    lv_obj_clear_flag(v, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(v, 18, 0);
    lv_obj_set_style_bg_color(v, lv_color_hex(0x16314d), 0);
    lv_obj_set_style_bg_opa(v, LV_OPA_60, 0);
    lv_obj_add_event_cb(v, tap_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)id);
    return v;
}

void drawer_card_set_off(lv_obj_t *sec, bool off)
{
    lv_obj_t *v = card_find(sec, FLAG_VEIL);
    if (!v) return;
    if (!off) { lv_obj_add_flag(v, LV_OBJ_FLAG_HIDDEN); return; }
    /* The whole card inside its 2 px border; the 14 px padding is the origin. */
    lv_obj_set_pos(v, -14, -14);
    lv_obj_set_size(v, DRAWER_CARD_W - 4, lv_obj_get_height(sec) - 4);
    lv_obj_clear_flag(v, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(v);
    lv_obj_t *star = card_find(sec, FLAG_STAR);
    if (star) lv_obj_move_foreground(star);      /* a favourite stays editable */
}

/* `w`: the row's width left for the heading. `star`: that row runs under it. */
static void style_title(lv_obj_t *l, int w, bool star)
{
    lv_obj_set_style_text_font(l, FONT_TITLE, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(GOLD), 0);
    /* full width, or the centred row would move it; padded off the star */
    lv_obj_set_width(l, w);
    lv_obj_set_style_pad_right(l, star ? 44 : 0, 0);
}

static void style_button(lv_obj_t *b, int w)
{
    lv_obj_set_width(b, w);
    lv_obj_set_height(b, LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(b, 56, 0);
    lv_obj_set_style_radius(b, 26, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 8, 0);
    lv_obj_t *l = lv_obj_get_child(b, 0);
    if (l && lv_obj_check_type(l, &lv_label_class)) {
        lv_obj_set_style_text_font(l, FONT_BODY, 0);
        lv_obj_set_width(l, w - 20);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(l);
    }
}

void drawer_card_apply(lv_obj_t *sec, const char *title, bool open,
                       const lv_image_dsc_t *icon, lv_event_cb_t star_cb, int id)
{
    lv_obj_t *kid[MAX_KIDS];
    int n = (int)lv_obj_get_child_count(sec);
    if (n > MAX_KIDS) n = MAX_KIDS;
    int buttons = 0, others = 0;
    for (int i = 0; i < n; i++) {
        kid[i] = lv_obj_get_child(sec, i);
        if (lv_obj_check_type(kid[i], &lv_button_class)) buttons++; else others++;
    }
    open = open && buttons == 1 && others == 0;

    /* Text first, then its toggle. A toggle built before its text (Show decoded
     * CW) changes places with it. */
    for (int i = 0; i + 1 < n; i++) {
        if (!lv_obj_check_type(kid[i], &lv_switch_class) ||
            !lv_obj_check_type(kid[i + 1], &lv_label_class) ||
            (i > 0 && lv_obj_check_type(kid[i - 1], &lv_label_class))) continue;
        lv_obj_t *sw = kid[i];
        kid[i] = kid[i + 1];
        kid[i + 1] = sw;
        lv_obj_move_to_index(kid[i], lv_obj_get_index(sw));
    }
    const int title_w = icon ? INNER - ICON_W - 8 : INNER;

    lv_obj_set_size(sec, DRAWER_CARD_W, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(sec, lv_color_hex(0x16314d), 0);
    lv_obj_set_style_bg_opa(sec, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(sec, lv_color_hex(0x2a4b6e), 0);
    lv_obj_set_style_border_width(sec, 2, 0);
    lv_obj_set_style_radius(sec, 20, 0);
    lv_obj_set_style_pad_all(sec, 14, 0);
    lv_obj_set_style_pad_row(sec, 10, 0);
    lv_obj_set_style_pad_column(sec, 8, 0);
    lv_obj_set_flex_flow(sec, LV_FLEX_FLOW_ROW_WRAP);
    /* Centred rows: a switch or button alone on its line sits in the middle of
     * the card (operator, 2026-12-26). Everything else fills its row. */
    lv_obj_set_flex_align(sec, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);

    bool titled = false;
    if (title) {
        lv_obj_t *t = lv_label_create(sec);
        lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
        lv_label_set_text(t, title);
        lv_obj_move_to_index(t, 0);
        style_title(t, title_w, true);
        titled = true;
    }

    for (int i = 0; i < n; i++) {
        lv_obj_t *c = kid[i];
        const bool sw_next = i + 1 < n && lv_obj_check_type(kid[i + 1], &lv_switch_class);
        if (lv_obj_check_type(c, &lv_label_class)) {
            lv_label_set_long_mode(c, LV_LABEL_LONG_WRAP);
            if (!titled && i == 0) {
                style_title(c, sw_next ? title_w - SW_W - 8 : title_w, !sw_next);
                titled = true;
                continue;
            }
            lv_obj_set_style_text_font(c, FONT_BODY, 0);
            lv_obj_set_width(c, sw_next ? INNER - SW_W - 8 : INNER);
            lv_obj_set_style_text_color(c, lv_color_hex(TEXT_FG), 0);
        } else if (lv_obj_check_type(c, &lv_switch_class)) {
            /* INNER wide until 2026-12-27: "they look like sliders" */
            lv_obj_set_size(c, SW_W, SW_H);
        } else if (lv_obj_check_type(c, &lv_slider_class)) {
            lv_obj_set_width(c, INNER - 40);
            lv_obj_set_style_margin_hor(c, 20, 0);
            lv_obj_set_style_margin_ver(c, 12, 0);
            lv_obj_set_style_translate_y(c, 0, LV_PART_MAIN);
            lv_obj_set_style_pad_right(c, 0, LV_PART_MAIN);
            lv_obj_set_style_bg_color(c, lv_color_hex(0x0e1b2a), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(c, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_bg_color(c, lv_color_hex(GOLD), LV_PART_INDICATOR);
            lv_obj_set_style_bg_color(c, lv_color_hex(0xffffff), LV_PART_KNOB);
        } else if (lv_obj_check_type(c, &lv_dropdown_class)) {
            if (lv_dropdown_get_option_count(c) > 10) {      /* stays a dropdown */
                lv_obj_set_width(c, INNER);
                lv_obj_set_style_bg_color(c, lv_color_hex(PILL_BG), 0);
                lv_obj_set_style_text_color(c, lv_color_hex(0xffffff), 0);
                lv_obj_set_style_border_width(c, 0, 0);
                lv_obj_set_style_radius(c, 26, 0);
                continue;
            }
            lv_obj_t *box = lv_obj_create(sec);
            lv_obj_remove_style_all(box);
            lv_obj_set_size(box, INNER, LV_SIZE_CONTENT);
            lv_obj_set_style_pad_row(box, 8, 0);
            lv_obj_set_style_pad_column(box, 8, 0);
            lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW_WRAP);
            lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_add_flag(box, FLAG_PILLS);
            lv_obj_set_user_data(box, c);
            lv_obj_move_to_index(box, lv_obj_get_index(c) + 1);
            /* The dropdown keeps the value and the handler; only the pills show.
             * Its HIDDEN flag stays the callers' to set. */
            lv_obj_add_flag(c, LV_OBJ_FLAG_IGNORE_LAYOUT);
            lv_obj_clear_flag(c, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(c, 1, 1);
            lv_obj_set_style_opa(c, LV_OPA_TRANSP, 0);
        } else if (lv_obj_check_type(c, &lv_button_class)) {
            if (open) {
                lv_obj_t *l = lv_obj_get_child(c, 0);
                if (l) lv_label_set_text(l, "Open");
                style_button(c, 120);
                lv_obj_set_style_bg_color(c, lv_color_hex(0x2e9e5b), 0);
                lv_obj_set_style_border_width(c, 0, 0);
            } else {
                /* clear of the star in the corner, on both sides to stay centred */
                style_button(c, buttons < 2 ? (titled ? INNER - 40 : INNER - 104)
                                : titled ? (INNER - 8) / 2 : (INNER - 112) / 2);
            }
        } else {
            lv_obj_set_width(c, INNER);
        }
    }

    if (icon) {
        lv_obj_t *im = lv_image_create(sec);
        lv_image_set_src(im, icon);
        lv_obj_set_style_image_recolor(im, lv_color_hex(GOLD), 0);
        lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
        lv_obj_move_to_index(im, 0);
    }

    lv_obj_t *star = lv_button_create(sec);
    lv_obj_remove_style_all(star);
    lv_obj_add_flag(star, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_add_flag(star, FLAG_STAR);
    lv_obj_set_size(star, 56, 52);
    lv_obj_align(star, LV_ALIGN_TOP_RIGHT, 12, -10);
    lv_obj_add_event_cb(star, star_cb, LV_EVENT_CLICKED, (void *)(intptr_t)id);
    lv_obj_t *img = lv_image_create(star);
    lv_obj_center(img);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
    drawer_card_set_star(sec, false);
    drawer_card_sync(sec);

    lv_obj_add_flag(sec, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(sec, card_tap_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(sec, card_tap_cb, LV_EVENT_CLICKED, NULL);
    if (card_only_control(sec))
        lv_obj_set_style_bg_color(sec, lv_color_hex(0x1f4266), LV_STATE_PRESSED);
}
