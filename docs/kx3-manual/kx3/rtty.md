# RTTY

## Setup and decoding

Opening the page selects normal **AFSK A** on the KX3. The Tab5 checks
the data submode over CAT and restores AFSK A if the radio changes mode
while receiving on this page. The Tab5 decodes the adapter’s I/Q samples.
The radio’s text decoder can stay off. Use a passband that includes both tones. The page starts with 45.45 baud and
170 Hz shift when no saved choices exist.

Tap between the two received tones and align both with the orange mark/space
markers. AFC can follow a small tuning error. Reverse swaps the interpretation
of mark and space; use it if the polarity is wrong. Squelch limits noise text.
Clear text clears the decoded text without changing the radio frequency.

## Send

Use simplex with RIT and XIT off. Connect the adapter’s TX
audio output to the radio’s MIC input and check the level in KX3 settings.
Select the tone pair on the waterfall. The Tab5 generates mark and space
audio at the chosen baud, shift and polarity. CAT keys the radio and returns
it to receive. If the selected tones fall outside the transmit audio range,
the send operation can move the dial to keep the same RF tone pair.

During transmission the Tab5 pauses the RTTY decoder. The Tab5 and browser
show sent text in red. Decoding resumes automatically when the KX3 returns to receive.

**CQ** starts a transmission. Select a callsign for **Answer**, **Exch** or
**73**. **Type** sends text as you enter it. **STOP** discards queued text
and returns to receive. Completing a message, three seconds of typing
inactivity or leaving the page also ends the transmission. Each transmission
has a 180-second limit. The same controls are available in the browser.

## Log a contact

Tap a callsign in the decoded text, then select **Log** on its contact card.
In the browser, click the decoded callsign and choose **Log...**. Review the
callsign, reports and exchange, then press **Log** to save the contact as RTTY.
Opening the form leaves the radio in receive.

## Dial, audio tuning and logged frequency

**Dial** follows the KX3 VFO. Tap the heading to enter a radio dial frequency.
On the waterfall, tap between the two tones to set their audio centre while
the radio stays on the same dial frequency. The receive status shows the audio
offset in Hz. The decoder accepts centres from −3000 to +4500 Hz relative to
the dial. To reach a signal further away, tune the dial first. Selecting an
RTTY spot by callsign tunes the radio to the reported MARK.

To choose the ADIF frequency on the Tab5, tap the **baud/shift** button,
then tap **Log: MARK** or **Log: Centre** to switch. In the browser, use
**Log frequency**. Both controls share the same saved setting. MARK is the
initial selection. AFC contributes its correction once it has locked to a station.

In AFSK A the KX3 dial is the RF MARK at the radio’s reference audio pitch.
Match **KX3 MARK pitch** in the baud/shift panel or browser to your radio.
The Tab5 starts at 915 Hz. At 170 Hz shift, a 915 Hz MARK and 1085 Hz SPACE
produce RF MARK at the dial and SPACE 170 Hz below it. On a 21.110000 MHz
dial this logs **21.110000 MHz** for MARK or **21.109915 MHz** for Centre.
On the RF waterfall SPACE is on the left and MARK is on the right in normal
polarity. Tapping another signal moves both RF markers. The log and TX use
the selected pair.

## No text or garbled text

Check the baud/shift, both-tone alignment, Reverse and squelch. A vertical line
alone is not evidence of an RTTY signal. The decoder and page have passed
synthetic and live-input checks; known-station text copy remains an acceptance
check.
