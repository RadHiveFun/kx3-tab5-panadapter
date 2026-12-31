#include "kx3_port.h"
#if KX3_PORT_RECEIVE_ONLY
#include "kx3_release.h"
#include "cJSON.h"
#include <string.h>
#include <stdio.h>

// Both products have the upstream ESP-IDF project name qmx_panadapter.
// Identify KX3 independently in the IDF custom descriptor immediately after
// esp_app_desc_t. Keep this string and the USB package validator in sync.
#ifdef ESP_PLATFORM
__attribute__((section(".rodata_custom_desc"), used))
#endif
const char kx3_ota_target[] = KX3_OTA_TARGET;

// Only canonical stable tags are eligible. A missing -rN means revision 0.
static bool parse_version(const char *p, unsigned v[4])
{
    if (!p || *p++ != 'v') return false;
    for (int i = 0; i < 4; ++i) {
        if (i == 3) {
            if (!*p) { v[3] = 0; return true; }
            if (*p++ != '-' || *p++ != 'r') return false;
        } else if (i && *p++ != '.') return false;
        const char *start = p;
        unsigned n = 0;
        while (*p >= '0' && *p <= '9') {
            if (p - start >= 4) return false;
            n = n * 10 + (*p++ - '0');
        }
        if (start == p || (*start == '0' && p - start > 1) || (i == 3 && !n)) return false;
        v[i] = n;
    }
    return !*p;
}

void kx3_release_label(const char *version, char *out, size_t len)
{
    // v2.5.1 clients require an exact match between feed, tag and app ID.
    // Keep old releases and non-release builds verbatim.
    unsigned v[4];
    if (parse_version(version, v) && v[3])
        snprintf(out, len, "v%u.%u.%u-KX3-r%u", v[0], v[1], v[2], v[3]);
    else
        snprintf(out, len, "%s", version ? version : "");
}

static bool newer_than(const unsigned next[4], const unsigned cur[4])
{
    for (int i = 0; i < 4; i++)
        if (next[i] != cur[i]) return next[i] > cur[i];
    return false;
}

bool kx3_release_newer(const char *candidate, const char *running)
{
    unsigned cur[4], next[4];
    return parse_version(running, cur) && parse_version(candidate, next) && newer_than(next, cur);
}

static int hex_digit(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

bool kx3_release_parse(const char *text, size_t len, const char *running,
                       kx3_release_t *out, bool *newer)
{
    unsigned cur[4], next[4];
    if (!text || !len || len > KX3_MANIFEST_MAX || !parse_version(running, cur)) return false;
    // Bound cJSON recursion and reject embedded NULs, escaped field names
    // and extra payloads. This channel has just four flat, printable fields.
    if (text[0] != '{' || memchr(text, 0, len) || memchr(text, '\\', len) ||
        memchr(text, '[', len) || memchr(text + 1, '{', len - 1)) return false;
    const char *end = NULL;
    cJSON *j = cJSON_ParseWithLengthOpts(text, len, &end, false);
    if (!j) return false;
    bool ok = false;
    while (end < text + len && strchr(" \r\n\t", *end)) end++;
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(j, "size");
    const char *tag = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "version"));
    const char *target = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "target"));
    const char *sha = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "sha256"));
    if (end != text + len || !cJSON_IsObject(j) || cJSON_GetArraySize(j) != 4 ||
        !target || strcmp(target, kx3_ota_target) || !parse_version(tag, next) ||
        !sha || strlen(sha) != 64 || !cJSON_IsNumber(size) ||
        size->valuedouble != size->valueint ||
        size->valueint < (int)(KX3_PACKAGE_PREFIX + KX3_APP_HEADER + 32) ||
        size->valueint > (int)(KX3_PACKAGE_PREFIX + 0x6d0000)) goto done;
    kx3_release_t release = { .size = (uint32_t)size->valueint };
    for (size_t i = 0; i < 32; i++) {
        int hi = hex_digit(sha[2*i]), lo = hex_digit(sha[2*i+1]);
        if (hi < 0 || lo < 0) goto done;
        release.sha256[i] = (uint8_t)((hi << 4) | lo);
    }
    strcpy(release.version, tag);  // 4 x four digits and separators fit in 24 bytes
    *out = release;
    *newer = newer_than(next, cur);
    ok = true;
done:
    cJSON_Delete(j);
    return ok;
}

bool kx3_release_url(const char *version, char *out, size_t len)
{
    unsigned v[4];
    if (!parse_version(version, v)) return false;
    int n = snprintf(out, len, KX3_OTA_BASE "refs/tags/%s/firmware/kx3-tab5-%s.kx3",
                     version, version);
    return n > 0 && (size_t)n < len;
}

bool kx3_release_header(const uint8_t *app, size_t len, const char *version)
{
    // ESP32-P4 image + segment headers, then the fixed 256-byte IDF descriptor.
    return len >= KX3_APP_HEADER && app[0] == 0xe9 && app[12] == 0x12 &&
           app[13] == 0 && app[23] == 1 && !memcmp(app+32, "\x32\x54\xcd\xab", 4) &&
           strlen(version) < 32 && !strncmp((const char *)app+48, version, 32) &&
           !memcmp(app+80, "qmx_panadapter", sizeof("qmx_panadapter")) &&
           !memcmp(app+288, kx3_ota_target, sizeof(kx3_ota_target));
}
#endif
