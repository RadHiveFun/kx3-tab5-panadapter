#pragma once
#include <stddef.h>

typedef enum {
    CAT_IDENTITY_UNKNOWN = 0,
    CAT_IDENTITY_QMX,
    CAT_IDENTITY_QDX
} cat_identity_result_t;

/* Validate a complete VN response using explicit buffer length.
 * This only validates syntax; it does not authenticate a USB session.
 */
cat_identity_result_t cat_identity_parse_vn(
    const void *data,
    size_t len);