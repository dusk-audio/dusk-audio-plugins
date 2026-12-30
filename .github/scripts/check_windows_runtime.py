#!/usr/bin/env python3
# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
"""Fail when a Windows plugin needs a DLL of the C++ runtime redistributable.

  check_windows_runtime.py [--expect N] PATH [PATH ...]

The Windows download is the plugin alone, so on a computer where no other program has
installed the redistributable such a plugin does not load, and the host only reports that
it could not. A build machine never shows it: the compiler brings the DLLs along.

Checks every PE file at or below each PATH by its import and delay-import tables, whatever
its extension. --expect fails unless exactly N were found, so a package that lost a plugin
cannot pass. Tested on files built by test_check_windows_runtime.py.

VCOMP (OpenMP) has no static form, so linking the runtime statically cannot remove it.
MSVCRT.dll and ucrtbase.dll are part of Windows and pass.
"""
import argparse
from pathlib import Path
import re
import struct
import sys

import windows_pe

REDISTRIBUTABLE = re.compile(
    r"(?:(?:msvcp|msvcr|vcruntime|vcomp|concrt|vccorlib|vcamp|mfc|mfcm|atl)\d+\w*|ucrtbased)\.dll",
    re.IGNORECASE)


def imports(image):
    """The DLL names in an image's import and delay-import tables, in file order."""
    names = []
    # Each table is an array of descriptors that ends with an empty one. The DLL's name is
    # the fourth field of an import descriptor and the second of a delay-import one.
    for directory, size, name_field in ((windows_pe.IMPORT, 20, 12), (windows_pe.DELAY_IMPORT, 32, 4)):
        address, _ = image.directory(directory)
        if address == 0:
            continue
        at = image.offset(address)
        while any(descriptor := image.data[at:at + size]) or len(descriptor) < size:
            name, = struct.unpack_from("<I", descriptor, name_field)   # raises past the end of the file
            names.append(image.text(name))
            at += size
    return names


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--expect", type=int, metavar="N", help="fail unless exactly N files were checked")
    parser.add_argument("paths", nargs="+", type=Path, metavar="PATH")
    options = parser.parse_args(arguments)

    checked, failed = 0, 0
    for file, image in windows_pe.images(options.paths):
        checked += 1
        names = imports(image)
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
