#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A steady test carrier for Antenna Tune and the SWR sweep, made in DiGi mode
 * (TX; + TA1500;) at low power, for QMX firmware where the radio's own SWR
 * Tune mode (MD8;) gives no RF.
 *
 * MEASURED 2026-12-29, QMX 1_05_001, dummy load: MD8; answers PC00; and an
 * empty SW; at every Tune % and PA voltage. TX; + TA1500; in DiGi gave 1.9 W
 * and SWR 1.14 on the same load, valid 110 ms after key-down.
 *
 * A SESSION lowers Max. PA voltage once, enters DiGi, and puts both back at
 * the end. The voltage is stored in the radio's EEPROM, so it is written once
 * per session and never per sweep point. The original value is also recorded
 * in NVS: a reset during a session does not leave the radio at low power.
 *
 * The carrier is at dial + TUNE_CARRIER_TONE_HZ. */
#define TUNE_CARRIER_TONE_HZ 1500u

typedef enum {
    TUNE_CAR_OFF = 0,
    TUNE_CAR_PREPARING,   /* PA voltage and mode on their way, nothing keyed */
    TUNE_CAR_READY,       /* prepared, not keyed */
    TUNE_CAR_KEYED,
    TUNE_CAR_CLOSING,     /* unkeyed, mode and PA voltage on their way back */
} tune_carrier_state_t;

/* True when this radio needs this carrier in place of MD8;. */
bool tune_carrier_needed(void);

/* Start a session. key_now: key as soon as the radio is ready (Antenna Tune);
 * otherwise each tune_carrier_key(true) makes one key-down (sweep).
 * max_key_ms ends the session if one key-down lasts longer.
 * band_hz picks the calibrated low-power voltage. */
bool tune_carrier_start(const char *what, uint32_t band_hz, bool key_now,
                        uint32_t max_key_ms, char *err, size_t err_len);
void tune_carrier_key(bool down);
void tune_carrier_stop(void);          /* any task; returns at once */

tune_carrier_state_t tune_carrier_state(void);
bool tune_carrier_tuning(void);        /* an Antenna Tune session, not yet stopping */
int  tune_carrier_left_s(void);        /* seconds until the time limit unkeys */
bool tune_carrier_active(void);        /* a session exists, also while closing */

/* Why the last session ended by itself. "" = it was stopped normally. */
const char *tune_carrier_error(void);
