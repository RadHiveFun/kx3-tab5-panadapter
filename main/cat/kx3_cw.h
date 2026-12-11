/* Elecraft KX3 CW protocol, independent of the QMX TB compatibility parser.
 * Reference: Elecraft Programmer's Reference G5, KS/ML/TB.
 * These helpers are also compiled by the host protocol tests. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define KX3_CW_WPM_MIN 8
#define KX3_CW_WPM_MAX 50
#define KX3_CW_MON_MAX 60
#define KX3_CW_TEXT_MAX 40
#define KX3_CW_TX_CHUNK 24

/* A semicolon would inject another CAT command. Elecraft also interprets
 * < > @ and control-D as commands, not ordinary Morse. Refuse a whole
 * message containing them; never silently turn unsafe input into keying. */
static inline bool kx3_cw_text_valid(const char *text)
{
    if (!text || !*text) return false;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
            (*p >= '0' && *p <= '9') || strchr(" .,?/'()+-=:%*!", *p)) continue;
        return false;
    }
    return true;
}

static inline bool kx3_cw_mode(char digit)
{
    return digit == '3' || digit == '7';
}

/* TB's payload can itself contain ';'. Its rr count owns framing, across
 * arbitrary USB chunks. A malformed header falls back to delimiter framing
 * so the next ordinary CAT response can resynchronise the stream. */
static inline bool kx3_cat_frame_complete(const char *s, size_t len)
{
    if (!len || s[len - 1] != ';') return false;
    if (len >= 5 && s[0] == 'T' && s[1] == 'B' &&
        s[2] >= '0' && s[2] <= '9' &&
        s[3] >= '0' && s[3] <= '9' &&
        s[4] >= '0' && s[4] <= '9') {
        size_t count = (size_t)(s[3] - '0') * 10 + (s[4] - '0');
        if (count <= KX3_CW_TEXT_MAX) return len >= count + 6;
    }
    return true;
}

static inline int kx3_cw_parse_tb(const char *s, size_t len,
                                 char *out, size_t cap, int *pending)
{
    if (!s || !out || !cap) return -1;
    out[0] = '\0';
    if (len < 6 || s[0] != 'T' || s[1] != 'B' ||
        s[2] < '0' || s[2] > '9' || s[3] < '0' || s[3] > '9' ||
        s[4] < '0' || s[4] > '9') return -1;
    size_t count = (size_t)(s[3] - '0') * 10 + (s[4] - '0');
    if (count > KX3_CW_TEXT_MAX || count >= cap || len != count + 6 ||
        s[len - 1] != ';') return -1;
    for (size_t i = 0; i < count; ++i) {
        unsigned char c = (unsigned char)s[5 + i];
        if (c < 32 || c > 126) return -1;
    }
    memcpy(out, s + 5, count);
    out[count] = '\0';
    if (pending) *pending = s[2] - '0';
    return (int)count;
}
