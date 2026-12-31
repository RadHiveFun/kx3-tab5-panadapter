# KX3 Panadapter for M5Stack Tab5

The Tab5 adds a touchscreen spectrum display and waterfall to the Elecraft KX3 through the **RadHive KX3 Pandapter Board (A202601)**. You can tap a signal to tune, monitor the band from a browser, or use CW, RTTY, FT8, FT4 and JS8 on the tablet.

This firmware is based on [QRP-Atlas](https://github.com/SteffenLav/QRP-Atlas), by Steffen Lav (OZ1LAV). [Credits and license](#credits-and-license)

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

**First receive check.** Start with both devices off and connect the radio cables. Power on the KX3 first and set its menu items **RX I/Q** to **ON** and **RS232** to **38,400 baud**. Connect J1, power on the Tab5, then select **Input → KX3 sound-card adapter (USB)**. If you changed the input, tap **Save and restart**. On an active band, look for signals on the waterfall to verify I/Q. Turn the KX3 tuning dial and check that the Tab5 frequency follows to verify CAT.

## Install the precompiled firmware

**[v2.5.1-KX3-r1 for Tab5](firmware/kx3-tab5-v2.5.1-r1.bin)** · [USB updater](tools/kx3_usb_update.py) · [GPL-3.0](LICENSE)

**v2.5.1-KX3-r1 · December 31, 2026.** This revision follows [QRP-Atlas v2.5.1](https://github.com/SteffenLav/QRP-Atlas/releases/tag/v2.5.1) by Steffen Lav (OZ1LAV). In FT8 or FT4, open **Options → Sync Time** and tap the seconds box to switch between signal timing and the Tab5 clock. The KX3 has no selectable radio clock. Manual hour and minute edits survive switching views. The browser and the built-in guide now use KX3 labels, and the connection prompt fits beside the digital controls.

[Download the v2.5.1-KX3-r1 source ZIP](https://github.com/RadHiveFun/kx3-tab5-panadapter/archive/refs/tags/v2.5.1-KX3-r1.zip) or [browse the tagged source](https://github.com/RadHiveFun/kx3-tab5-panadapter/tree/v2.5.1-KX3-r1).

**Updating over Wi-Fi**

**Already on the signed v2.5.1 release?** Your Tab5 will offer **v2.5.1-r1**. After installation it displays **v2.5.1-KX3-r1**. Both names identify the same update. The shorter name in the filenames and OTA feed keeps existing units compatible.

**Upgrading from v2.4.0-r2 or earlier?** Install the [USB image](firmware/kx3-tab5-v2.5.1-r1.bin) once to enable signed updates. Early v2.5.1 test builds also need this USB installation. The `.kx3` file is for the Wi-Fi updater only.

The Tab5 checks [the KX3 release list](https://raw.githubusercontent.com/RadHiveFun/kx3-tab5-panadapter/main/firmware/latest.json) about 30 seconds after Wi-Fi connects, then every six hours. It waits during transmission or an active contact and retries failed checks after ten minutes. Only newer stable KX3 releases appear.

1. Tap the **firmware version** at the bottom of the Tab5 to check manually or review an update. The browser shows status only.
2. Finish your contact, disarm TX and keep the Tab5 powered. Tap **Download now**. The Tab5 pauses transmit controls and writes to the inactive app slot. **Dismiss** closes the dialog. You can reopen it to see progress.
3. Once verified, tap **Install & restart** when ready. Until then the current firmware stays selected. A restart before confirmation discards the pending update.

The Tab5 downloads the [signed KX3 update](firmware/kx3-tab5-v2.5.1-r1.kx3) over HTTPS from GitHub. It verifies the KX3 publisher signature, product, chip, version and flash layout before writing. It checks the downloaded file and application against separate SHA-256 digests before offering a restart. Settings, logs and the separate adapter firmware are outside the application slots. The bootloader can roll back an update that fails before startup confirmation. Keep USB available for initial installation, recovery and layout changes.

SHA-256 of the signed v2.5.1-KX3-r1 update is `0cb197d7c1974b9c17ee23ce8e57730e3d2f0b50c59cf65425692119c00b3ee0`.

**RTTY auto-detection.** In 8 of 425 synthetic test cases, the detector missed the 10-second target for identifying speed and shift. The same cases failed on unmodified upstream v2.5.1.

**USB installation**

**Web transmit requests now default to the local subnet.** On the Tab5, look for **Refuse TX from off-network** under **Server mode**. If you saved a choice, the update keeps it. Otherwise the check turns on, even on an existing installation. Receive and stop commands still work. The web API has no password, so keep it on a trusted network. See the [network guide](docs/kx3-manual/kx3/network.md).

SHA-256 of the v2.5.1-KX3-r1 USB image is `0a3b4823acfb96cdffd5c005ac2d98ff9be3304d5e5623b3e8db6376322a30fd`.

Open this project folder, including `tools/` and `firmware/`. Connect the computer to the Tab5 programming USB port. Run the appropriate command below from the extracted folder in a VS Code **ESP-IDF Terminal**.

| Your Tab5                        | Installation                                                                                                                                                                                |
| -------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Already running the KX3 firmware | Run the update command below. It checks the device partition table, writes the selected application slot, verifies the image by readback and preserves the settings and QSO log partitions. |
| Blank Tab5                       | Use the factory command below. The file contains the bootloader, partition table and application, assembled for flash address `0x0`.                                                        |

**Update an existing KX3 installation**

```sh
python tools/kx3_usb_update.py firmware/kx3-tab5-v2.5.1-r1.bin
```

The updater detects a single Espressif programming port. If several are connected, append the Tab5 port name.

**Program a blank Tab5**

```sh
python -m esptool --chip esp32p4 --port PORT write_flash 0x0 firmware/kx3-tab5-v2.5.1-r1.bin
```

Replace `PORT` with your Tab5 port. Reserve the factory command for a blank device because writing from address zero overwrites the early flash partitions. If download mode is needed, hold the Tab5 power button until the green LED blinks, then release it. Restart the Tab5 normally if its display stays dark after flashing.

The SPIFFS repair introduced in v2.4.0 can make the first boot take several seconds longer. Allow startup to finish. If the warning returns on the next boot, save a backup and the serial log before troubleshooting.

**Earlier builds.** To install an earlier version, substitute its filename in the appropriate command above.

| Firmware | SHA-256 |
| --- | --- |
| [v2.5.1](firmware/kx3-tab5-v2.5.1.bin) | `bf5650ac673ae6135ce9663d3d113285135f4cafd5ea506dd44949bad54b5176` |
| [v2.4.0-r2](firmware/kx3-tab5-v2.4.0-r2.bin) | `2af0c0838b1a71d8192b526a80435d75efc0c3fa684cc2e29680414e8d5cb302` |
| [v2.4.0](firmware/kx3-tab5-v2.4.0.bin) | `30c5f86292096473452146ec548fc5a63afc14da6e5caa5d4bddfac910398a38` |
| [v2.3.0](firmware/kx3-tab5-v2.3.0.bin) | `679a0497f7ce0f280ddcc99f708a066e77737fda76e2f030018033fcc943abcc` |

## SSTV on the KX3

Choose **SSTV** in the mode picker or **Radio → Switch to SSTV** in a browser. Tap the frequency button for presets. On 20 m, **14230 kHz USB** uses KX3 DATA A with a 4 kHz filter. The lower-band presets use LSB.

The upstream receiver recognizes Robot 36, Martin M1/M2 and Scottie S1/S2. Use **Saved pictures** for BMPs on the TF card. Earlier development images stay on the card and can be viewed on a computer. For manual start and sending, choose Robot 36, Martin M1 or Scottie S1. The built-in CQ card displays **TAB5 + KX3** below your callsign and grid. KX3 transmission uses USB audio in simplex DATA A at 14 MHz or higher. See the [SSTV guide](docs/kx3-manual/kx3/sstv.md).

## Build from source in VS Code

This source builds **v2.5.1-KX3-r1** with the ESP-IDF application version **v2.5.1-r1**. During FT8, FT4, JS8 and RTTY transmissions the Tab5 queues extra USB audio and defers background work to reduce interruptions. If the audio queue runs dry during a message, the Tab5 requests a return to receive.

1. Open the folder containing this README and the top-level `CMakeLists.txt` using **File → Open Folder**.
2. Install the recommended **ESP-IDF** extension by Espressif. Run **ESP-IDF: Open ESP-IDF Installation Manager** to install **v5.5.5** with the **ESP32-P4** tools, then **ESP-IDF: Select Current ESP-IDF Version** to select it. The build also uses Git, including when working from a ZIP.
3. Run **ESP-IDF: Build Your Project** from the Command Palette. The first build downloads the pinned dependencies and prepares the patched components in the build directory. You can build with the Tab5 disconnected.
4. To install your build on an existing KX3 installation, run **ESP-IDF: Execute Custom Task**. For a blank Tab5, select its programming port and run **ESP-IDF: Flash Your Project**.

The build writes the application to `build-v2.5.1-r1/qmx_panadapter.bin`. The filename comes from the upstream project. To build in an ESP-IDF Terminal, run

```sh
idf.py -B build-v2.5.1-r1 build
```

## Using the panadapter

The spectrum shows the current signal levels. The waterfall below it shows how those signals change over time. The screen photos show an earlier firmware build. For the Tab5 audio and radio settings, see the [KX3 operating guide](docs/kx3-manual/kx3/index.md).

![The Tab5 spectrum and waterfall on the 15-metre band](docs/images/tab5-spectrum.jpg)

When you enable reporting, the Tab5 sends **RadHive KX3 Panadapter** as the software name to PSK Reporter, along with your configured callsign and grid. Reports omit the firmware version. For questions about the KX3 port or its spots, contact [RadHive support](https://elekitsorparts.com/contact-us/).

## Logbooks and linked applications

QRZ and HamQTH receive `RadHive-KX3-Panadapter` as the program identifier. New ADIF logs, ADIF downloads, eQSL and WSJT-X use **RadHive KX3 Panadapter**. LoTW also receives the firmware version. The downloadable file is `RadHive-KX3-Panadapter.tq8`.

If your logging program filters by sender, select **RadHive KX3 Panadapter** in the WSJT-X integration or **KX3 Tab5** in Wavelog. Existing card paths and older archive headers remain readable. The firmware updates recognized legacy headers in downloaded copies without rewriting stored QSOs just to rename the program.

Keep a separate backup of your log before upgrading. This build adds checks for interrupted log rotation and startup recovery. These passed simulated power cuts. Physical power-loss testing is still pending. Avoid powering off while the device is saving.

## Following upstream

To prepare a KX3 update, see [the OTA release checklist](docs/kx3-ota.md).

Feature updates follow [QRP-Atlas releases](https://github.com/SteffenLav/QRP-Atlas/releases). RadHive maintains KX3 radio control and USB audio integration. SSTV uses the upstream receiver, encoder, screens and picture storage.

## Credits and license

Copyright © 2026 Steffen Lav (OZ1LAV)

Copyright © 2026 RadHive (KX3 modifications)

Modified for the Elecraft KX3 by RadHive, December 2026.

The firmware is released under the [GNU General Public License v3.0 (GPL-3.0)](LICENSE). Bundled components retain their respective license notices.

The browser uses Forge v1.3.1 to read LoTW certificates. [Forge license and copyright notice](main/net/www/FORGE-LICENSE.txt)
