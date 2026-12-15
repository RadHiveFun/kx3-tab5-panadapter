# KX3 Panadapter guide

The Tab5 stores this guide in the firmware, so you can read it offline.
Use Contents or the A-Z index to find a topic. Exit returns to operating.

## Connect and start

Connect the sound-card adapter's native USB to the Tab5's USB host connection.
Connect the adapter's RX I/Q input to the KX3 RX I/Q output and its CAT cable
to the radio. Power on the KX3. In Audio settings, select
**KX3 sound-card adapter (USB)**. Frequency, mode and the S-meter should follow
the radio; receiving USB samples alone does not establish a CAT connection.

Digital transmission also needs the adapter's TX audio connection to the KX3.
Use DATA A for FT8/FT4, JS8 and WSPR. Set RF power on the radio and set the
adapter audio drive with the Tab5 TX-level control. CW sending uses the
radio's keyer instead of this audio path.

## Available operating pages

- [Spectrum and tuning](panadapter.md): spectrum presets, waterfall,
  tap-to-tune, spots, calibration and CAT S-meter.
- [Digital modes](digital.md): FT8/FT4, JS8 and WSPR receive and transmit.
- [SSTV receive](sstv.md) explains how to receive a picture and save it from the browser.
- [CW](cw.md): radio-decoded text, messages, speed, sidetone and STOP.
- [RTTY](rtty.md): Radio dial, waterfall audio tuning, transmit and MARK or centre logging.
- [Settings and audio](settings.md): radio controls, TX level and spur filter.
- [Browser and time](network.md), [logs and microSD](logging.md),
  and [troubleshooting](troubleshooting.md).

## Build boundaries

Remote RF-power, VFO-B, split, XIT, antenna TUNE and
QMX-style SWR controls are unavailable. Set break-in on the KX3. This build
does not offer QMX terminal menus or QMX firmware updates. Firmware updates
currently use a compatible KX3 image over the Tab5 programming USB.

CW and all four JS8 transmit speeds have passed finite dummy-load checks.
Independent live-station CW/RTTY reception and JS8Call reception of our
transmissions remain acceptance checks. The existing shared digital-decoder
fault is awaiting an upstream correction; see Troubleshooting.
