# KX3 settings and audio

## Radio controls

Tap the S-meter or open KX3 settings for the supported radio controls:
AF/RF gain, preamp, attenuator, AGC, noise blanker and the available receive
controls. These use KX3 CAT commands and ranges. RF gain is not transmit
RF-power control; set output power on the radio.

The CW page provides keyer speed and sidetone volume. Break-in/QSK timing
remains a radio-side setting. QMX absolute/relative monitor settings and
QMX keyer profiles are not offered.

## Audio source and listening

Select **KX3 sound-card adapter (USB)** for the adapter's 48 kHz stereo I/Q
stream. The source label is shared between Tab5 and browser. Receive-audio
enable and listening volume control what you hear; they are separate from
the transmitter's drive level and from the spectrum presets.

## TX level

The TX-level control sets the adapter's audio drive from **-37 to -12 dB**.
It starts at **-18 dB after a restart**; the selected level is not saved across
restarts. Changes are refused during transmission. Check drive and output
on the KX3 using an appropriate load before operating. Set RF power on the
radio; the audio-drive value is not a wattage setting.

## RX spur filter

The KX3 settings provide **RX spur filter ON/OFF**. Its selection is saved.
It suppresses the targeted near-centre artifact in the I/Q processing path.
Signals in that narrow affected region can also be attenuated; signals far
away are not its target. Compare ON/OFF when investigating a weak signal.
It is not a general cure for a wide comb caused by USB or ground coupling.

## Display customization

The drawer has Basic and Advanced layouts. Its browser customization table
lets you choose which sections appear in each. Spectrum presets are available
in Advanced by default. Saved choices are retained during this update.
See [Spectrum and tuning](kx3/panadapter.md) for the preset values.

## Firmware updates

Automatic upstream QMX updates are disabled because those images do not
contain this KX3 adapter and CAT integration. Install only a compatible KX3
build through the Tab5 programming USB. Settings and firmware backups belong
to the update procedure; the sound-card adapter is a separate device.
