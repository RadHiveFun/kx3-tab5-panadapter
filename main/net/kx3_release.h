#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// Signed .kx3 only. The previous v1 feed described a merged USB image.
#define KX3_OTA_TARGET "radhive-kx3-tab5-v2"
#define KX3_OTA_BASE "https://raw.githubusercontent.com/RadHiveFun/kx3-tab5-panadapter/"
#define KX3_OTA_FEED KX3_OTA_BASE "main/firmware/latest.json"
#define KX3_OTA_META       44u  // magic, little-endian app size, app SHA-256
#define KX3_OTA_ENVELOPE  128u  // metadata, DER length, signature, zero padding
#define KX3_PACKAGE_PREFIX (KX3_OTA_ENVELOPE + 32u)  // plus partition table SHA-256
#define KX3_TABLE_OFFSET   0x8000u
#define KX3_TABLE_BYTES    0xc00u
#define KX3_APP_HEADER     (288 + sizeof(KX3_OTA_TARGET))
#define KX3_MANIFEST_MAX   512

typedef struct {
    char version[24];
    uint32_t size;
    uint8_t sha256[32];
} kx3_release_t;

// Presentation only. Always use the original version for OTA and confirmation.
void kx3_release_label(const char *version, char *out, size_t len);
bool kx3_release_newer(const char *candidate, const char *running);
bool kx3_release_parse(const char *text, size_t len, const char *running,
                       kx3_release_t *out, bool *newer);
bool kx3_release_url(const char *version, char *out, size_t len);
bool kx3_release_header(const uint8_t *app, size_t len, const char *version);
