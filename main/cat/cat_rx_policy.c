#include "cat_rx_policy.h"

/* Two-letter reply prefixes a QDX may deliver to the parser. */
static const char k_qdx_rx_prefixes[][2] = {
    {'F', 'A'},  /* dial frequency          */
    {'M', 'D'},  /* mode                    */
    {'F', 'W'},  /* filter width (QDX: 3200) */
    {'Q', '9'},  /* IQ mode state           */
    {'Q', '3'},  /* VOX state               */
    {'I', 'D'},  /* radio ID                */
    {'I', 'F'},  /* status (no parser yet)  */
    {'A', 'G'},  /* AF gain, whole dB       */
};

bool cat_rx_policy_qdx_admits(const char *msg, size_t len)
{
    /* Shortest real reply is three bytes, e.g. "ID;" - prefix plus ';'. */
    if (!msg || len < 3 || msg[len - 1] != ';') return false;
    for (size_t i = 0; i < sizeof k_qdx_rx_prefixes / sizeof k_qdx_rx_prefixes[0]; i++) {
        if (msg[0] == k_qdx_rx_prefixes[i][0] &&
            msg[1] == k_qdx_rx_prefixes[i][1])
            return true;
    }
    return false;
}
