#include "cat_identity_parse.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static bool read_component(
    const unsigned char *s,
    size_t end,
    size_t *pos)
{
    size_t digits = 0;

    while (*pos < end && s[*pos] >= '0' && s[*pos] <= '9') {
        if (++digits > 3) return false;
        ++*pos;
    }

    return digits > 0;
}

cat_identity_result_t cat_identity_parse_vn(
    const void *data,
    size_t len)
{
    if (!data || len < 5 || len > 32)
        return CAT_IDENTITY_UNKNOWN;

    const unsigned char *s = (const unsigned char *)data;

    if (s[0] != 'V' || s[1] != 'N' || s[len - 1] != ';')
        return CAT_IDENTITY_UNKNOWN;

    size_t pos = 2;
    size_t end = len - 1;

    if (!read_component(s, end, &pos))
        return CAT_IDENTITY_UNKNOWN;

    if (pos >= end || s[pos++] != '_')
        return CAT_IDENTITY_UNKNOWN;

    if (!read_component(s, end, &pos))
        return CAT_IDENTITY_UNKNOWN;

    /* Exactly two numeric components: QDX. */
    if (pos == end)
        return CAT_IDENTITY_QDX;

    if (s[pos++] != '_')
        return CAT_IDENTITY_UNKNOWN;

    if (!read_component(s, end, &pos))
        return CAT_IDENTITY_UNKNOWN;

    /* Three components without a suffix: QDX. */
    if (pos == end)
        return CAT_IDENTITY_QDX;

    /* Three components with an exact QMX suffix: QMX. */
    if (end - pos == 3 &&
        memcmp(s + pos, "QMX", 3) == 0)
        return CAT_IDENTITY_QMX;

    return CAT_IDENTITY_UNKNOWN;
}