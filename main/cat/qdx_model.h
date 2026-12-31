#pragma once
/* QDX model (2026-11-19): which band set the connected QDX is built for.
 *
 * VN; answers "a QDX" for every variant, so the radio cannot tell us. The
 * operator says it once in settings, and the TX band limit
 * (cat_qdx_tx_band_ok) keys only inside that model's output filters.
 * Receive is NOT limited by this - a QDX tunes and decodes far outside its
 * bands (WWV on 10 MHz worked), and RX is never refused.
 *
 * This limit is about the HARDWARE (what the filters pass). Legality is the
 * region band guard's job (tx_band_guard_allows), which runs after this at
 * the keying site. Both must pass.
 *
 * Static inline, like port_a_mode in settings.h: settings.c, config_io.c,
 * webserver.c, ui.c and test/qdx_model_harness.c all need the same table and
 * rules, and the harness must not link NVS.
 *
 * ⛔ The stored values are persisted in NVS - never renumber. Add new ones
 * at the end. 0 = low band is the default, so an upgrade keeps exactly the
 * limit this build had before the setting existed. */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>

typedef enum {
    QDX_MODEL_LOW  = 0,   /* five-band 80/60/40/30/20 m (default) */
    QDX_MODEL_HIGH = 1,   /* six-band 20/17/15/12/11/10 m */
    /* QDX-M monoband: QDX_MODEL_MONO_FIRST + index into k_qdx_bands. */
    QDX_MODEL_MONO_FIRST = 2,
} qdx_model_base_t;

typedef struct {
    const char *name;     /* "80" ... "10" */
    uint32_t    lo, hi;   /* Hz, the widest edges of any region */
    bool        low, high;/* in the low-band / high-band set */
    bool        mono;     /* offered as a QDX-M band */
} qdx_band_t;

/* Index order is persisted through QDX_MODEL_MONO_FIRST + i: append only.
 * Inside a function, not at file scope, so a file that includes this header
 * without using the table gets no unused-variable warning. */
#define QDX_BAND_COUNT 10
static inline const qdx_band_t *qdx_bands(void)
{
    static const qdx_band_t k[] = {
        { "80",  3500000u,  4000000u, true,  false, true  },
        { "60",  5250000u,  5450000u, true,  false, true  },  /* the region guard decides the rest */
        { "40",  7000000u,  7300000u, true,  false, true  },
        { "30", 10100000u, 10150000u, true,  false, true  },
        { "20", 14000000u, 14350000u, true,  true,  true  },
        { "17", 18068000u, 18168000u, false, true,  true  },
        { "15", 21000000u, 21450000u, false, true,  true  },
        { "12", 24890000u, 24990000u, false, true,  true  },
        /* 11 m is in the high-band QDX's filters, but it is not an amateur band:
         * the region guard refuses any TX there. Not offered as a QDX-M. */
        { "11", 26965000u, 27405000u, false, true,  false },
        { "10", 28000000u, 29700000u, false, true,  true  },
    };
    _Static_assert(sizeof k / sizeof k[0] == QDX_BAND_COUNT, "QDX_BAND_COUNT");
    return k;
}
#define QDX_MODEL_MAX  (QDX_MODEL_MONO_FIRST + QDX_BAND_COUNT - 1)

static inline bool qdx_model_valid(uint8_t m)
{
    if (m == QDX_MODEL_LOW || m == QDX_MODEL_HIGH) return true;
    if (m < QDX_MODEL_MONO_FIRST || m > QDX_MODEL_MAX) return false;
    return qdx_bands()[m - QDX_MODEL_MONO_FIRST].mono;
}

/* Anything not a model this build knows resolves to low band - the limit
 * every build before this setting had. */
static inline uint8_t qdx_model_normalize(uint8_t raw)
{
    return qdx_model_valid(raw) ? raw : (uint8_t)QDX_MODEL_LOW;
}

static inline bool qdx_model_has_band(uint8_t model, size_t i)
{
    model = qdx_model_normalize(model);
    if (i >= QDX_BAND_COUNT) return false;
    if (model == QDX_MODEL_LOW)  return qdx_bands()[i].low;
    if (model == QDX_MODEL_HIGH) return qdx_bands()[i].high;
    return i == (size_t)(model - QDX_MODEL_MONO_FIRST);
}

/* True if the whole of lo..hi lies inside ONE of the model's bands. */
static inline bool qdx_model_tx_band_ok(uint8_t model, uint32_t lo_hz, uint32_t hi_hz)
{
    if (hi_hz < lo_hz) return false;
    for (size_t i = 0; i < QDX_BAND_COUNT; i++)
        if (qdx_model_has_band(model, i) &&
            lo_hz >= qdx_bands()[i].lo && hi_hz <= qdx_bands()[i].hi)
            return true;
    return false;
}

/* Config-file / API form: "low", "high", "m80", "m60", ... "m10". */
static inline const char *qdx_model_str(uint8_t model)
{
    static const char *const k_mono[] = {
        "m80", "m60", "m40", "m30", "m20", "m17", "m15", "m12", "m11", "m10",
    };
    _Static_assert(sizeof k_mono / sizeof k_mono[0] == QDX_BAND_COUNT,
                   "k_mono must match qdx_bands()");
    model = qdx_model_normalize(model);
    if (model == QDX_MODEL_LOW)  return "low";
    if (model == QDX_MODEL_HIGH) return "high";
    return k_mono[model - QDX_MODEL_MONO_FIRST];
}

/* Operator-facing form, for the drawer, the web page and refusal messages. */
static inline const char *qdx_model_label(uint8_t model)
{
    static const char *const k_mono[] = {
        "QDX-M 80 m", "QDX-M 60 m", "QDX-M 40 m", "QDX-M 30 m", "QDX-M 20 m",
        "QDX-M 17 m", "QDX-M 15 m", "QDX-M 12 m", "QDX-M 11 m", "QDX-M 10 m",
    };
    _Static_assert(sizeof k_mono / sizeof k_mono[0] == QDX_BAND_COUNT,
                   "k_mono must match qdx_bands()");
    model = qdx_model_normalize(model);
    if (model == QDX_MODEL_LOW)  return "QDX 80-20 m";
    if (model == QDX_MODEL_HIGH) return "QDX 20-10 m";
    return k_mono[model - QDX_MODEL_MONO_FIRST];
}

/* Decode a config-file / API value. Returns false (and leaves *out alone)
 * for anything it does not recognise, so a typo never silently changes
 * which bands can key. */
static inline bool qdx_model_parse(const char *val, uint8_t *out)
{
    if (!val || !out) return false;
    for (uint8_t m = 0; m <= QDX_MODEL_MAX; m++) {
        if (!qdx_model_valid(m)) continue;
        if (strcasecmp(val, qdx_model_str(m)) == 0) { *out = m; return true; }
    }
    return false;
}
