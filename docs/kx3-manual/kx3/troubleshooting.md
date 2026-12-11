# KX3 troubleshooting

## Radio connection

Confirm that the adapter's native USB goes to the Tab5 host connection, the
KX3 is powered on and CAT is connected. Check the configured CAT settings.
USB audio can be active while CAT has no reply. If normal operation does not
return after a restart, check connections and power-cycle the radio.

## Spectrum and unwanted lines

Check the audio source, I/Q cable, antenna and displayed range. Try HF Normal
or Noise under Advanced > Presets; Flat mode has its own range. If tuning is
mirrored or displaced, check I/Q orientation and calibration.

A network spot label does not prove a locally received station. A comb of
regularly spaced lines can come from coupling through connected equipment.
In this setup, removing the Mac USB connection while running Tab5 on battery
removed one such comb. Compare connections one at a time. The RX spur filter
targets a narrow artifact; it does not remove all interference.

## Digital decodes

Check clock accuracy, mode, band, I/Q input, signal strength and a complete
receive interval. For CW, check the KX3's own text decoder and RX THR. RTTY
instead uses the Tab5 decoder and needs the correct baud, shift and polarity.

There is a known shared upstream receive-decoder fault affecting possible
JS8/FT8/FT4 cases. This build is waiting for the upstream correction; turning
alternate JS8 reception OFF does not isolate that fault. A successful dummy-load
transmit test does not validate receive decoding.

## Transmission

Check the configured callsign, locator and region, the radio's current mode
and frequency, CAT freshness and any displayed refusal. Digital modes need
DATA A, the adapter TX audio cable and a suitable TX level. RF power is set
on the KX3. CW uses the radio's keyer. Split/XIT and another active transmitter
can block a request. RTTY also checks that the receive dial is current and RIT is off.

Use STOP/Cancel to end queued work and check that the radio returns to RX.
For JS8, a request too late for the current slot waits for a valid later slot.

## Display or listening quality

Try closing extra browser streams and compare with browser viewing stopped.
The existing browser-streaming fixes are retained, but remaining uneven
display motion and audio interference are still under investigation. No single
power, grounding or processor-capacity cause has been established.

## Help and updates

Use Contents or A-Z to find the KX3 instructions. Help covers the current
KX3 controls, not the QMX-only terminal, TUNE or SWR panel. Only install a
compatible KX3 firmware image; this build has no automatic release feed yet.
