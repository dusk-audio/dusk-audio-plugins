#!/usr/bin/env python3
# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
"""Fail when a Windows plugin needs a DLL of the C++ runtime redistributable.

  check_windows_runtime.py [--expect N] PATH [PATH ...]

The Windows download is the plugin alone, so on a computer where no other program has
installed the redistributable such a plugin does not load, and the host only reports that
it could not. A build machine never shows it: the compiler brings the DLLs along.

Checks every PE file at or below each PATH by its import and delay-import tables, whatever
its extension (.vst3, .clap and .dll are all DLLs). --expect fails unless exactly N were
found, so a package that lost a plugin cannot pass. Reads the files directly: no dumpbin,
and the same check runs on every OS (test_check_windows_runtime.py).

VCOMP (OpenMP) has no static form, so linking the runtime statically cannot remove it.
MSVCRT.dll and ucrtbase.dll are part of Windows and pass.
"""
import argparse
from pathlib import Path
import re
import struct
import sys

REDISTRIBUTABLE = re.compile(
    r"(?:(?:msvcp|msvcr|vcruntime|vcomp|concrt|vccorlib|vcamp|mfc|mfcm|atl)\d+\w*|ucrtbased)\.dll",
    re.IGNORECASE)

IMPORT, DELAY_IMPORT = 1, 13          # data directory entries
PE32, PE32_PLUS = 0x10B, 0x20B        # optional header magic


class NotPE(Exception):
    """The file is not a PE image."""


def imports(data):
    """The DLL names in a PE image's import and delay-import tables, in file order."""
    if data[:2] != b"MZ" or len(data) < 0x40:
        raise NotPE
    header, = struct.unpack_from("<I", data, 0x3C)
    if data[header:header + 4] != b"PE\0\0":
        raise NotPE
    sections, = struct.unpack_from("<H", data, header + 6)
    optional_size, = struct.unpack_from("<H", data, header + 20)
    optional = header + 24
    magic, = struct.unpack_from("<H", data, optional)
    if magic not in (PE32, PE32_PLUS):
        raise ValueError(f"unknown optional header 0x{magic:X}")
    count_at = optional + (108 if magic == PE32_PLUS else 92)
    directories, = struct.unpack_from("<I", data, count_at)

    table = []
    for index in range(sections):
        at = optional + optional_size + 40 * index
        virtual_size, address, raw_size, raw = struct.unpack_from("<IIII", data, at + 8)
        table.append((address, max(virtual_size, raw_size), raw))

    def offset(address):
        for start, size, raw in table:
            if start <= address < start + size:
                return raw + address - start
        raise ValueError(f"address 0x{address:X} is in no section")

    def text(address):
        at = offset(address)
        return data[at:data.index(b"\0", at)].decode("ascii")

    names = []
    # Each table is an array of descriptors that ends with an empty one. The DLL's name is
    # the fourth field of an import descriptor and the second of a delay-import one.
    for directory, size, name_field in ((IMPORT, 20, 12), (DELAY_IMPORT, 32, 4)):
        if directory >= directories:
            continue
        address, = struct.unpack_from("<I", data, count_at + 4 + 8 * directory)
        if address == 0:
            continue
        at = offset(address)
        while any(descriptor := data[at:at + size]) or len(descriptor) < size:
            name, = struct.unpack_from("<I", descriptor, name_field)   # raises past the end of the file
            names.append(text(name))
            at += size
    return names


def images(paths):
    """(path, imported DLL names) of every PE file at or below `paths`."""
    for path in paths:
        files = sorted(p for p in path.rglob("*") if p.is_file()) if path.is_dir() else [path]
        for file in files:
            try:
                yield file, imports(file.read_bytes())
            except NotPE:
                if not path.is_dir():
                    raise ValueError(f"{file} is not a Windows program file") from None


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--expect", type=int, metavar="N", help="fail unless exactly N files were checked")
    parser.add_argument("paths", nargs="+", type=Path, metavar="PATH")
    options = parser.parse_args(arguments)

    checked, failed = 0, 0
    for file, names in images(options.paths):
        checked += 1
        needed = [name for name in names if REDISTRIBUTABLE.fullmatch(name)]
        print(f"{file}: {', '.join(names) or 'no imports'}")
        if needed:
            failed += 1
            print(f"::error::{file.name} needs {', '.join(needed)}, which the download does not hold: "
                  "link the C++ runtime into the plugin (CMAKE_MSVC_RUNTIME_LIBRARY)")
    if checked == 0 or (options.expect is not None and checked != options.expect):
        print(f"::error::checked {checked} Windows program files, expected {options.expect or 'at least one'}")
        return 1
    if failed:
        return 1
    print(f"{checked} Windows program files need no C++ runtime redistributable")
    return 0


if __name__ == "__main__":
    sys.exit(main())
