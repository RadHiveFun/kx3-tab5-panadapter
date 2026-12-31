#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* SWR against frequency (F47). ⛔ IT TRANSMITS: one short tune carrier per
 * point. Every point passes tx_band_guard_allows() before the key goes down.
 *
 * One engine for both screens. The Tab5 window (ui/swr_sweep_view.c) and the
 * web UI only start, stop and draw; all CAT traffic is in swr_sweep.c. */

#define SWR_SWEEP_MAX_PTS 61

typedef enum {
    SWR_SWEEP_IDLE = 0,
    SWR_SWEEP_RUNNING,
    SWR_SWEEP_DONE,
    SWR_SWEEP_STOPPED,
    SWR_SWEEP_FAILED,
} swr_sweep_state_t;

typedef struct {
    swr_sweep_state_t state;
    uint32_t lo_hz, hi_hz, step_hz;
    int      n;          /* points in this sweep */
    int      done;       /* points measured so far */
    bool     keyed;      /* transmitting right now */
    uint32_t seq;        /* counts starts */
    uint16_t swr_x100[SWR_SWEEP_MAX_PTS];  /* 0 = no reading */
    char     msg[112];   /* why it failed, else "" */
} swr_sweep_t;

/* From the LVGL task, once at boot: creates the timer that does the work. */
void swr_sweep_init(void);

/* Licensed bands of the operator's region. idx -1 = the band the dial is in.
 * Returns the index used (lo, hi, name filled), or -1 if there is none. */
int  swr_sweep_band(int idx, uint32_t *lo_hz, uint32_t *hi_hz, const char **name);
int  swr_sweep_band_count(void);

/* What part of the band to sweep. The segments are the coarse band plan's. */
typedef enum {
    SWR_RANGE_ALL = 0,
    SWR_RANGE_CW,
    SWR_RANGE_DIGI,
    SWR_RANGE_PHONE,
    SWR_RANGE_CUSTOM,
} swr_range_t;

/* First and last frequency of the CARRIER for a choice, kept 1 kHz inside the
 * band. Custom takes from/to (0 = the band's end). band -1 = the dial's band.
 * Returns the band index, or -1 if there is no band or it has no such segment. */
int  swr_sweep_resolve(int band, swr_range_t range, uint32_t from_hz, uint32_t to_hz,
                       uint32_t *first_hz, uint32_t *last_hz);
bool swr_sweep_has_range(int band, swr_range_t range);
/* The band that holds a frequency, or -1. */
int  swr_sweep_band_of(uint32_t freq_hz);

/* Step sizes that fit a range. 0 means "choose for me" (default_step);
 * next_step() cycles 0, then every step that fits, then 0 again. */
uint32_t swr_sweep_default_step(uint32_t lo_hz, uint32_t hi_hz);
uint32_t swr_sweep_next_step(uint32_t lo_hz, uint32_t hi_hz, uint32_t step_hz);

int      swr_sweep_points(uint32_t lo_hz, uint32_t hi_hz, uint32_t step_hz);
uint32_t swr_sweep_freq_at(const swr_sweep_t *s, int i);

/* first/last are sweep points (see swr_sweep_resolve), step 0 = automatic.
 * The Tab5 speaker is muted until the sweep ends. Any task. */
bool swr_sweep_start(uint32_t first_hz, uint32_t last_hz, uint32_t step_hz,
                     char *err, size_t err_len);
/* Any task. Never refused. */
void swr_sweep_stop(void);
bool swr_sweep_running(void);
void swr_sweep_get(swr_sweep_t *out);
/* Set the dial to a point of the graph. Does not transmit. */
bool swr_sweep_tune_to(uint32_t freq_hz);
