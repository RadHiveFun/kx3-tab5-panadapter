# KX3 CW receive and sending

## Radio-decoded text

Open the CW page with the KX3 in **CW or CW-R**. Hold **TEXT** on the radio,
select **RX THR** with VFO B and adjust the receive threshold for the signal.
Enable the radio's text decoder and use CWT to help tune the signal. Tab5 displays
the text supplied by the KX3 decoder; this page does not run an additional
standalone Tab5 CW decoder. If the radio itself is not decoding, changing
Tab5 text controls will not make it decode.

Tune the signal into the radio's CW passband and check pitch/filter settings.
The received text appears on the native page and in the browser. Clear text
affects the displayed conversation; it does not retune the radio.

## Sending and memories

Enable VOX/break-in on the KX3 for sending. Use the shared message memories/macros or browser typing to send through the
KX3 keyer. Check the expanded message and destination before sending. The
firmware queues bounded portions and follows the radio's buffer feedback.
CW sending does not require the digital-mode USB audio transmitter.

The page retains the shared station/contact and logging controls. See
[Logs and microSD](kx3/logging.md).

## Speed, sidetone and break-in

Tab5 controls KX3 keyer speed from **8 to 50 WPM** and CW sidetone volume from
**0 to 60**. Sidetone volume is a CW-mode control. Configure break-in/QSK and
its timing on the KX3; QMX keyer profiles and absolute/relative monitor options
are not used by this build.

## STOP and radio state

STOP cancels the queued text and asks the KX3 to return to receive. Watch the
radio state while it confirms RX. Retuning, changing page/mode or losing CAT
also cancels queued work. Split/XIT, stale radio state and overlapping digital
audio transmission prevent new CW sending.

Sending and STOP have passed dummy-load tests. Live-station receive copy
remains an acceptance check. Decoder threshold and signal quality still belong
to the radio-side receive setup.
