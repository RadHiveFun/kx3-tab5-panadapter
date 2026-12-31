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

Open **Input** and select **KX3 sound-card adapter (USB)** for 48 kHz
stereo I/Q. If you changed the input, tap **Save and restart**.
**Listen** controls the Tab5 listening volume and KX3 AF and RF gain.
**Sound** adjusts the receive audio processing. These controls leave
the transmit drive level and spectrum presets unchanged.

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

The Tab5 checks the RadHive KX3 repository after
Wi-Fi connects and every six hours while online. A new stable release appears
on the bottom bar. Tap the firmware version for **Check now** or to see an
offer. The browser can display progress. Approve updates on the Tab5.

1. Finish the contact, disarm TX, and keep the Tab5 powered.
2. Tap **Download now**. The Tab5 pauses transmit controls and checks the
   downloaded image while the current firmware stays selected.
3. Tap **Install & restart** to boot the verified update. **Dismiss** closes
   the window. Return by tapping the version. Restarting before installation
   discards the pending offer and keeps your current firmware.

Older versions need a USB update first. Keep a backup and use the programming
USB for recovery or partition changes. This procedure updates the Tab5 only.
