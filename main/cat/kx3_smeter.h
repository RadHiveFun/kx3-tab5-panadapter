#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Portable receive-meter decoder. The caller serializes access. Values are
 * relative to S9, NOT calibrated antenna-input dBm. See Elecraft G5, SM/K3.
 * Basic SM has coarser resolution than the front-panel meter. */
#define KX3_SMETER_MAX_AGE_MS 1500U
typedef struct {
    int k3_mode;                 /* -1 unknown, 0 basic, 1 extended */
    int raw;
    int sample_mode;
    bool have_rx_state;
    bool transmitting;
    uint32_t mode_at_ms, rx_at_ms, sample_at_ms;
} kx3_smeter_t;

typedef struct {
    bool valid;
    int raw;
    int k3_mode;
    uint32_t age_ms;
    float db_above_s9;
} kx3_smeter_reading_t;

void kx3_smeter_reset(kx3_smeter_t *meter);
void kx3_smeter_rx_state(kx3_smeter_t *meter, bool tx, uint32_t now_ms);
/* True if this is a meter-protocol frame (including a rejected malformed one). */
bool kx3_smeter_consume(kx3_smeter_t *meter, const char *msg, size_t len,
                       uint32_t now_ms);
void kx3_smeter_read(const kx3_smeter_t *meter, uint32_t now_ms,
                    bool link_active, kx3_smeter_reading_t *out);
int kx3_smeter_bar_value(const kx3_smeter_reading_t *reading);
