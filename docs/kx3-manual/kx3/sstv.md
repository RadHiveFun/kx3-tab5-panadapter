# SSTV receive

## Receive a picture

1. Connect the adapter's I/Q and CAT cables. Leave the KX3 in receive.
2. Open **MODE: SSTV** in the left drawer, or choose **Radio → Switch to SSTV** in the browser. Once the KX3 reports its receive dial, the Tab5 selects **DATA A** (upper sideband) at **4.0 kHz** on 10 MHz and above, or **LSB** below 10 MHz. This also applies when the page opens at startup. The Tab5 does not send a dial change on entry.
3. Tap **SSTV frequencies** or **Band** and choose a frequency. Wait for the beginning of a transmission. The VIS header identifies the picture format. The image fills from top to bottom. If you joined partway through, wait for the next header.

## Read the spectrum

On both the Tab5 and the browser, the live spectrum under the header covers 6 kHz on either side of the KX3 dial. The amber line marks the dial. The shaded strip shows where the 1,200 to 2,300 Hz SSTV tones fall, to the right on USB and DATA A or to the left on LSB. A signal in that strip can help you spot activity before the next picture starts.

The strip is for viewing only. Use the frequency controls to tune. Panadapter zoom and pan stay unchanged. During **Mic test** the Tab5 shows audio frequencies in Hz instead. The microphone spectrum stays on the device.

## Choose a frequency

The Tab5 and browser offer the same receive presets. These are common places to listen. Activity varies by region.

| Band | Dial in MHz | Mode |
| --- | --- | --- |
| 20 m | 14.230 | DATA A |
| 15 m | 21.340 | DATA A |
| 10 m | 28.680 | DATA A |
| 40 m | 7.171 | LSB |
| 80 m | 3.730 or 3.845 | LSB |

Tap the frequency at the top for manual entry. Manual frequencies and **Normal bands** use the same defaults as page entry. Tap **Mode** to override the mode with USB, LSB or DATA A. Selecting DATA A also sets the KX3 filter to 4.0 kHz. After setup you can adjust the filter or mode manually. Favourites recall their saved mode. Tuning on the SSTV page leaves the normal band memories alone.

To remember a different frequency, set the dial and mode, wait for the KX3 to confirm them, then open **Band** and choose **Save**. Each band has one SSTV favourite. Saving again replaces it. Select **Favourites** to recall it.

Changing frequency clears active RIT. During a picture, confirm the change or keep receiving. The rows already received stay visible until a new picture begins. Wait for **Listening for VIS** before the next transmission. If tuning fails, check the KX3 dial, mode and CAT cable. Radio tuning is unavailable during Mic test and transmission.

## Supported formats

The receiver identifies 15 formats automatically from the VIS header on either input. The displayed offset estimates the tuning error. The decoder compensates for small errors in software.

| Format | Image size | Approximate time |
| --- | --- | --- |
| Robot 36, Robot 72 | 320 × 240 | 36 s, 72 s |
| Martin M1, Martin M2 | 320 × 256 | 114 s, 58 s |
| Scottie S1, Scottie S2, Scottie DX | 320 × 256 | 110 s, 71 s, 269 s |
| Wraase SC2-180 | 320 × 256 | 182 s |
| PD50, PD90 | 320 × 256 | 50 s, 90 s |
| PD160 | 512 × 400 | 161 s |
| PD120, PD180, PD240 | 640 × 496 | 126 s, 187 s, 248 s |
| PD290 | 800 × 616 | 289 s |

Times exclude the opening header. The Tab5 scales the preview to fit. **Save PNG** in the browser keeps the original pixel dimensions, including all 800 × 616 pixels of a complete PD290 picture.

## Test with a phone

1. Save any picture you want to keep. On the Tab5 SSTV page, tap **Mic test**, then tap **Restart?** within six seconds. The next boot uses the internal microphone. The KX3 USB input and CAT are paused for this session.
2. Wait for **Internal mic** and **Listening for VIS**. Select any supported format on your phone, set its speaker to moderate volume and play a complete picture near the Tab5. Robot 36 is the quickest test. Start at the beginning so the receiver hears the header.
3. Watch the level meter. If it says **Too loud**, reduce the volume or move the phone away. If the level barely changes, move closer. A complete Robot 36 image has 240 rows.
4. Wait for **Saved to TF card** or use **Save PNG** in the browser before leaving. Tap **Return to KX3** and **Restart?** to resume the saved input. A normal restart also ends the test.

Mic test checks for a changing signal on one internal microphone at startup. If it cannot confirm an isolated input, it restores the standard codec settings. In both cases the decoder reads only slot 0 at 48 kHz. The microphones are never mixed. **No mic signal** means the input is very quiet or silent. Check whether it changes when you play audio. **Mic unavailable** means the input could not start. Only the decoded picture and status are available in the browser.

For Robot 36, the microphone decoder uses the next two scan lines to refine timing before it displays each pair. This adds about 0.3 seconds. The last pair appears when reception finishes. A short audio gap can leave a repeated line while the decoder recovers. Wait for **Picture complete** and 240 rows before saving the full image.

## Save pictures and open the gallery

Insert a FAT32 TF (microSD) card before startup. Check the status below the SSTV controls. With a mounted card, the Tab5 saves each complete picture automatically, including **Mic test** pictures. Only the image is stored. Interrupted pictures and unsupported formats are skipped. Wait for **Saved to TF card** before switching off. Power down before removing the card.

Tap **Gallery** to see the latest pictures first. Tap a row for a larger preview. **Older** and **Newer** move between pages. The list shows the mode, UTC time when available, and the KX3 dial frequency or **Mic test**. Reception continues while you browse. Tap **Refresh** to see new arrivals and **Close** to return. **Clear** only clears the live picture.

On the card, open `qmx-panadapter/sstv/` to copy the lossless BMP files. Each file keeps the original resolution and includes a small gallery thumbnail. File sizes range from 158 to 971 KiB. The filename contains the sequence number, UTC date and time, dial in Hz (zero for the mic) and VIS code. Keep the filenames unchanged for the gallery. The Tab5 does not rotate or delete these files.

**In RAM** means a picture is waiting to be saved. Leave the Tab5 on. It keeps up to four completed pictures in memory and automatically retries the oldest first. The delay grows from one second to 30 seconds. **Clear** and new receptions leave queued pictures intact. Gallery lists only saved pictures.

A restart, switching to or from **Mic test**, or loss of power clears the queue. If the queue is full or memory runs low, the latest picture cannot join it. Use **Save PNG** in the browser before the next picture. If you started without a card, export the live picture before powering off to insert one.

## Download or clear a picture

Choose **Save PNG** in the browser to download the rows received so far. The picture stays in Tab5 memory until you clear it, leave the page, restart the Tab5 or receive a new supported image. **Clear** stops the current picture and waits for a fresh header.

Wi-Fi is only needed for the browser. The Tab5 uses the adapter's 48 kHz stereo I/Q stream, even with receive audio muted and no microSD card. This page receives pictures only.

## If the picture stops

**Unsupported VIS** followed by a number means the receiver detected a header with an unrecognized format code. Note the number if it recurs. The receiver keeps the last picture and listens for the next header.

Check the CAT and USB I/Q connections. Keep the dial steady and RIT off. Transmitting, retuning, losing sync or interrupting the sample stream can stop a picture. Reception resumes at the next valid header.
