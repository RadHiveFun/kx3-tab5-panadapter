#pragma once

/* KX3 identity remains separate from the upstream QMX product surface.  FT8,
 * FT4 and WSPR use the native KX3 PCM transmitter; inherited QMX
 * TUNE/TA/VFO-B/raw transmit paths remain unavailable because they do not
 * describe KX3 hardware. */
#ifndef KX3_PORT_RECEIVE_ONLY
#define KX3_PORT_RECEIVE_ONLY 1
#endif
#define KX3_PORT_TX_BENCH_ENABLED KX3_PORT_RECEIVE_ONLY
#define KX3_PORT_FT8_TX_ENABLED KX3_PORT_RECEIVE_ONLY
#define KX3_PORT_WSPR_TX_ENABLED KX3_PORT_RECEIVE_ONLY
#define KX3_PORT_JS8_TX_ENABLED KX3_PORT_RECEIVE_ONLY

#define KX3_BRIDGE_VID           0x303A
#define KX3_BRIDGE_PID           0x4010
#define KX3_BRIDGE_CDC_INTERFACE 3
#define KX3_CAT_BAUD_RATE        38400
#define KX3_AUDIO_SAMPLE_RATE    48000
#define KX3_AUDIO_CHANNELS       2
#define KX3_AUDIO_BITS           16
