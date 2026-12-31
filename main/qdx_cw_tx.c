/* QDX CW transmit - see qdx_cw_tx.h. */
#include "qdx_cw_tx.h"
#include "audio/qdx_usb_tx.h"
#include "cat/cat.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "qdx_cw";

#define Q_CAP 256

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static char     s_q[Q_CAP];            /* ring, guarded by s_mux */
static int      s_head, s_len;
static volatile bool s_keyed;          /* the task owns the radio */
static volatile bool s_stop;
static volatile int  s_wpm = QDX_CW_TX_WPM_DEF;
static volatile int  s_weight_ms = QDX_CW_TX_WEIGHT_MS_DEF;
static volatile int  s_ramp_ms   = QDX_CW_TX_RAMP_MS_DEF;

void qdx_cw_tx_set_shape(int weight_ms, int ramp_ms)
{
    if (weight_ms < 0) weight_ms = 0;
    if (weight_ms > 30) weight_ms = 30;
    if (ramp_ms < 0) ramp_ms = 0;
    if (ramp_ms > 10) ramp_ms = 10;
    s_weight_ms = weight_ms;
    s_ramp_ms = ramp_ms;
    ESP_LOGI(TAG, "QDX CW shape: weight +%d ms, ramp %d ms (next transmission, not saved)",
             weight_ms, ramp_ms);
}
int qdx_cw_tx_weight_ms(void) { return s_weight_ms; }
int qdx_cw_tx_ramp_ms(void)   { return s_ramp_ms; }

void qdx_cw_tx_set_wpm(int wpm)
{
    if (wpm < 5)  wpm = 5;
    if (wpm > 50) wpm = 50;
    s_wpm = wpm;
    ESP_LOGI(TAG, "QDX keyer speed %d WPM (the Tab5 keys a QDX)", wpm);
}
int  qdx_cw_tx_wpm(void) { return s_wpm; }
bool qdx_cw_tx_keyed(void) { return s_keyed; }

int qdx_cw_tx_queued(void)
{
    portENTER_CRITICAL(&s_mux);
    int n = s_len;
    portEXIT_CRITICAL(&s_mux);
    return n;
}

static int pop(void)
{
    int c = -1;
    portENTER_CRITICAL(&s_mux);
    if (s_len) { c = (unsigned char)s_q[s_head]; s_head = (s_head + 1) % Q_CAP; s_len--; }
    portEXIT_CRITICAL(&s_mux);
    return c;
}

/* International Morse. Characters not here are dropped, not guessed. */
static const char *morse(int c)
{
    static const char *const az[26] = {
        ".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..", ".---",
        "-.-", ".-..", "--", "-.", "---", ".--.", "--.-", ".-.", "...", "-",
        "..-", "...-", ".--", "-..-", "-.--", "--.."
    };
    static const char *const d09[10] = {
        "-----", ".----", "..---", "...--", "....-",
        ".....", "-....", "--...", "---..", "----."
    };
    c = toupper(c);
    if (c >= 'A' && c <= 'Z') return az[c - 'A'];
    if (c >= '0' && c <= '9') return d09[c - '0'];
    switch (c) {
    case '.': return ".-.-.-";  case ',': return "--..--";  case '?': return "..--..";
    case '/': return "-..-.";   case '=': return "-...-";   case '+': return ".-.-.";
    case '-': return "-....-";  case '\'': return ".----."; case '(': return "-.--.";
    case ')': return "-.--.-";  case ':': return "---...";  case ';': return "-.-.-.";
    case '"': return ".-..-.";  case '@': return ".--.-.";  case '!': return "-.-.--";
    default:  return NULL;
    }
}

/* ---- the element stream -------------------------------------------------
 * PARIS timing: dit = 1.2 / WPM s; dah 3, gap 1 inside a character, 3
 * between characters, 7 between words. Samples are counted on an absolute
 * dit clock so rounding never accumulates. */
typedef struct {
    const char *el;        /* elements of the character being sent */
    bool  gap_next;        /* after a tone, the 1-dit gap */
    double dits;           /* dit time handed out so far */
    uint64_t samples;
    double dit_samples;
    double max_dits;
    float pitch;
    int   hang_left;       /* 50 ms silence chunks left while the queue is empty */
    uint32_t weight;       /* samples added to each tone, taken from the next gap */
    uint32_t owed;         /* weight the next gap still has to give back */
    uint32_t ramp;         /* raised-cosine edge per tone, samples */
    bool  sent_any;
    const char *why;
} cw_gen_t;

static bool emit(cw_gen_t *g, qdx_tx_seg_t *seg, double ndits, bool tone)
{
    g->dits += ndits;
    const uint64_t target = (uint64_t)llround(g->dits * g->dit_samples);
    uint32_t n = (uint32_t)(target - g->samples);
    g->samples = target;
    /* Weight (2026-11-25, Mark N8MH's IC-7300 recording of build 8): every
     * element arrived 7-11 ms short and every gap as much longer, at 20 and
     * at 10 WPM alike - a constant, so a constant fixes it. The tone is
     * lengthened and the following gap shortened by the same samples; the
     * dit clock (g->samples) is untouched, so nothing accumulates. Cause is
     * a hypothesis: the QDX's tone detector needs some audio before it keys. */
    if (tone) {
        n += g->weight;
        g->owed = g->weight;
    } else {
        const uint32_t o = g->owed < n ? g->owed : n;
        n -= o;
        g->owed = 0;
    }
    seg->samples = n;
    seg->hz = tone ? g->pitch : 0.0f;
    seg->ramp = tone ? g->ramp : 0;
    return true;
}

static bool cw_seg(void *ctx, qdx_tx_seg_t *seg)
{
    cw_gen_t *g = (cw_gen_t *)ctx;
    if (g->gap_next) {                         /* the gap after an element */
        g->gap_next = false;
        /* Last element of the character: the 3-dit character gap. */
        return emit(g, seg, (g->el && *g->el) ? 1.0 : 3.0, false);
    }
    if (g->el && *g->el) {
        bool dah = (*g->el++ == '-');
        g->gap_next = true;
        g->sent_any = true;
        return emit(g, seg, dah ? 3.0 : 1.0, true);
    }
    if (g->dits >= g->max_dits) { g->why = "time limit"; return false; }
    for (;;) {
        int c = pop();
        if (c < 0) break;
        g->hang_left = QDX_CW_TX_HANG_MS / 50;
        if (c == ' ' || c == '\n' || c == '\r')     /* word gap: 7 - the 3 already sent */
            return emit(g, seg, 4.0, false);
        const char *m = morse(c);
        if (!m) { ESP_LOGW(TAG, "no Morse for '%c' - skipped", c); continue; }
        g->el = m;
        return cw_seg(ctx, seg);
    }
    /* Queue empty: stay keyed a short while for type-ahead, in silence. */
    if (g->hang_left-- > 0) {
        seg->hz = 0.0f;
        seg->samples = QDX_USB_TX_RATE_HZ / 20;      /* 50 ms */
        g->samples += seg->samples;
        g->dits = (double)g->samples / g->dit_samples;
        return true;
    }
    g->why = "queue empty";
    return false;
}

static void cw_task(void *arg)
{
    (void)arg;
    char err[160] = "";
    const uint32_t dial  = cat_get_frequency();
    const int      pitch_set = cat_get_cw_offset_hz() > 0 ? cat_get_cw_offset_hz() : 700;
    /* A WHOLE number of samples per cycle (2026-11-20). The QDX sets its RF
     * by timing the tone's zero crossings, 100 times a second. At 700 Hz a
     * cycle is 68.57 samples, so the crossings fall on 68 or 69 and each
     * measurement read ~706 or ~696 Hz: the IC-7300 heard the CW "warbly".
     * 69 samples = 695.65 Hz has every crossing in the same place. The QDX
     * dial is moved by the same few Hz, so the RF still lands on the dial. */
    const uint32_t period = (uint32_t)lroundf((float)QDX_USB_TX_RATE_HZ / (float)pitch_set);
    const float    tone   = (float)QDX_USB_TX_RATE_HZ / (float)period;
    const int      pitch  = (int)lroundf(tone);
    const uint32_t tx_dial = dial - (uint32_t)pitch;   /* RF = tx_dial + tone ~ dial (< 0.5 Hz) */
    const int wpm = s_wpm;
    bool keyed = false;
    static cw_gen_t g;
    memset(&g, 0, sizeof g);
    g.dit_samples = 1.2 / (double)wpm * (double)QDX_USB_TX_RATE_HZ;
    g.max_dits = (double)QDX_CW_TX_MAX_S / (1.2 / (double)wpm);
    g.pitch = tone;
    g.hang_left = QDX_CW_TX_HANG_MS / 50;
    g.why = "queue empty";
    /* Weight capped at half a dit, so the shortest gap keeps half its length. */
    {
        uint32_t w = (uint32_t)s_weight_ms * (QDX_USB_TX_RATE_HZ / 1000u);
        const uint32_t half_dit = (uint32_t)(g.dit_samples / 2.0);
        g.weight = w < half_dit ? w : half_dit;
        g.ramp = (uint32_t)s_ramp_ms * (QDX_USB_TX_RATE_HZ / 1000u);
    }

    if (dial < 1000000u) { snprintf(err, sizeof err, "no dial reading from the radio"); goto out; }
    if (cat_poll_held_by_other(CAT_HOLD_TX_BURST)) {
        snprintf(err, sizeof err, "another transmission holds the radio"); goto out;
    }
    cat_poll_hold(CAT_HOLD_TX_BURST);
    if (cat_qdx_tx_enter(tx_dial) != ESP_OK) {
        snprintf(err, sizeof err, "the QDX did not confirm the TX dial");
    } else if (cat_qdx_key_down(tx_dial, dial, dial, "CW", err, sizeof err) != ESP_OK) {
        if (!err[0]) snprintf(err, sizeof err, "TX; failed");
        (void)cat_qdx_key_up();
    } else {
        keyed = true;
        ESP_LOGI(TAG, "QDX CW KEYING: %d WPM, tone %.2f Hz (%lu samples/cycle, pitch set %d), "
                      "RF %lu Hz (QDX dial %lu), weight +%lu ms, ramp %lu ms",
                 wpm, (double)tone, (unsigned long)period, pitch_set,
                 (unsigned long)dial, (unsigned long)tx_dial,
                 (unsigned long)(g.weight / (QDX_USB_TX_RATE_HZ / 1000u)),
                 (unsigned long)(g.ramp / (QDX_USB_TX_RATE_HZ / 1000u)));
        esp_err_t perr = ESP_OK;
        (void)qdx_usb_tx_play_segments(cw_seg, &g, (QDX_CW_TX_MAX_S + 2) * 1000u,
                                       &s_stop, &perr);
        if (perr != ESP_OK) ESP_LOGW(TAG, "QDX CW audio: first error %s", esp_err_to_name(perr));
        if (s_stop) g.why = "stopped";
        if (cat_qdx_key_up() != ESP_OK)
            ESP_LOGE(TAG, "QDX CW: RX; NOT confirmed sent - check the QDX is receiving");
    }
    cat_qdx_tx_exit(dial);         /* back to IQ receive on the operator's dial */
    cat_poll_release(CAT_HOLD_TX_BURST);
out:
    if (!keyed) {
        int dropped = qdx_cw_tx_cancel();
        ESP_LOGW(TAG, "QDX CW not sent: %s (%d char(s) dropped)", err, dropped);
    } else {
        ESP_LOGI(TAG, "QDX CW ended (%s), %d char(s) left", g.why, qdx_cw_tx_queued());
    }
    s_stop = false;
    s_keyed = false;
    vTaskDelete(NULL);
}

bool qdx_cw_tx_push(const char *text)
{
    if (!text || !text[0]) return true;
    if (!cat_is_qdx() || !qdx_usb_tx_ready()) {
        ESP_LOGW(TAG, "CW send refused: the QDX's USB audio output is not open");
        return false;
    }
    size_t n = strlen(text);
    portENTER_CRITICAL(&s_mux);
    bool ok = (int)n <= Q_CAP - s_len;
    if (ok) for (size_t i = 0; i < n; i++) s_q[(s_head + s_len++) % Q_CAP] = text[i];
    bool start = ok && !s_keyed;
    if (start) { s_keyed = true; s_stop = false; }
    portEXIT_CRITICAL(&s_mux);
    if (!ok) { ESP_LOGW(TAG, "CW queue full - refused '%s'", text); return false; }
    /* Core 1, priority 7 like rtty_tx: the writer itself runs at >= 5. */
    if (start && xTaskCreatePinnedToCore(cw_task, "qdx_cw", 4096, NULL, 7, NULL, 1) != pdPASS) {
        s_keyed = false;
        qdx_cw_tx_cancel();
        ESP_LOGE(TAG, "could not start the CW task");
        return false;
    }
    return true;
}

int qdx_cw_tx_cancel(void)
{
    portENTER_CRITICAL(&s_mux);
    int n = s_len;
    s_len = 0; s_head = 0;
    if (s_keyed) s_stop = true;
    portEXIT_CRITICAL(&s_mux);
    if (n) ESP_LOGI(TAG, "CW cancelled - %d char(s) never sent", n);
    return n;
}
