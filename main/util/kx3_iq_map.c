#include "kx3_iq_map.h"

#include <string.h>

int kx3_iq_dial_offset_hz(const char *mode, int cw_center_hz, int trim_hz)
{
    if (!mode || cw_center_hz <= 0) return 0;
    if (strcmp(mode, "CW") == 0) return -cw_center_hz + trim_hz;
    if (strcmp(mode, "CW-R") == 0) return cw_center_hz + trim_hz;
    return 0;
}
