#pragma once

#include <stddef.h>
#include <stdint.h>

#define SSTV_MAX_WIDTH 800
#define SSTV_MAX_HEIGHT 616
#define SSTV_IQ_RATE 48000

typedef enum {
    SSTV_WAIT, SSTV_HEADER, SSTV_RECEIVING, SSTV_COMPLETE,
    SSTV_UNSUPPORTED, SSTV_LOST
} sstv_state_t;

typedef struct {
    sstv_state_t state;
    unsigned vis, width, height, rows;
    int offset_hz;
    const char *name;
} sstv_info_t;

typedef struct sstv_decoder sstv_decoder_t;
// Archive readers must use the same mode names and dimensions as the decoder.
sstv_info_t sstv_format(unsigned vis);
// A header announces a fresh picture with zero rows. Each following callback
// supplies one or two complete RGB565 rows, valid only during the callback.
typedef void (*sstv_publish_t)(const sstv_info_t *info, const uint16_t *pixels,
                               unsigned rows, void *context);
size_t sstv_decoder_size(void);
void sstv_decoder_init(sstv_decoder_t *d, int dial_iq_hz,
                       sstv_publish_t publish, void *context);
void sstv_decoder_init_lsb(sstv_decoder_t *d, int dial_iq_hz,
                           sstv_publish_t publish, void *context);
// The phone speaker and room add echoes absent from the KX3 I/Q path.
void sstv_decoder_init_mic(sstv_decoder_t *d, sstv_publish_t publish, void *context);
void sstv_decoder_feed(sstv_decoder_t *d, const int16_t *iq, size_t pairs);
