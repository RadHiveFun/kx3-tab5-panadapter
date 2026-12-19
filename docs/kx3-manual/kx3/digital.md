# FT8, FT4, JS8 and WSPR

## Before transmitting

Set callsign, locator and the appropriate operating region. Check the clock,
CAT connection, TX audio wiring, radio power and adapter TX level. Use KX3
**DATA A**. Digital page entry and band presets synchronize the required
radio mode. Split/XIT and incompatible radio states can prevent sending.
Stop automatic operation before changing wiring or leaving the setup.

## FT8 and FT4 receive

Open the FT8/FT4 page and select the mode and band. The decode list shows
received messages; the timer shows the current slot. Correct time, usable
I/Q audio and the matching mode are necessary. A quiet list can simply mean
there is no decodable signal.

Open **Options → Roster** to filter stations by DXCC, band, LoTW activity or
state/province. The country cell shows whether you have worked or confirmed
an entity. The browser offers the same roster. JS8 keeps its own station list.

With FT8/FT4 band hopping enabled, select at least two bands and a dwell
time. The Tab5 follows the UTC schedule. Enabled CQ and automatic replies
can transmit on each selected band. The KX3 must confirm a band change
before the adapter can send a burst.

## FT8 and FT4 transmit

The page supports calling CQ and replying to a decoded station. The shared
exchange controls manage the messages and slot parity. KX3 transmission uses
USB audio from the adapter; it does not use QMX tone-generation commands.
Cancel/STOP ends the pending exchange and requests receive.

## Transmit frequency and tone

The TX-tone control selects the audio-frequency position within the digital
passband. The radio dial and the signal's RF tone frequency are different
quantities. Choose an appropriate clear position in the displayed passband.
The adapter TX-level setting controls audio drive, not the selected tone.

## CQ messages

The existing CQ-message presets, macros and station identity settings remain
available. Check the expanded text and the chosen operating mode before
starting a CQ run. Spectrum presets only change the display and are unrelated
to these message presets.

## Automatic operation

The shared auto-answer/robot and exchange controls remain available for
FT8/FT4. Enabling an automatic mode can arm later transmissions. Stop or
disable it when leaving the radio. The configured region and transmit guards
still apply; a guard refusal should be resolved before retrying.

## Simulation

Simulation provides practice with generated activity. Confirm whether it is
enabled before treating a decode as a station received over the air. Return
to the USB source and normal operating mode for real reception.

## JS8

The JS8 page retains conversation text, CQ, macros and free-text sending.
**Normal, Fast, Turbo and Slow** use the KX3 USB audio transmitter. Sender and
receiver must use a compatible speed and slot timing. Long text can span
several frames. A late request waits for a valid slot instead of silently
consuming the message.

STOP cancels remaining queued frames and requests radio receive. Changing
page, retuning, losing CAT or a transport error also cancels pending work.
All four speeds passed finite dummy-load checks; independent JS8Call copy
of the transmitted signal remains an acceptance check.

Alternate-speed reception is optional and defaults OFF. It is not a workaround
for the shared decoder issue described in Troubleshooting.

## WSPR

The WSPR page supports receive and scheduled/repeated USB-audio transmission.
Configure the beacon identity, frequency and scheduling controls before
enabling transmit. Duty-cycle or band-hopping choices can schedule later
bursts; disable transmit when finished. QMX PA-reduction and QMX hardware
telemetry controls are not available on KX3.

### WSPR receive

Allow a complete two-minute receive interval with accurate time and a steady
signal. An interrupted or mistimed interval may not decode. Check the selected
band, antenna and CAT/audio connection before changing decoder settings.

See [Troubleshooting](kx3/troubleshooting.md) for no decodes or refused sending.
