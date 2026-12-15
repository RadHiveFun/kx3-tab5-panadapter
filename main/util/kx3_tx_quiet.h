#pragma once

#include <stdbool.h>
#include "kx3_port.h"

#if KX3_PORT_FT8_TX_ENABLED && defined(ESP_PLATFORM)
// Strictly the live FT8/FT4/JS8 PCM burst. Only this flag may suppress RX samples.
bool kx3_tx_quiet_active(void);
// Also covers an imminent FT8/FT4/JS8 slot or an RTTY over. Optional work only.
bool kx3_tx_defer_background(void);
#else
static inline bool kx3_tx_quiet_active(void) { return false; }
static inline bool kx3_tx_defer_background(void) { return false; }
#endif
