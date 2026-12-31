"""Create or verify the stable KX3 OTA feed for a matching USB and signed app pair. No publishing."""
import argparse
import hashlib
import json
from pathlib import Path

from kx3_ota import APP_OFFSET, ENVELOPE, TARGET, from_usb, verify


def manifest(image):
    layout, app = from_usb(image)
    data = image.with_suffix(".kx3").read_bytes()
    version = verify(data)
    if data[ENVELOPE:APP_OFFSET] != layout or data[APP_OFFSET:] != app:
        raise ValueError("Signed package does not match the USB layout and application")
    return dict(target=TARGET, version=version, size=len(data), sha256=hashlib.sha256(data).hexdigest())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('--check', action='store_true', help='compare only, without writing')
    args = parser.parse_args()
    image = args.image.resolve()
    dest = image.with_name('latest.json')
    try:
        info = manifest(image)
        result = (json.dumps(info, indent=2) + "\n").encode()
        if args.check:
            if dest.read_bytes() != result:
                raise ValueError("Manifest does not match the package")
        else:
            tmp = dest.with_suffix(".json.tmp")
            tmp.write_bytes(result)
            tmp.replace(dest)
        print(dest, info["version"], info["sha256"])
    except (ValueError, OSError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
