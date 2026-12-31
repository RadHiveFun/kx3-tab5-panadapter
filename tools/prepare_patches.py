"""Apply the release patches to build-local component copies and verify their hashes."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

PATCHES = Path(__file__).resolve().parent / "patches"


def digest(path):
    return hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest()


def copy_sdk_components(root, files):
    sdk = Path(os.environ["IDF_PATH"])
    components = {Path(name).parts[1] for name in files if name.startswith("components/")}
    for name in sorted(components):
        target = root / "components" / name
        if target.is_dir():
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
            staged = Path(tmp) / name
            shutil.copytree(sdk / "components" / name, staged,
                            ignore=shutil.ignore_patterns(".git", ".DS_Store"))
            staged.rename(target)


def prepare(root, check_only):
    files = json.loads((PATCHES / "sha256.json").read_text())
    if not check_only:
        copy_sdk_components(root, files)
    # Accept only our pinned earlier checker on incremental upgrades.
    # Apply the full patch to its pristine SDK source in staging.
    old_checker = "a452a79c6aa0993a436a94bfece27a3c1b26e5003b6799ca5dbeb368c117ef3c"
    pending = {}
    for name, (original, patched) in files.items():
        source = root / name
        actual = digest(source)
        if actual == patched:
            continue
        if (not check_only and name == "components/spiffs/spiffs/src/spiffs_check.c"
                and actual == old_checker):
            source = Path(os.environ["IDF_PATH"]) / name
            actual = digest(source)
        if check_only or actual != original:
            raise SystemExit(f"Unexpected component source: {name}. Clean the build and select ESP-IDF v5.5.5.")
        pending[name] = source
    if pending:
        with tempfile.TemporaryDirectory() as tmp:
            stage = Path(tmp).resolve()
            for name in pending:
                dest = stage / name
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(pending[name].read_bytes().replace(b"\r\n", b"\n"))
            cmd = ["git", "apply", "--whitespace=nowarn", *("--include=" + name for name in pending),
                   str(PATCHES / "tab5.patch")]
            subprocess.run(cmd, cwd=stage, check=True,
                           env={**os.environ, "GIT_CEILING_DIRECTORIES": str(stage.parent)})
            for name in pending:
                if digest(stage / name) != files[name][1]:
                    raise SystemExit(f"Patched source failed verification: {name}")
            for name in pending:
                target = root / name
                with tempfile.NamedTemporaryFile(dir=target.parent, delete=False) as output:
                    output.write((stage / name).read_bytes())
                os.replace(output.name, target)
    print(f"Verified {len(files)} patched Tab5 dependency files.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    prepare(args.directory.resolve(), args.check)
