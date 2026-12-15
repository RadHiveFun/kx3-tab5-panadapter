# KX3 Panadapter for M5Stack Tab5

The Tab5 adds a touchscreen spectrum display and waterfall to the Elecraft KX3 through the **RadHive KX3 Pandapter Board (A202601)**. You can tap a signal to tune, monitor the band from a browser, or use CW, RTTY, FT8, FT4 and JS8 on the tablet.

![A Tab5 displaying decoded FT8 messages above a KX3 tuned to 21.074 MHz](docs/images/kx3-tab5-station.jpg)

## Adapter board and connections

The board pictured below is marked **KX3-Pandapter, REV=1.0 by RadHive**. Its WM8978 stereo codec digitizes the KX3’s I and Q signals at 48 kHz, 16 bits per channel. The ESP32-S3 sends those samples and exchanges CAT commands over the same USB connection. For the design background, see the [Elekitsorparts build article](https://elekitsorparts.com/building-a-standalone-panadapter-for-the-elecraft-kx3/).

![Component side of the RadHive KX3 Pandapter Board, with numbered callouts for USB-C, receive I/Q, MIC, CAT, ACC2 sense, KEY and AMP](docs/images/kx3-pandapter-connector-map.webp)

Match the **J numbers** in the photo to the PCB. For reception and tap-to-tune, use **J1, J2 and J4**.

| Adapter jack           | Connect to                                                                                                                |
| ---------------------- | ------------------------------------------------------------------------------------------------------------------------- |
| **J1 USB-C**           | Tab5 **USB-A host** port. The data cable supplies 5 V to the board and carries audio and CAT.                             |
| **J2 I/Q**, 2.5 mm TRS | KX3 **RX I/Q** output. Use the straight stereo cable with ferrite chokes.                                                 |
| **J4 CAT**, 3.5 mm TRS | KX3 **ACC1** serial port. Use the right-angle stereo cable for tuning, radio status and CW sending through the KX3 keyer. |
| **J3 MIC**, 3.5 mm TRS | KX3 **MIC** input. Add the straight stereo cable with ferrite chokes for digital transmit audio.                          |

For the optional Xiegu XPA125B, **J5 ACC2 sense** connects to the KX3 **ACC2** jack to sense transmit, and **J7 AMP** connects to the amplifier’s **ACC** port with a compatible 6-pin mini-DIN control cable. **J6 KEY** is a separate hardware keying jack. Leave it open for Tab5 CW, which uses CAT through J4.

**First receive check.** Start with both devices off and connect the radio cables. Power on the KX3 first and set its menu items **RX I/Q** to **ON** and **RS232** to **38,400 baud**. Connect J1, power on the Tab5, then select **Audio Settings → KX3 sound-card adapter (USB) → Save**. On an active band, look for signals on the waterfall to verify I/Q. Turn the KX3 tuning dial and check that the Tab5 frequency follows to verify CAT.

## Install the precompiled firmware

**[Download v2.3.1-dev.21 for Tab5](https://raw.githubusercontent.com/RadHiveFun/kx3-tab5-panadapter/main/firmware/kx3-tab5-v2.3.1-dev.21.bin)** · [Previous version v2.3.0](https://raw.githubusercontent.com/RadHiveFun/kx3-tab5-panadapter/main/firmware/kx3-tab5-v2.3.0.bin)

The latest development build includes SSTV reception and USB transmit audio improvements for FT8, FT4, JS8 and RTTY. Its SHA-256 is `4d532c8ae65ba203110ab4767426887ab87d3bf5daf75c72f7cf7533ac157f03`.

For the firmware and the USB updater together, [download the repository ZIP](https://github.com/RadHiveFun/kx3-tab5-panadapter/archive/refs/heads/main.zip) and extract it. Connect the computer to the Tab5 programming USB port. Run the appropriate command below from the extracted folder in a VS Code **ESP-IDF Terminal**.

| Your Tab5                        | Installation                                                                                                                                                                                |
| -------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Already running the KX3 firmware | Run the update command below. It checks the device partition table, writes the selected application slot, verifies the image by readback and preserves the settings and QSO log partitions. |
| Blank Tab5                       | Use the factory command below. The file contains the bootloader, partition table and application, assembled for flash address `0x0`.                                                        |

**Update an existing KX3 installation**

```sh
python tools/kx3_usb_update.py firmware/kx3-tab5-v2.3.1-dev.21.bin
```

The updater detects a single Espressif programming port. If several are connected, append the Tab5 port name.

**Program a blank Tab5**

```sh
python -m esptool --chip esp32p4 --port PORT write_flash 0x0 firmware/kx3-tab5-v2.3.1-dev.21.bin
```

Replace `PORT` with your Tab5 port. Reserve the factory command for a blank device because writing from address zero overwrites the early flash partitions. If download mode is needed, hold the Tab5 power button until the green LED blinks, then release it. Restart the Tab5 normally if its display stays dark after flashing.

To install v2.3.0 instead, use `firmware/kx3-tab5-v2.3.0.bin` in the appropriate command. Its SHA-256 is `679a0497f7ce0f280ddcc99f708a066e77737fda76e2f030018033fcc943abcc`.

## Receive SSTV pictures

The development build automatically detects **15 SSTV receive formats** including Robot 36 and 72, Martin M1 and M2, Scottie S1, S2 and DX, Wraase SC2-180, and PD50, PD90, PD120, PD160, PD180, PD240 and PD290.

Open **MODE: SSTV**, then tap **SSTV frequencies** or **Band**. Start with 14.230 MHz on 20 m. When you open the page or choose a frequency, the Tab5 selects DATA A (USB, 4.0 kHz) at 10 MHz and above, or LSB below 10 MHz. Tap **Mode** to override the selection or save a favourite with its own mode. The Tab5 displays the picture from the next image header, even with Wi-Fi off, the speaker muted and no microSD card.

Watch the live spectrum under the header for SSTV activity. It covers 6 kHz on each side of the dial and highlights the expected tone range for the selected sideband. With a mounted TF (microSD) card the Tab5 automatically saves complete pictures as full-resolution BMP files. Tap **Gallery** to browse them offline. In the browser, choose **Radio → Switch to SSTV** and use **Save PNG** with or without a card. See the [SSTV guide](docs/kx3-manual/kx3/sstv.md) for details.

For a phone test, tap **Mic test** on the Tab5, then **Restart?**. Wait for **Internal mic** and play a complete Robot 36 picture through your phone speaker. Save the picture before returning to the KX3. The test lasts one boot and leaves the saved input unchanged.

## Build from source in VS Code

The source and the latest precompiled firmware are both **v2.3.1-dev.21**. During FT8, FT4, JS8 and RTTY transmissions the Tab5 queues extra USB audio and defers background work to reduce interruptions. If the audio queue runs dry during a message, the Tab5 requests a return to receive.

If a TF card save fails, the Tab5 keeps up to four complete SSTV pictures in RAM and retries automatically while powered on. Wait for **Saved to TF card** before restarting.

1. Open the folder containing this README and the top-level `CMakeLists.txt` using **File → Open Folder**.
2. Install the recommended **ESP-IDF** extension by Espressif. Run **ESP-IDF: Open ESP-IDF Installation Manager** to install **v5.5.5** with the **ESP32-P4** tools, then **ESP-IDF: Select Current ESP-IDF Version** to select it. The build also uses Git, including when working from a ZIP.
3. Run **ESP-IDF: Build Your Project** from the Command Palette. The first build downloads the pinned dependencies and prepares the patched components in the build directory. You can build with the Tab5 disconnected.
4. To install your build on an existing KX3 installation, run **ESP-IDF: Execute Custom Task**. For a blank Tab5, select its programming port and run **ESP-IDF: Flash Your Project**.

The build writes the application to `build-v2.3.1/qmx_panadapter.bin`. The filename comes from the upstream project. To build in an ESP-IDF Terminal, run

```sh
idf.py -B build-v2.3.1 build
```

## Using the panadapter

The spectrum shows the current signal levels. The waterfall below it shows how those signals change over time. The screen photos show an earlier firmware build. For the Tab5 audio and radio settings, see the [KX3 operating guide](docs/kx3-manual/kx3/index.md).

![The Tab5 spectrum and waterfall on the 15-metre band](docs/images/tab5-spectrum.jpg)

## Credits and license

This firmware adapts the [QMX Panadapter](https://github.com/SteffenLav/qmx-panadapter) by Steffen Lav (OZ1LAV) for the Elecraft KX3. See the [project license](LICENSE) and the license files included with the bundled components.

The browser uses Forge v1.3.1 to read LoTW certificates. [Forge license and copyright notice](main/net/www/FORGE-LICENSE.txt)

The Robot 36 microphone decoder adapts timing and color detection from Amberwave and Android Robot36. [Source references and license notices](third_party/sstv/NOTICE.txt)
