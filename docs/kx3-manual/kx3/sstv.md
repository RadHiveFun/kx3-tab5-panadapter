# SSTV on the KX3

## Receive a picture

1. Connect the adapter to the Tab5 and connect RX I/Q and CAT to the KX3. Leave the radio in receive with RIT off.
2. Choose **SSTV** in the mode picker, or **Radio → Switch to SSTV** in the browser. Tap the frequency button to select a channel. Try **14230 kHz USB** on 20 m.
3. Check the dial and signal bar. Above or at 10 MHz the KX3 uses **DATA A** with a 4 kHz filter. The SSTV button says **USB** because DATA A uses the upper sideband. Below 10 MHz the receiver selects **LSB**.
4. Wait for a picture header. Automatic reception supports Robot 36, Martin M1 and M2, and Scottie S1 and S2. If you joined late, use the manual buttons on the right for Robot 36, Martin M1 or Scottie S1. **Clear** starts a fresh reception.

## Save and view

With a mounted TF (microSD) card, the receiver automatically saves pictures as BMP files under `qmx-panadapter/sstv/`. **Save** writes the current picture. **Saved pictures** opens the upstream browser. Without a card you can still receive and view the current image.

Pictures made with the earlier KX3 development receiver stay on the card. Their long filenames and different BMP format keep them out of the upstream list. Use the card on a computer to view those files.

## Send a picture

Connect TX audio, set your callsign and check the dial and audio drive. The KX3 transmit path requires simplex DATA A at 14 MHz or above. Choose **Choose picture to send**, select a picture or your card, choose **Send this one**, then choose Robot 36, Martin M1 or Scottie S1. **Transmit picture** keys the radio. **Stop** interrupts transmission and requests receive.

The web page also accepts pictures from your computer. These are stored in `qmx-panadapter/sstv/tx/`.
