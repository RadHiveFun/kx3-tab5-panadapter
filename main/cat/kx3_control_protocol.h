#pragma once
#include <stdint.h>

/* Device-recipient vendor EP0 requests. All wire words are little endian.
 * No extra USB interface or endpoint; transparent CDC remains CAT only. */
#define KX3_CTL_INDEX 0x4b58
#define KX3_CTL_VERSION 2
#define KX3_CTL_GET 0x50
#define KX3_CTL_COMMAND 0x51
#define KX3_CTL_FIRMWARE_GET 0x52 /* read-only, wValue selects a 32-byte field */
#define KX3_CTL_COMPAT 1u /* DTR = PTT, RTS = straight CW */
#define KX3_CTL_AMP 2u
#define KX3_CTL_AUTO 4u /* status: autonomous amplifier mode enabled */
#define KX3_CTL_AUTO_READY 8u
#define KX3_CTL_AUTO_BLOCKED 16u
#define KX3_CAP_DIRECT_LINES 8u /* capabilities: plain CDC DTR/PTT and RTS/CW */
#define KX3_CAP_FIRMWARE_INFO 16u
#define KX3_FIRMWARE_FIELD_BYTES 32u
enum {
    KX3_FW_VERSION, KX3_FW_ELF_SHA256, KX3_FW_PRODUCT, KX3_FW_BUILD,
    KX3_FW_FIELD_COUNT
};
#define KX3_CTL_LEASE_MS 2000u
#define KX3_CTL_CAT_MS 3000u
enum {
    KX3_CMD_DISARM, KX3_CMD_ARM, KX3_CMD_HEARTBEAT,
    KX3_CMD_PREPARE, KX3_CMD_RELEASE, KX3_CMD_PTT,
    KX3_CMD_CONFIG, KX3_CMD_BAND_TEST, KX3_CMD_AUTO_MODE
};
enum {
    KX3_FAULT_NONE, KX3_FAULT_USB, KX3_FAULT_LEASE,
    KX3_FAULT_CAT, KX3_FAULT_EARLY_CW, KX3_FAULT_UNPREPARED_TX,
    KX3_FAULT_LIMIT
};
enum { KX3_OUT_PTT = 1, KX3_OUT_CW = 2, KX3_OUT_AMP = 4, KX3_OUT_READY = 8 };
enum { KX3_IDLE, KX3_SETTLING, KX3_LEAD, KX3_READY, KX3_TAIL };
#define KX3_BANDS 11
#define KX3_NO_BAND 255u
typedef struct {
    uint32_t fullscale_mv, lead_ms, tail_ms, band_mv[KX3_BANDS];
} kx3_control_config_t;
typedef struct {
    uint32_t version, capabilities, armed, fault, outputs, band, target_mv,
             duty, tx_hz, cat_age_ms, lease_ms, phase, sense_tx, lines;
} kx3_control_status_t;
_Static_assert(sizeof(kx3_control_status_t)==56,"EP0 status must fit CDC host's 64 byte control buffer including setup");
