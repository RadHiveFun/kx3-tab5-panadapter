#pragma once

#include "audio.h"
#include "ft8/constants.h"

/* Explicit mapping: a newly added upstream mode must never silently transmit
 * FT8 audio. Encoding, slot timing and USB waveform must agree. */
static inline bool kx3_ftx_protocol(ftx_protocol_t protocol,
                                     audio_tx_digital_protocol_t *out)
{
    switch (protocol) {
    case FTX_PROTOCOL_FT8: *out = AUDIO_TX_DIGITAL_FT8; return true;
    case FTX_PROTOCOL_FT4: *out = AUDIO_TX_DIGITAL_FT4; return true;
    case FTX_PROTOCOL_JS8: *out = AUDIO_TX_DIGITAL_JS8; return true;
    case FTX_PROTOCOL_JS8_FAST: *out = AUDIO_TX_DIGITAL_JS8_FAST; return true;
    case FTX_PROTOCOL_JS8_TURBO: *out = AUDIO_TX_DIGITAL_JS8_TURBO; return true;
    case FTX_PROTOCOL_JS8_SLOW: *out = AUDIO_TX_DIGITAL_JS8_SLOW; return true;
    default: return false;
    }
}

/* A late JS8 arm must wait for the next slot instead of being consumed by
 * the executor's last-moment refusal. Submode changes can also leave the RX
 * loop briefly carrying a boundary from the previous protocol's grid. */
static inline bool kx3_ftx_slot_fits(ftx_protocol_t protocol,
                                     int64_t slot_start_ms, int64_t now_ms)
{
    if (!ftx_protocol_is_js8(protocol)) return true;
    const int period_ms = ftx_protocol_slot_ms(protocol);
    if (slot_start_ms % period_ms != 0 || now_ms < slot_start_ms) return false;
    const int64_t nominal = slot_start_ms + ftx_protocol_start_delay_ms(protocol);
    const int64_t start = now_ms > nominal ? now_ms : nominal;
    return start + FT8_NN * ftx_protocol_symbol_period_us(protocol) / 1000 + 500
           <= slot_start_ms + period_ms;
}
