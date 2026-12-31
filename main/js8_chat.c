#include "js8_chat.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <sys/lock.h>
static const char *TAG = "js8_chat";
/* newlib's lock: created on first use, so no init order to get wrong. */
static _lock_t s_lock;
#define LOCK()   _lock_acquire(&s_lock)
#define UNLOCK() _lock_release(&s_lock)
#else
#define LOCK()   ((void)0)
#define UNLOCK() ((void)0)
#endif

/* The ring, newest at s_head - 1. Kept as a plain array rather than a list:
 * the page walks it backwards every repaint and nothing ever removes from the
 * middle. */
typedef struct {
    js8_chat_msg_t msg[JS8_CHAT_MAX_MSGS];
    int            n;      /* messages held, <= JS8_CHAT_MAX_MSGS */
    int            head;   /* next slot to write */
} js8_chat_store_t;

static js8_chat_store_t *s_store;
/* So a board with no PSRAM to spare does not retry and log once per slot
 * forever. One complaint, then the page is simply empty. */
static bool s_tried;

static bool chat_init(void)
{
    if (s_store) return true;
    if (s_tried)  return false;
    s_tried = true;
#if defined(ESP_PLATFORM)
    s_store = heap_caps_calloc(1, sizeof(*s_store), MALLOC_CAP_SPIRAM);
    if (!s_store) {
        ESP_LOGE(TAG, "no PSRAM for the JS8 chat store (%u B) - the page will "
                      "be empty, decoding is unaffected",
                 (unsigned)sizeof(*s_store));
        return false;
    }
#else
    s_store = calloc(1, sizeof(*s_store));
    if (!s_store) return false;
#endif
    return true;
}

bool js8_chat_init(void)
{
    LOCK();
    bool ok = chat_init();
    UNLOCK();
    return ok;
}

void js8_chat_clear(void)
{
    LOCK();
    if (s_store) memset(s_store, 0, sizeof(*s_store));
    UNLOCK();
}

/* Index into msg[] of the i-th newest, or -1. */
static int idx_newest(int i)
{
    if (!s_store || i < 0 || i >= s_store->n) return -1;
    int k = s_store->head - 1 - i;
    while (k < 0) k += JS8_CHAT_MAX_MSGS;
    return k;
}

static bool same_run(const js8_chat_msg_t *a, const js8_chat_msg_t *b)
{
    /* The audio offset of a run drifts by a few Hz between slots - the
     * candidate search does not land on the same bin every time - so the
     * frequency is matched with the same tolerance js8_reasm uses rather than
     * exactly. Without it a growing message becomes several messages. */
    const int TOL_HZ = 15;
    int d = a->freq_hz - b->freq_hz;
    if (d < 0) d = -d;
    /* ⛔ THE SUBMODE IS PART OF THE KEY (T132). Two stations on different JS8
     * speeds can transmit in the same slot at the same audio offset and have
     * nothing to do with each other; without this the duty-cycled alternate
     * decode would silently OVERWRITE the primary submode's message with a
     * different station's text, and the page would show one row that had
     * never been sent by anybody. */
    if (a->proto != b->proto) return false;
    if (a->mine != b->mine) return false;
    return a->first_utc == b->first_utc && d <= TOL_HZ;
}

static void chat_add(const js8_chat_msg_t *m)
{
    if (!s_store || !m) return;

    /* Update in place if this run is already held. Walk newest first: a run
     * being extended was almost certainly the last thing written. */
    for (int i = 0; i < s_store->n; i++) {
        int k = idx_newest(i);
        if (k < 0) break;
        if (s_store->msg[k].kind != m->kind) continue;
        if (!same_run(&s_store->msg[k], m)) continue;
        /* ⛔ THE BAND STAMP SURVIVES THE UPSERT. This assignment replaces the
         * whole struct, so the caller's current dial would overwrite the one
         * the run started on - and a run that straddles a band change would
         * then be filed under wherever the dial ended up. Keep the first
         * stamp; it is the run's identity, like first_utc. */
        uint32_t keep_dial = s_store->msg[k].dial_hz;
        char     keep_band[sizeof(s_store->msg[k].band)];
        memcpy(keep_band, s_store->msg[k].band, sizeof(keep_band));
        s_store->msg[k] = *m;
        if (keep_dial || keep_band[0]) {
            s_store->msg[k].dial_hz = keep_dial;
            memcpy(s_store->msg[k].band, keep_band, sizeof(keep_band));
        }
        return;
    }

    s_store->msg[s_store->head] = *m;
    s_store->head = (s_store->head + 1) % JS8_CHAT_MAX_MSGS;
    if (s_store->n < JS8_CHAT_MAX_MSGS) s_store->n++;
}

void js8_chat_add(const js8_chat_msg_t *m)
{
    LOCK();
    chat_add(m);
    UNLOCK();
}

void js8_chat_tick(int64_t now_utc, int quiet_s)
{
    LOCK();
    for (int i = 0; s_store && i < s_store->n; i++) {
        int k = idx_newest(i);
        if (k < 0) break;
        if (!s_store->msg[k].active) continue;
        if (now_utc - s_store->msg[k].last_utc >= quiet_s)
            s_store->msg[k].active = false;
    }
    UNLOCK();
}

int js8_chat_count(void)
{
    return s_store ? s_store->n : 0;
}

bool js8_chat_at(int i, js8_chat_msg_t *out)
{
    LOCK();
    int k = idx_newest(i);
    bool ok = (k >= 0 && out);
    if (ok) *out = s_store->msg[k];
    UNLOCK();
    return ok;
}

/* `call` as a whole word in `text`: OZ1LAV is not in OZ1LAVX or OZ1LAV/P. */
static bool text_names(const char *text, const char *call)
{
    const size_t n = strlen(call);
    for (const char *p = text; (p = strstr(p, call)) != NULL; p++) {
        const char a = (p == text) ? ' ' : p[-1], b = p[n];
        const bool la = isalnum((unsigned char)a) || a == '/';
        const bool lb = isalnum((unsigned char)b) || b == '/';
        if (!la && !lb) return true;
    }
    return false;
}

int js8_chat_copy(const char *sel, js8_chat_msg_t *out, int max)
{
    if (!out || max <= 0) return 0;
    int n = js8_chat_count();
    if (n > max) n = max;
    int have = 0;
    for (int i = 0; i < n; i++) {
        js8_chat_msg_t m;
        if (!js8_chat_at(i, &m)) continue;
        if (sel && sel[0] &&
            !(m.mine ? text_names(m.text, sel) : strcmp(m.sender, sel) == 0))
            continue;
        out[have++] = m;
    }
    return have;
}
