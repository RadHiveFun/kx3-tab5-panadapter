# Spectrum and tuning

## Layout and S-meter

The spectrum shows the current I/Q signal; the waterfall retains its recent
history. The top bar follows the KX3 frequency, mode and filter width.
The Tab5 and browser S-meters use the KX3's CAT reading. A stale or transmitting
radio is not replaced by an FFT-derived meter reading. The spectrum scale
and waterfall brightness are separate from the radio's S-meter calibration.

## Spectrum presets

Open the settings drawer, select **Advanced**, then find **Presets**.
These shortcuts change the displayed dB range and spectrum smoothing:

| Preset | Lower / upper display limit | Smoothing |
| --- | --- | --- |
| HF Normal | -130 / -30 dB | 60% |
| HF DX | -130 / -50 dB | 40% |
| Strong | -110 / -20 dB | 80% |
| Noise | -150 / -30 dB | 60% |

The settings are display choices, not RF-gain or sensitivity adjustments.
They do not change the radio's S-meter or remove signals from the samples.
HF Normal and HF DX have the same lower limit, so a quiet band can look similar
with either. Noise exposes more of the low-level spectrum.

Flat display mode uses its own range; the preset buttons are disabled there.
Leave Flat mode to use these presets. Existing drawer customization is kept:
if Presets is hidden, enable its Advanced or Basic checkbox in the browser's
drawer customization table. It is an Advanced item by default.

## Tap to tune

Tap a signal to tune the KX3 to that position. The frequency mapping includes
the KX3 I/Q offset, mode and calibration. A band choice can jump directly
between bands; it does not need to step through each intervening band.

## Gestures

Use the spectrum's zoom and pan controls to inspect a narrower region.
Zoom changes the displayed span, not the radio's receive filter. Use the
bandwidth control or the radio for its receive passband.

## Still spectrum

Still spectrum holds the displayed frequency window while you tune within it.
This changes the view's movement, not the received samples or RF frequency.

## Live spots

Callsign labels are network spots, not proof that a station is audible at your
location. Tap a spot to tune to its reported frequency. A waterfall line comes
from the received samples and is a different source of information.

## RIT

The KX3's RIT state and offset are included in the receive-frequency mapping.
Do not use IF calibration to compensate for deliberately enabled RIT.
VFO-B, split and XIT controls have not been ported.

## Calibration

Use the KX3 IF calibration and CW trim to align a known received signal with
the tuning marker. Verify the I/Q channel orientation before adjusting an
offset. CW and CW-R need their correct mode-dependent mapping. A repeating
comb or a spur is not evidence of a calibration error.

On the RTTY page the heading follows the radio dial. A waterfall tap selects
the decoder audio centre. See [RTTY](kx3/rtty.md) for MARK and centre logging.
