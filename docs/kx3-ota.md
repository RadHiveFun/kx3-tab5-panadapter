# Preparing KX3 Tab5 firmware updates

The updater reads `firmware/latest.json` from the main branch of
[RadHiveFun/kx3-tab5-panadapter](https://github.com/RadHiveFun/kx3-tab5-panadapter).
It constructs the signed package URL from the release tag in that same repository.
It never accepts an alternate host, a redirect or a URL in the manifest.
The OTA compatibility tag must exactly match the version in the application.
A GitHub release attachment alone will not provide the file.

## Version names for KX3 releases

Use `vX.Y.Z-KX3-rN` for the public release title, source tag and display.
Start N at 1 for each new upstream version and increment it for each KX3 revision.
Set `PROJECT_VER` to `vX.Y.Z-rN`. The firmware derives the public label from
that ID. The updater shipped in v2.5.1 only accepts the shorter ID. Keep it
in both filenames, the manifest, application header and compatibility tag.
Never change an existing tag. Point both tags at the same source and binaries.

For example, publish `v2.5.1-KX3-r1` and `v2.5.1-r1` at one commit. Verify
the public source ZIP and the compatibility tag's package before updating the
feed on main. Keep the label on the GitHub release and use the shorter ID
when checking the package. Status API clients can read `update.running_label`
and `update.target_label` for display while continuing to use the original IDs.

## Installation paths

- The merged `.bin` is for initial USB installation and recovery. Use the USB updater for a configured Tab5. The factory command overwrites early flash partitions.
- The `.kx3` file is a signed application update. Only the Tab5 can request the download and confirm installation. The browser displays status.
- The `radhive-kx3-tab5-v2` feed advertises the size and SHA-256 of the entire `.kx3` file. The target changed because earlier KX3 test clients expected a merged USB image. Install a signed-update-capable build once by USB, even on an earlier v2.5.1 test device. The updater accepts strictly newer versions only.

## Signing identity

Building from source and verifying downloads require only the public key in
`main/net/kx3_ota_key.h`. The maintainer keeps the matching P-256 private key
outside the source tree and backs it up privately. Retain that identity for
future KX3 updates. A replacement key requires a deliberate migration.
The installer, repository and device never need the private key.

## Local packaging

Use the public source tree and the ESP-IDF 5.5.5 terminal. Set `v` to
the version embedded in the application. Older releases without a revision remain valid. Use at most
four digits per component. Development builds are outside this channel.
For signing, set `KX3_OTA_KEY` to the path of the existing private PEM file
(mode 0600). Use a new version and output filenames for a new release.
The packer refuses to overwrite a package. Reuse the exact signed bytes for
testing and publication.

```sh
v=v2.5.1-r1
d="build-$v"
p="firmware/kx3-tab5-$v.bin"
idf.py -B "$d" build
python -m esptool --chip esp32p4 merge_bin -o "$p" --flash_mode dio --flash_freq 40m --flash_size 16MB \
  0x2000 "$d/bootloader/bootloader.bin" 0x8000 "$d/partition_table/partition-table.bin" \
  0x10000 "$d/qmx_panadapter.bin"
python tools/kx3_ota.py pack "$p" --key "${KX3_OTA_KEY:?Set the existing signing key path}"
python tools/kx3_ota.py verify "${p%.bin}.kx3"
python tools/kx3_ota_manifest.py "$p"
python tools/kx3_ota_manifest.py --check "$p"
```

These commands only build and validate local files. Check the version,
file size, SHA-256 and README download links. Retain upstream's bootloader
rollback option. Keep the KX3 identifier in the custom app descriptor at
offset 288, since the upstream app shares the project name. The merged
image must use the existing KX3 layout and fit both application slots.
A change to the bootloader, layout or hardware target that requires a
USB installation needs a separate release plan.

## Before rollout

- Exercise checks, interrupted downloads, both slot directions and a
  restart before installation. On a test Tab5, verify the new build,
  settings, QSO log, CAT and receive after restart. Confirm the previous
  application starts after an interrupted first boot before sign-off.
- Keep the source, USB image and signed package together under the exact release tag. Leave the main branch feed unchanged until verification.
  Confirm that `https://raw.githubusercontent.com/RadHiveFun/kx3-tab5-panadapter/refs/tags/<version>/firmware/kx3-tab5-<version>.kx3`
  returns the exact signed package. Compare it byte for byte and run the verification command on the downloaded file. Keep published tags unchanged.
- Publish the matching `firmware/latest.json` on main only when the
  tagged image is available. Changing this file advertises the update.
  Compare the public feed and binary to the local files. Verify an older
  OTA-capable Tab5 displays the offer and waits for both confirmations.
- To withdraw an offer, restore a previous known-good signed-channel manifest. Devices
  already running a newer build need a higher revision for a correction,
  or USB recovery. Automatic checks never downgrade the installed app.

## Verification and recovery

HTTPS uses the ESP-IDF certificate bundle. The release list is a notification
and download checksum. The embedded KX3 public key authenticates the package
independently. An incorrect feed can offer an update that fails verification.
Neither a repository token nor a private signing key is stored on the Tab5.

The signed package uses the G90 envelope convention with a KX3 magic value,
a separate key and a signed flash layout fingerprint.

| Byte offset | Contents |
| --- | --- |
| 0–7 | ASCII `KX3OTA1` followed by one zero byte |
| 8–11 | Application length, little endian |
| 12–43 | Application SHA-256 |
| 44–127 | One-byte DER signature length, ECDSA signature, then zero padding |
| 128–159 | SHA-256 of 0xc00 bytes at flash address 0x8000 |
| 160 onward | Unmodified ESP32-P4 application from USB image offset 0x10000 |

ECDSA P-256 with SHA-256 covers bytes 0–43, bytes 128–159 and the application
prefix through the terminating zero of the product descriptor at application
offset 288. The device compares the signed layout with its own partition
table and verifies the signature before opening the inactive slot.
Only application bytes are written. A complete transfer must match both
the feed checksum and the signed application digest, then pass ESP-IDF
image validation. The signature applies to the OTA application path.
Keep the USB recovery image and its checksum separately.

The existing boot selection remains in place until **Install & restart**.
The upstream startup checkpoint confirms a successful trial boot.
See [ESP-IDF OTA and rollback](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/system/ota.html).
Keep a backup of station data.
