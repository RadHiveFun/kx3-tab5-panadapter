#pragma once
/* RTTY receive on the device - R005 (TODO-RTTY.md).
 *
 * Uses its own mixer/decimator on the full 48 kHz I/Q stream, feeding 6 kHz
 * complex baseband to rtty_demod inside rx_audio_task (core 1). No extra task.
 *
 * The signal is given as an RF offset from the dial, Hz: the tone CENTRE as
 * it would sound in USB audio (e.g. 1423 for tones at 1338/1508). Mark is the
 * higher RF tone unless `reverse`. This does not depend on the radio's mode -
 * the QMX streams the same I/Q whatever mode it is in. KX3 uses its existing
 * normalized I/Q orientation and shared CW/IS/RIT frequency mapping. It does
 * not need the radio's text decoder.
 *
 * Output: decoded text in a ring and on the serial log, one "rtty: rx:" line
 * per received line. RX only - nothing here can key. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "feat/navtex_msg.h"

/* KX3 AFSK A displays the RF MARK on its VFO. Audio increases toward
 * lower RF on LSB. Keep the decoder, waterfall and log in signed RF offsets. */
#define KX3_RTTY_DEFAULT_PITCH 915
int rtty_rx_mark_pitch_hz(void);
static inline float kx3_rtty_audio_hz(int mark_pitch, float rf_offset)
{
    return mark_pitch - rf_offset;
}

#define RTTY_OFFSET_MIN_HZ (-3000)
#define RTTY_OFFSET_MAX_HZ 4500

typedef struct {
    bool  on;
    int   offset_hz;     /* tone centre, RF offset from the dial */
    bool  reverse;
    float baud;          /* 45.45 default (R011) */
    float shift_hz;      /* 170 default */
    bool  afc;           /* AFC + acquisition, +/-150 Hz */
    bool  squelch;
    int   mark_pitch_hz; /* KX3 radio MARK audio pitch in Hz */
    bool  auto_mode;     /* R028: speed, shift and reverse follow the signal */
} rtty_rx_cfg_t;

typedef struct {
    rtty_rx_cfg_t cfg;
    float    sig_lvl;       /* smoothed conf, 0..1; squelch opens at RTTY_SQ_OPEN */
    float    sq_open_lvl;   /* that threshold, for drawing the tick */
    bool     present;
    bool     paused_for_tx;
    float    mark_lvl, space_lvl;   /* tone envelopes, arbitrary units */
    float    mark_db, space_db;     /* each tone over the noise floor, dB */
    float    afc_hz;        /* AFC + acquisition offset in force */
    bool     afc_held;      /* R026: a station was decoded since the tap, so afc_hz
                             * sits on it; false = any offset is acquisition alone */
    uint32_t chars;         /* characters printed since the decoder (re)started */
    uint32_t acq_jumps;
    /* R028 estimator (only while cfg.auto_mode): what it hears now. Applied
     * to cfg after RTTY_AUTO_HOLD_S seconds of the same verdict. */
    bool     auto_ok;
    float    auto_baud, auto_shift;
    bool     auto_reverse;
    /* R028 estimator internals, for the API (development): see rtty_auto.h */
    bool     auto_run, auto_shift_ok, auto_baud_ok;
    float    auto_pair_db, auto_pair_centre;
    int      auto_runs;
    float    auto_score[4];
    uint16_t auto_hist[2][64];   /* rtty_auto_t.hist, copied */
    /* Development: the decoder's own counters (rtty_demod_t) */
    uint32_t dem_chars, dem_framing, dem_false_start, dem_unlock, dem_grid;
    float    fs_hz;         /* rate the demod runs at; 0 = not fed yet */
} rtty_rx_status_t;

/* The current settings (defaults before the first apply). */
/* The R011 defaults (the one copy) - config_io fills a fresh file from it. */
void rtty_rx_defaults(rtty_rx_cfg_t *c);
void rtty_rx_get_cfg(rtty_rx_cfg_t *c);

/* Apply settings. Safe from any task; the audio task restarts the decoder on
 * its next frame. Turning on wakes the audio chain. */
void rtty_rx_apply(const rtty_rx_cfg_t *c);

/* F06: after psk31_mode_select(): settings for the variant now running. */
void rtty_rx_reload(void);
#define RTTY_PSK31_AUDIO_HZ 1500

/* Shorthand kept for the web API's first form. */
void rtty_rx_set(bool on, int offset_hz, bool reverse);

bool rtty_rx_is_on(void);

void rtty_rx_status(rtty_rx_status_t *st);

/* Logging + R028 Auto decisions, OFF the audio task (its 4 KB stack fell to
 * 60 B with them on it). Call often from a task with a real stack: the RTTY
 * page's LVGL timer and the web rtty poll do. */
void rtty_rx_service(void);

/* Development: record the next `seconds` of the decoder's exact input (the
 * complex samples rtty_rx_feed gets) into PSRAM, for host replay. */
bool rtty_rx_iqcap_start(float seconds);
/* The recording: interleaved I,Q floats, *n_pairs pairs at *fs_hz. NULL if none. */
const float *rtty_rx_iqcap_data(uint32_t *n_pairs, float *fs_hz, bool *running);

/* Development: run the R028 estimator even with Auto off, applying nothing,
 * so its readout (auto_dbg) can be read. */
void rtty_rx_set_observe(bool on);

/* Copy the last up to n-1 decoded characters into buf, NUL-terminated.
 * Returns the length. */
size_t rtty_rx_text_tail(char *buf, size_t n);

/* Incremental read: characters written since *cursor (a running count),
 * at most n. Advances *cursor; if the ring overran, skips to what is held.
 * Returns the number copied (not NUL-terminated). */
size_t rtty_rx_text_read(uint32_t *cursor, char *buf, size_t n);

/* Forget the text held (the page's Clear). Does not touch the decoder.
 * Bumps rtty_rx_text_clear_gen(), so every surface showing the text can clear
 * its own copy too - a web Clear empties the Tab5 grid and the other way round. */
void rtty_rx_text_clear(void);
uint32_t rtty_rx_text_clear_gen(void);

/* Running count of characters ever written - a reader's cursor starts here. */
uint32_t rtty_rx_text_count(void);

/* F09: the NavTex messages received since boot. Read only. */
const navtex_log_t *rtty_rx_navtex_log(void);

/* Called by rx_audio_task with RTTY's own front end (rtty_fe_run, NOT the audio
 * path's stage 1 - R023). nco_hz is the RF offset from the dial that sits at
 * baseband 0; the front end puts the tone centre there, so it is offset_hz. */
void rtty_rx_feed(const float *re, const float *im, int n, float fs_hz, int nco_hz);

/* Audio task only, on transition from reception to transmission. */
void rtty_rx_tx_gap(void);
