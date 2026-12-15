"""Install a Tab5 build or a packaged Tab5 firmware image in the selected app slot."""
import argparse
import binascii
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from serial.tools import list_ports


def usb_port(selected):
    if selected and selected != "detect":
        return selected
    candidates = [p.device for p in list_ports.comports() if (p.vid, p.pid) == (0x303A, 0x1001)]
    if len(candidates) != 1:
        raise ValueError("Pass the Tab5 programming port as the last argument.")
    return candidates[0]


def active_slot(table, ota):
    slots = sorted((p for p in table if p.type == 0 and 0x10 <= p.subtype < 0x20),
                   key=lambda p: p.subtype)
    if not slots or [p.subtype for p in slots] != list(range(0x10, 0x10 + len(slots))):
        raise ValueError("Unexpected application slot layout.")
    # ESP-IDF stores one 32-byte selection record at the start of each sector.
    entries = []
    for offset in (0, 4096):
        seq, state, crc = struct.unpack_from("<I20xII", ota, offset)
        if seq != 0xffffffff and state not in (3, 4) and crc == binascii.crc32(ota[offset:offset+4], 0xffffffff):
            entries.append((seq, state))
    if not entries:
        if ota == b"\xff" * len(ota) and not any(p.type == 0 and p.subtype == 0 for p in table):
            return slots[0]
        raise ValueError("No valid OTA selection. Inspect the partition table before flashing.")
    seq, state = max(entries)
    if state == 1:
        raise ValueError("An OTA boot is pending verification. Boot the Tab5 normally before updating.")
    return slots[(seq - 1) % len(slots)]


def load_application(source, partition_table):
    if source.is_dir():
        desc = json.loads((source / "project_description.json").read_text())
        if desc["target"] != "esp32p4" or desc["project_name"] != "qmx_panadapter":
            raise ValueError("Select the Tab5 ESP32-P4 build directory.")
        partition = json.loads((source / "flasher_args.json").read_text())["partition-table"]
        offset = int(partition["offset"], 0)
        table = (source / partition["file"]).read_bytes()
        app = (source / desc["app_bin"]).read_bytes()
    else:
        # The release image starts at flash address zero and ends with ota_0.
        packed = source.read_bytes()
        offset = 0x8000
        table = packed[offset:offset + 0xc00]
        first_slot = partition_table.from_binary(table).find_by_name("ota_0")
        if first_slot is None:
            raise ValueError("The image has no ota_0 partition.")
        app = packed[first_slot.offset:]
    if (app[:1] != b"\xe9" or app[12:14] != b"\x12\x00" or
            app[80:112].rstrip(b"\0") != b"qmx_panadapter" or
            hashlib.sha256(app[:-32]).digest() != app[-32:]):
        raise ValueError("Invalid Tab5 application image or SHA-256 digest.")
    return offset, table, app


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="ESP-IDF build directory or packaged firmware .bin")
    parser.add_argument("port", nargs="?", default="detect")
    args = parser.parse_args()
    if not os.environ.get("IDF_PATH"):
        raise ValueError("Run this command in the ESP-IDF Terminal.")
    sys.path.insert(0, str(Path(os.environ["IDF_PATH"]) / "components/partition_table"))
    from gen_esp32part import PartitionTable
    table_offset, expected_table, raw = load_application(args.source, PartitionTable)
    port = usb_port(args.port)

    def run(*command, before="no_reset", after="no_reset", check=True):
        return subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32p4",
                               "--port", port, "--baud", "921600", "--connect-attempts", "2",
                               "--before", before, "--after", after, *command], check=check)

    print(f"{args.source}  App SHA256 {hashlib.sha256(raw).hexdigest()}", flush=True)
    if run("--no-stub", "read_mac", check=False).returncode:
        if run("--no-stub", "read_mac", before="default_reset", check=False).returncode:
            raise ValueError("Hold the Tab5 power button until its green LED blinks, release it, then run Update again.")
    with tempfile.TemporaryDirectory() as tmp:
        result = Path(tmp) / "readback.bin"

        def read_at(address, size):
            run("read_flash", hex(address), hex(size), str(result))
            return result.read_bytes()

        if read_at(table_offset, len(expected_table)) != expected_table:
            raise ValueError("Device and build partition tables differ. An application-only update cannot migrate the layout.")
        table = PartitionTable.from_binary(expected_table)
        selector = table.find_by_name("otadata")
        slot = active_slot(table, read_at(selector.offset, selector.size))
        if len(raw) > slot.size:
            raise ValueError(f"Firmware exceeds the size of {slot.name}.")
        image = Path(tmp) / "application.bin"
        image.write_bytes(raw)
        print(f"Updating {slot.name} at {slot.offset:#x} on {port}", flush=True)
        run("write_flash", hex(slot.offset), str(image))
        if read_at(slot.offset, len(raw)) != raw:
            raise ValueError("Application readback differs from the build.")
    print("Application readback verified. Restarting the Tab5.", flush=True)
    run("--no-stub", "read_mac", after="watchdog_reset")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
