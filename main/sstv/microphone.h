#pragma once
#include "kx3_port.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if KX3_PORT_RECEIVE_ONLY
// The Tab5's capture port and the USB host are mutually exclusive at boot.
// The session is armed from the local SSTV page only, never from a saved setting.
void sstv_mic_boot(void);
bool sstv_mic_active(void);
bool sstv_mic_restart(void);
void sstv_mic_open(void);
int sstv_mic_peak_dbfs(void);
// Positive = selected codec input, 0 = original slot-only path, -1 = not ready.
int sstv_mic_input(void);
size_t sstv_mic_read(const int16_t **iq, const char **error);
bool sstv_mic_spectrum(uint8_t *levels, float *work);
#else
static inline bool sstv_mic_active(void) { return false; }
#endif
