"""Verify downloaded release ZIPs against the published sums and staged manual."""

import argparse
import hashlib
from pathlib import Path
import zipfile
import zlib


def payloads(platform):
    base = "multi-comp-2"
    if platform == "macos":
        for folder, extension in (("AU", "component"), ("CLAP", "clap"), ("VST3", "vst3")):
            yield f"{folder}/{base}.{extension}/Contents/MacOS/{base}"
            yield f"{folder}/{base}.{extension}/Contents/Info.plist"
    else:
        yield f"CLAP/{base}.clap"
        architecture, suffix = {
            "linux": ("x86_64-linux", "so"),
            "linux-arm64": ("aarch64-linux", "so"),
            "windows": ("x86_64-win", "vst3"),
        }[platform]
        yield f"VST3/{base}.vst3/Contents/{architecture}/{base}.{suffix}"
    if platform != "windows":
        suffix = "dylib" if platform == "macos" else "so"
        yield f"LV2/{base}.lv2/{base}.{suffix}"
        yield f"LV2/{base}.lv2/manifest.ttl"
        yield f"LV2/{base}.lv2/presets.ttl"
        yield f"LV2/{base}.lv2/{base}.ttl"


def verify(directory, manual):
    expected = {f"multi-comp-2-{p}.zip": p for p in ("linux", "linux-arm64", "macos", "windows")}
    records = (directory / "SHA256SUMS").read_text().splitlines()
    files = sorted(path.name for path in directory.glob("*.zip"))
    if files != sorted(expected):
        raise ValueError(f"Expected the four release archives, found {files}")
    sums = [line.split() for line in records]
    if any(len(row) != 2 for row in sums) or sorted(name for _, name in sums) != files:
        raise ValueError("Expected one checksum per release archive")
    pdf = manual.read_bytes()
    if not pdf.startswith(b"%PDF-"):
        raise ValueError("Supply the approved manual PDF from the website staging branch")
    for digest, name in sums:
        path = directory / name
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"{name} checksum mismatch")
        with zipfile.ZipFile(path) as archive:
            names = archive.namelist()
            if len(names) != len(set(names)):
                raise ValueError(f"{name} contains duplicate entries")
            for item in payloads(expected[name]):
                member = f"{path.stem}/{item}"
                if member not in names or not archive.getinfo(member).file_size:
                    raise ValueError(f"Missing or empty {member}")
            bundled = f"{path.stem}/multi-comp-2-manual.pdf"
            if bundled not in names or archive.read(bundled) != pdf:
                raise ValueError(f"{name} manual missing or different from staged PDF")
            damaged = archive.testzip()
            if damaged:
                raise ValueError(f"{name} contains damaged member {damaged}")
        print(f"{name} checksum, formats and manual verified")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("downloads", type=Path, help="Directory with SHA256SUMS and all four ZIPs")
    parser.add_argument("manual", type=Path, help="Approved PDF bundled for this release")
    args = parser.parse_args()
    try:
        verify(args.downloads, args.manual)
    except (OSError, ValueError, zipfile.BadZipFile, zlib.error) as error:
        parser.error(str(error))
