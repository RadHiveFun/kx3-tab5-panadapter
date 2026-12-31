#include "cat_transport_policy.h"
#include <string.h>

/* QDX send allowlist.
 *
 * Exact byte strings, one command per write: nothing can ride along after the
 * ';'. Anything else is refused by cat_tx() and never reaches the radio.
 *
 *   VN; ID;            identification
 *   Q9; Q9 1; Q9 0;    IQ-mode query / raw I/Q on / native audio on
 *   Q3 0; Q3;          VOX off and its read-back (lowers TX risk, never raises it)
 *   RX;                force receive - un-keys, never keys
 *   FA; MD; IF; FW;    read frequency / mode / status / filter width
 *   FAnnnnnnnnnnn;     dial write: "FA", exactly 11 digits, ";"
 *   FR0; FT0;          VFO A for receive and transmit, no split - so the
 *                      transmit frequency IS the FA dial the band guard
 *                      checked (QDX manual 1_10, FR/FT). Selecting a VFO
 *                      never keys. From Mark Hammond N8MH's QDX TX.
 *
 * ⛔ THE ONE KEYING COMMAND, "TX;", IS NOT IN THIS TABLE. It passes only
 * through cat_transport_policy_qdx_allows_key() below, and only while cat.c
 * holds a key window open - which it does solely inside cat_qdx_key_down(),
 * after the radio confirmed it is OUT of IQ mode on the guarded dial and
 * after the band guard passed. TQ, TA, KY and Q3 1; stay refused.
 * The harness asserts both. */
static const char *const k_qdx_rx_exact[] = {
    "VN;", "ID;",
    "Q9;", "Q9 1;", "Q9 0;",
    "Q3 0;", "Q3;",
    "RX;",
    "FA;", "MD;", "IF;", "FW;",
    "FR0;", "FT0;",
};

static bool is_fa_set(const unsigned char *s, size_t len)
{
    if (len != 14 || s[0] != 'F' || s[1] != 'A' || s[13] != ';') return false;
    for (size_t i = 2; i < 13; i++)
        if (s[i] < '0' || s[i] > '9') return false;
    return true;
}

bool cat_transport_policy_qdx_allows(const void *data, size_t len)
{
    if (!data || len == 0) return false;
    for (size_t i = 0; i < sizeof k_qdx_rx_exact / sizeof k_qdx_rx_exact[0]; i++) {
        size_t cl = strlen(k_qdx_rx_exact[i]);
        if (len == cl && memcmp(data, k_qdx_rx_exact[i], cl) == 0) return true;
    }
    return is_fa_set((const unsigned char *)data, len);
}

bool cat_transport_policy_qdx_allows_key(const void *data, size_t len, bool key_window)
{
    static const char key[] = "TX;";   /* a permission entry, not a send */
    return key_window && data && len == sizeof key - 1 &&
           memcmp(data, key, sizeof key - 1) == 0;
}
