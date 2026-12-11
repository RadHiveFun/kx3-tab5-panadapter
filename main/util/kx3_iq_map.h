#pragma once

/* Baseband position of the RF frequency shown on the KX3 dial while receiving
 * CW.  The KX3 offsets its receiver by the live AF center reported by IS; so a
 * carrier at the displayed frequency becomes an audible tone: below DC in CW,
 * above DC in CW-R.  trim_hz is a signed baseband calibration shared by the
 * display and receive audio. Other modes keep the dial at DC. */
int kx3_iq_dial_offset_hz(const char *mode, int cw_center_hz, int trim_hz);
