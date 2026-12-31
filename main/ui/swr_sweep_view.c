// SWR graph window (F47). Draws swr_sweep.c's points; it sends no CAT itself.

#include "swr_sweep_view.h"

#include <stdio.h>

#include "lvgl.h"

#include "cat/cat.h"
#include "feat/olivia_mode.h"
#include "ui_mode.h"
#include "storage/settings.h"
#include "swr_sweep.h"
#include "ui.h"
#include "ui_theme.h"

#define SCR_W   1280
#define SCR_H   720
#define PLOT_X  90
#define PLOT_Y  110
#define PLOT_W  1150
#define PLOT_H  360
#define NYLAB   7       /* 1.0 to 4.0 in halves */
#define NXLAB   5

static lv_obj_t *s_root, *s_title, *s_summary, *s_plot, *s_dial_lbl, *s_point_lbl;
static lv_obj_t *s_xlab[NXLAB];
static lv_obj_t *s_band_lbl, *s_range_lbl, *s_from_lbl, *s_to_lbl;
static lv_obj_t *s_step_lbl, *s_go_btn, *s_go_lbl;
static lv_obj_t *s_ylab[NYLAB];

static int       s_band = -1;
static uint32_t  s_lo, s_hi;         /* first and last sweep point = the X axis */
static uint32_t  s_step;             /* 0 = automatic */
static swr_range_t s_range = SWR_RANGE_ALL;
static float     s_top = 3.0f;       /* top of the SWR axis */
static const char *s_name = "";
static swr_sweep_t s_s;              /* last snapshot drawn */
static int       s_sel = -1;         /* tapped point */
static uint32_t  s_seen_seq;

/* The snapshot belongs to the band on screen? */
static bool has_data(void)
{
    return s_s.n > 0 && s_s.lo_hz >= s_lo && s_s.hi_hz <= s_hi;
}

static int x_of(uint32_t f)
{
    if (s_hi <= s_lo) return 0;
    return (int)((uint64_t)(f - s_lo) * (PLOT_W - 1) / (s_hi - s_lo));
}

static int y_of(float swr)
{
    if (swr > s_top) swr = s_top;
    if (swr < 1.0f) swr = 1.0f;
    return (int)((s_top - swr) / (s_top - 1.0f) * (PLOT_H - 1));
}

static void draw_line(lv_layer_t *layer, const lv_area_t *a, int x1, int y1,
                      int x2, int y2, uint32_t color, int width, bool dashed)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_color_hex(color);
    d.width = width;
    if (dashed) { d.dash_width = 10; d.dash_gap = 8; }
    d.p1.x = a->x1 + x1; d.p1.y = a->y1 + y1;
    d.p2.x = a->x1 + x2; d.p2.y = a->y1 + y2;
    lv_draw_line(layer, &d);
}

static void draw_dot(lv_layer_t *layer, const lv_area_t *a, int x, int y, int r,
                     uint32_t color, bool ring)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = LV_RADIUS_CIRCLE;
    d.bg_color = lv_color_hex(color);
    if (ring) {
        d.bg_opa = LV_OPA_TRANSP;
        d.border_color = lv_color_hex(color);
        d.border_width = 3;
    }
    lv_area_t box = { a->x1 + x - r, a->y1 + y - r, a->x1 + x + r, a->y1 + y + r };
    lv_draw_rect(layer, &d, &box);
}

static void plot_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(s_plot, &a);

    for (float v = 1.0f; v <= s_top; v += 0.5f)
        draw_line(layer, &a, 0, y_of(v), PLOT_W - 1, y_of(v), UI_COLOR_BORDER, 1, false);
    /* The drawer's SWR protection limit. None drawn when protection is off. */
    const uint8_t lim = settings_get_swr_limit_x10();
    if (lim)
        draw_line(layer, &a, 0, y_of(lim / 10.0f), PLOT_W - 1, y_of(lim / 10.0f),
                  UI_COLOR_BT_RESTART, 2, true);
    for (int i = 0; i < NXLAB; i++) {
        const int x = i * (PLOT_W - 1) / (NXLAB - 1);
        draw_line(layer, &a, x, 0, x, PLOT_H - 1, UI_COLOR_BORDER, 1, false);
    }

    const uint32_t dial = cat_get_frequency();
    if (!s_s.keyed && dial >= s_lo && dial <= s_hi)
        draw_line(layer, &a, x_of(dial), 0, x_of(dial), PLOT_H - 1,
                  UI_COLOR_ACCENT_GOLD, 2, true);

    if (!has_data()) return;
    int px = 0, py = 0;
    bool have_prev = false;
    for (int i = 0; i < s_s.done; i++) {
        if (!s_s.swr_x100[i]) { have_prev = false; continue; }  /* gap, not a guess */
        const int x = x_of(swr_sweep_freq_at(&s_s, i));
        const int y = y_of(s_s.swr_x100[i] / 100.0f);
        if (have_prev) draw_line(layer, &a, px, py, x, y, UI_COLOR_POINTER_HOT, 4, false);
        draw_dot(layer, &a, x, y, 5, UI_COLOR_POINTER_HOT, false);
        px = x; py = y; have_prev = true;
    }
    if (s_sel >= 0 && s_sel < s_s.done && s_s.swr_x100[s_sel])
        draw_dot(layer, &a, x_of(swr_sweep_freq_at(&s_s, s_sel)),
                 y_of(s_s.swr_x100[s_sel] / 100.0f), 14, UI_COLOR_TEXT, true);
}

static int best_point(void)
{
    int best = -1;
    for (int i = 0; has_data() && i < s_s.done; i++)
        if (s_s.swr_x100[i] && (best < 0 || s_s.swr_x100[i] < s_s.swr_x100[best]))
            best = i;
    return best;
}

static void fmt_mhz(char *out, size_t n, uint32_t hz)
{
    snprintf(out, n, "%lu.%03lu", (unsigned long)(hz / 1000000u),
             (unsigned long)((hz % 1000000u) / 1000u));
}

static void set_axis(void)
{
    const float top = settings_get_swr_limit_x10() > 30 ? 4.0f : 3.0f;
    s_top = top;
    for (int i = 0; i < NYLAB; i++) {
        const float v = 1.0f + 0.5f * i;
        if (v > top) { lv_obj_add_flag(s_ylab[i], LV_OBJ_FLAG_HIDDEN); continue; }
        lv_obj_set_pos(s_ylab[i], 30, PLOT_Y + y_of(v) - 13);
        lv_obj_clear_flag(s_ylab[i], LV_OBJ_FLAG_HIDDEN);
    }
}

static const char *range_name(swr_range_t r)
{
    static const char *N[] = { "All", "CW", "Digi", "Phone", "Custom" };
    return N[r];
}

static void refresh(void)
{
    char buf[160], f1[16], f2[16];

    snprintf(buf, sizeof buf, "SWR sweep - %s", s_name);
    lv_label_set_text(s_title, buf);
    set_axis();

    const uint8_t lim = settings_get_swr_limit_x10();
    const int lim100 = lim * 10;
    const int best = best_point();
    if (s_s.state == SWR_SWEEP_FAILED && s_s.msg[0]) {
        snprintf(buf, sizeof buf, "%s", s_s.msg);
    } else if (s_s.state == SWR_SWEEP_RUNNING) {
        snprintf(buf, sizeof buf, "%s  %d of %d", s_s.keyed ? "Transmitting" : "Sweeping",
                 s_s.done, s_s.n);
    } else if (best >= 0) {
        fmt_mhz(f1, sizeof f1, swr_sweep_freq_at(&s_s, best));
        /* The run of points under the protection limit around the best one. */
        int a = best, b = best;
        if (lim && s_s.swr_x100[best] < lim100) {
            while (a > 0 && s_s.swr_x100[a - 1] && s_s.swr_x100[a - 1] < lim100) a--;
            while (b < s_s.done - 1 && s_s.swr_x100[b + 1] && s_s.swr_x100[b + 1] < lim100) b++;
        }
        const int len = snprintf(buf, sizeof buf, "Best %.2f at %s",
                                 s_s.swr_x100[best] / 100.0, f1);
        if (b > a) {
            fmt_mhz(f1, sizeof f1, swr_sweep_freq_at(&s_s, a));
            fmt_mhz(f2, sizeof f2, swr_sweep_freq_at(&s_s, b));
            snprintf(buf + len, sizeof buf - len, " - under %.1f from %s to %s",
                     lim / 10.0, f1, f2);
        }
    } else {
        snprintf(buf, sizeof buf, "Press Start sweep");
    }
    lv_label_set_text(s_summary, buf);

    for (int i = 0; i < NXLAB; i++) {
        fmt_mhz(f1, sizeof f1, s_lo + (s_hi - s_lo) / (NXLAB - 1) * i);
        lv_label_set_text(s_xlab[i], f1);
    }

    const uint32_t dial = cat_get_frequency();
    if (!s_s.keyed && dial >= s_lo && dial <= s_hi && s_s.state != SWR_SWEEP_RUNNING) {
        fmt_mhz(f1, sizeof f1, dial);
        snprintf(buf, sizeof buf, "dial %s", f1);
        lv_label_set_text(s_dial_lbl, buf);
        int x = x_of(dial) + 8;
        if (x > PLOT_W - 160) x -= 176;
        lv_obj_set_pos(s_dial_lbl, x, 6);
        lv_obj_clear_flag(s_dial_lbl, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_dial_lbl, LV_OBJ_FLAG_HIDDEN);
    }

    if (has_data() && s_sel >= 0 && s_sel < s_s.done && s_s.swr_x100[s_sel]) {
        fmt_mhz(f1, sizeof f1, swr_sweep_freq_at(&s_s, s_sel));
        snprintf(buf, sizeof buf, "%s   SWR %.2f", f1, s_s.swr_x100[s_sel] / 100.0);
        lv_label_set_text(s_point_lbl, buf);
        int x = x_of(swr_sweep_freq_at(&s_s, s_sel)) - 120;
        if (x < 0) x = 0;
        if (x > PLOT_W - 260) x = PLOT_W - 260;
        int y = y_of(s_s.swr_x100[s_sel] / 100.0f) - 52;
        if (y < 36) y += 76;
        lv_obj_set_pos(s_point_lbl, x, y);
        lv_obj_clear_flag(s_point_lbl, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_point_lbl, LV_OBJ_FLAG_HIDDEN);
    }

    snprintf(buf, sizeof buf, "Band: %s", s_name);
    lv_label_set_text(s_band_lbl, buf);
    snprintf(buf, sizeof buf, "Range: %s", range_name(s_range));
    lv_label_set_text(s_range_lbl, buf);
    fmt_mhz(f1, sizeof f1, s_lo);
    snprintf(buf, sizeof buf, "From %s", f1);
    lv_label_set_text(s_from_lbl, buf);
    fmt_mhz(f1, sizeof f1, s_hi);
    snprintf(buf, sizeof buf, "To %s", f1);
    lv_label_set_text(s_to_lbl, buf);
    const uint32_t step = s_step ? s_step : swr_sweep_default_step(s_lo, s_hi);
    snprintf(buf, sizeof buf, "Step: %s%lu kHz", s_step ? "" : "auto ",
             (unsigned long)(step / 1000u));
    lv_label_set_text(s_step_lbl, buf);
    const bool run = (s_s.state == SWR_SWEEP_RUNNING);
    lv_label_set_text(s_go_lbl, run ? "Stop" : "Start sweep");
    lv_obj_set_style_bg_color(s_go_btn,
        lv_color_hex(run ? UI_COLOR_TX_ACTIVE : UI_COLOR_PRIMARY), 0);
    lv_obj_invalidate(s_plot);
}

/* Take a band and range. A range the band does not have becomes All. */
static void set_range(int band, swr_range_t range, uint32_t from, uint32_t to)
{
    uint32_t a, b;
    int got = swr_sweep_resolve(band, range, from, to, &a, &b);
    if (got < 0) {
        range = SWR_RANGE_ALL;
        got = swr_sweep_resolve(band, range, 0, 0, &a, &b);
    }
    if (got < 0) return;
    uint32_t lo, hi;
    swr_sweep_band(got, &lo, &hi, &s_name);
    s_band = got; s_lo = a; s_hi = b; s_range = range;
    /* The operator's step stays while it fits the new range. */
    if (s_step && swr_sweep_points(a, b, s_step) > SWR_SWEEP_MAX_PTS) s_step = 0;
    if (s_step && s_step >= b - a) s_step = 0;
    s_sel = -1;
}

/* Show the range of the sweep in s_s - it may have been started from the web. */
static void follow_sweep(void)
{
    if (has_data()) return;                  /* it is inside what is on screen */
    const int band = swr_sweep_band_of(s_s.lo_hz);
    if (band >= 0) set_range(band, SWR_RANGE_CUSTOM, s_s.lo_hz, s_s.hi_hz);
}

/* The page the window was opened over. A sweep started from the web opens this
 * window with nobody at the Tab5 to press Close, so a later page change (also
 * from the web) must close it: it stayed on top of the new page (2026-12-29). */
static int s_open_page = -1;

static int page_now(void)
{
    return (int)ui_mode_get() * 16 + (int)rtty_variant();
}

static void timer_cb(lv_timer_t *t)
{
    (void)t;
    swr_sweep_get(&s_s);
    if (s_s.seq != s_seen_seq) {
        s_seen_seq = s_s.seq;
        s_sel = -1;
        follow_sweep();
        s_open_page = page_now();
        lv_obj_clear_flag(s_root, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_root);
    }
    /* Never while it sweeps: the window is where the Tab5 can stop it. */
    if (!lv_obj_has_flag(s_root, LV_OBJ_FLAG_HIDDEN) && !swr_sweep_running()
        && page_now() != s_open_page)
        lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    if (!lv_obj_has_flag(s_root, LV_OBJ_FLAG_HIDDEN)) refresh();
}

static void plot_click_cb(lv_event_t *e)
{
    (void)e;
    lv_indev_t *indev = lv_indev_active();
    if (!indev || !has_data()) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    lv_area_t a;
    lv_obj_get_coords(s_plot, &a);
    int best = -1, dist = 1 << 30;
    for (int i = 0; i < s_s.done; i++) {
        if (!s_s.swr_x100[i]) continue;
        int d = x_of(swr_sweep_freq_at(&s_s, i)) - (p.x - a.x1);
        if (d < 0) d = -d;
        if (d < dist) { dist = d; best = i; }
    }
    s_sel = best;
    refresh();
}

static void close_cb(lv_event_t *e)
{
    (void)e;
    swr_sweep_stop();   /* never leave it transmitting behind a closed window */
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
}

static void band_cb(lv_event_t *e)
{
    (void)e;
    if (swr_sweep_running()) return;
    const int n = swr_sweep_band_count();
    if (n <= 0) return;
    set_range((s_band + 1) % n,
              s_range == SWR_RANGE_CUSTOM ? SWR_RANGE_ALL : s_range, 0, 0);
    refresh();
}

static void range_cb(lv_event_t *e)
{
    (void)e;
    if (swr_sweep_running()) return;
    swr_range_t r = s_range;
    do {
        r = (r >= SWR_RANGE_PHONE) ? SWR_RANGE_ALL : (swr_range_t)(r + 1);
    } while (!swr_sweep_has_range(s_band, r));
    set_range(s_band, r, 0, 0);
    refresh();
}

/* From / To are typed on the frequency keypad. A frequency in another band
 * moves the whole window there, with that band's other end. */
static bool typed_end(uint32_t hz, bool accepted, bool is_from)
{
    if (!accepted) return true;
    const int band = swr_sweep_band_of(hz);
    if (band < 0) { ui_toast("That is not in a licensed band"); return false; }
    const bool same = (band == s_band);
    set_range(band, SWR_RANGE_CUSTOM,
              is_from ? hz : (same ? s_lo : 0), is_from ? (same ? s_hi : 0) : hz);
    refresh();
    return true;
}

static bool from_typed(uint32_t hz, const char *mode, bool ok) { (void)mode; return typed_end(hz, ok, true); }
static bool to_typed(uint32_t hz, const char *mode, bool ok)   { (void)mode; return typed_end(hz, ok, false); }

static void from_cb(lv_event_t *e)
{
    (void)e;
    if (!swr_sweep_running()) ui_freq_picker_open(s_lo, "", from_typed);
}

static void to_cb(lv_event_t *e)
{
    (void)e;
    if (!swr_sweep_running()) ui_freq_picker_open(s_hi, "", to_typed);
}

static void step_cb(lv_event_t *e)
{
    (void)e;
    if (swr_sweep_running()) return;
    s_step = swr_sweep_next_step(s_lo, s_hi, s_step);
    refresh();
}

static void tune_here_cb(lv_event_t *e)
{
    (void)e;
    if (swr_sweep_running()) return;
    const int i = (s_sel >= 0) ? s_sel : best_point();
    if (!has_data() || i < 0) { ui_toast("Run a sweep first"); return; }
    if (swr_sweep_tune_to(swr_sweep_freq_at(&s_s, i))) lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    else ui_toast("The radio is not available");
}

static void go_cb(lv_event_t *e)
{
    (void)e;
    if (swr_sweep_running()) { swr_sweep_stop(); return; }
    char err[160];
    if (!swr_sweep_start(s_lo, s_hi, s_step, err, sizeof err)) {
        ui_toast_alert_ms(err, 10000);
        return;
    }
    swr_sweep_get(&s_s);
    s_seen_seq = s_s.seq;
    s_sel = -1;
    refresh();
}

static lv_obj_t *mk_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, "");
    return l;
}

static lv_obj_t *mk_btn(int x, int y, int w, int h, uint32_t bg, uint32_t border,
                        const char *text, lv_event_cb_t cb, lv_obj_t **label)
{
    lv_obj_t *b = lv_btn_create(s_root);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_border_color(b, lv_color_hex(border), 0);
    lv_obj_set_style_border_width(b, 2, 0);
    lv_obj_set_style_radius(b, 8, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = mk_label(b, &lv_font_montserrat_28, UI_COLOR_TEXT);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    if (label) *label = l;
    return b;
}

void swr_sweep_view_init(void)
{
    if (s_root) return;
    swr_sweep_init();

    s_root = lv_obj_create(lv_screen_active());
    lv_obj_set_size(s_root, SCR_W, SCR_H);
    lv_obj_set_pos(s_root, 0, 0);
    lv_obj_set_style_bg_color(s_root, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_root, 0, 0);
    lv_obj_set_style_radius(s_root, 0, 0);
    lv_obj_set_style_pad_all(s_root, 0, 0);
    lv_obj_clear_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);

    s_title = mk_label(s_root, &lv_font_montserrat_32, UI_COLOR_TEXT);
    lv_obj_set_pos(s_title, 30, 28);
    s_summary = mk_label(s_root, &lv_font_montserrat_24, UI_COLOR_TEXT_SECONDARY);
    lv_obj_set_pos(s_summary, 380, 34);
    lv_obj_set_width(s_summary, 730);
    lv_label_set_long_mode(s_summary, LV_LABEL_LONG_WRAP);

    mk_btn(1120, 14, 140, 72, UI_COLOR_SURFACE_RAISED, UI_COLOR_BORDER, "Close", close_cb, NULL);
    lv_obj_t *close_btn = lv_obj_get_child(s_root, -1);

    s_plot = lv_obj_create(s_root);
    lv_obj_set_size(s_plot, PLOT_W, PLOT_H);
    lv_obj_set_pos(s_plot, PLOT_X, PLOT_Y);
    lv_obj_set_style_bg_opa(s_plot, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_plot, 0, 0);
    lv_obj_set_style_radius(s_plot, 0, 0);
    lv_obj_set_style_pad_all(s_plot, 0, 0);
    lv_obj_clear_flag(s_plot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_plot, LV_OBJ_FLAG_OVERFLOW_VISIBLE);  /* dots on the edges */
    lv_obj_add_event_cb(s_plot, plot_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(s_plot, plot_click_cb, LV_EVENT_CLICKED, NULL);

    s_dial_lbl = mk_label(s_plot, &lv_font_montserrat_24, UI_COLOR_ACCENT_GOLD);
    s_point_lbl = mk_label(s_plot, &lv_font_montserrat_24, UI_COLOR_TEXT);
    lv_obj_set_style_bg_color(s_point_lbl, lv_color_hex(UI_COLOR_SURFACE_RAISED), 0);
    lv_obj_set_style_bg_opa(s_point_lbl, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_point_lbl, 6, 0);

    for (int i = 0; i < NYLAB; i++) {
        char t[8];
        const float v = 1.0f + 0.5f * i;
        snprintf(t, sizeof t, "%.1f", (double)v);
        s_ylab[i] = mk_label(s_root, &lv_font_montserrat_24, UI_COLOR_TEXT_SECONDARY);
        lv_label_set_text(s_ylab[i], t);
    }
    for (int i = 0; i < NXLAB; i++) {
        s_xlab[i] = mk_label(s_root, &lv_font_montserrat_24, UI_COLOR_TEXT_SECONDARY);
        lv_obj_set_width(s_xlab[i], 120);
        lv_obj_set_style_text_align(s_xlab[i], LV_TEXT_ALIGN_CENTER, 0);
        int x = PLOT_X + i * (PLOT_W - 1) / (NXLAB - 1) - 60;
        if (x > SCR_W - 120) x = SCR_W - 120;
        lv_obj_set_pos(s_xlab[i], x, PLOT_Y + PLOT_H + 12);
    }

    /* Row 1: what to sweep. Row 2: how, and go. */
    mk_btn(30, 524, 280, 80, UI_COLOR_SURFACE_RAISED, UI_COLOR_BORDER,
           "Band", band_cb, &s_band_lbl);
    mk_btn(330, 524, 300, 80, UI_COLOR_SURFACE_RAISED, UI_COLOR_BORDER,
           "Range", range_cb, &s_range_lbl);
    mk_btn(650, 524, 290, 80, UI_COLOR_SURFACE_RAISED, UI_COLOR_BORDER,
           "From", from_cb, &s_from_lbl);
    mk_btn(960, 524, 290, 80, UI_COLOR_SURFACE_RAISED, UI_COLOR_BORDER,
           "To", to_cb, &s_to_lbl);
    mk_btn(30, 620, 340, 80, UI_COLOR_SURFACE_RAISED, UI_COLOR_BORDER,
           "Step", step_cb, &s_step_lbl);
    lv_obj_t *warn = mk_label(s_root, &lv_font_montserrat_24, UI_COLOR_TEXT_SECONDARY);
    lv_label_set_text(warn, LV_SYMBOL_WARNING " Transmits at every point");
    lv_obj_set_pos(warn, 405, 646);
    mk_btn(750, 620, 230, 80, UI_COLOR_SURFACE_RAISED, UI_COLOR_BORDER,
           "Tune here", tune_here_cb, NULL);
    s_go_btn = mk_btn(1000, 620, 250, 80, UI_COLOR_PRIMARY, UI_COLOR_PRIMARY_BORDER,
                      "Start sweep", go_cb, &s_go_lbl);

    /* Esc closes (and stops). No Enter: nothing here may start by a keypress. */
    ui_kbd_set_buttons(NULL, close_btn);

    lv_timer_create(timer_cb, 250, NULL);
}

void swr_sweep_view_show(void)
{
    swr_sweep_view_init();
    if (swr_sweep_band_count() <= 0) {
        ui_toast("Set the IARU region first (Settings)");
        return;
    }
    swr_sweep_get(&s_s);
    s_seen_seq = s_s.seq;
    /* The radio's band list may have arrived since the window was last open,
     * which renumbers the bands: find the old choice again by frequency. */
    if (s_band >= 0) s_band = swr_sweep_band_of(s_lo);
    const int cur = swr_sweep_band(-1, NULL, NULL, NULL);
    if (cur >= 0 && cur != s_band)
        set_range(cur, s_range == SWR_RANGE_CUSTOM ? SWR_RANGE_ALL : s_range, 0, 0);
    else if (s_band < 0) set_range(0, SWR_RANGE_ALL, 0, 0);
    s_open_page = page_now();
    lv_obj_clear_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_root);
    refresh();
}
