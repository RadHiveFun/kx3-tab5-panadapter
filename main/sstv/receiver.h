#pragma once
#include "decoder.h"
#include "tuning.h"
#include <stdbool.h>

typedef struct {
    sstv_info_t picture;
    uint32_t frame;
    bool receiving, tuning;
    // Copied with the picture metadata so both displays see the same VIS code.
    char message[40];
} sstv_status_t;

bool sstv_rx_open(void);
void sstv_rx_close(void);
void sstv_rx_clear(void);
// One tuning route for LVGL and the web UI. A confirmation is scoped to
// the frame the operator saw. NULL means accepted or already tuned.
#define SSTV_CONFIRM_STOP "Confirm stopping this picture"
const char *sstv_rx_tune(sstv_channel_t channel, uint32_t frame, bool confirmed);
sstv_step_t sstv_rx_poll_tune(int64_t reply_us, int *value);
unsigned sstv_radio_mode(void);
unsigned sstv_manual_mode(uint32_t hz);
unsigned sstv_channels(unsigned group, sstv_channel_t *list);
const char *sstv_save_channel(uint32_t expected_hz, unsigned expected_mode);
void sstv_rx_push(const int16_t *iq, size_t pairs);
// Caller owns the output. A changed frame restarts at row zero. No lock is
// held while the caller paints, saves or sends the result.
unsigned sstv_rx_read(sstv_status_t *status, uint32_t frame, unsigned first,
                      uint16_t *pixels, unsigned capacity_rows);
