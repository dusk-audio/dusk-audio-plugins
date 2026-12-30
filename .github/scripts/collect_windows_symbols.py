#!/usr/bin/env python3
# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
"""Copy each plugin of a Windows package, with the symbol file (.pdb) of its link, into a folder of their own.

  collect_windows_symbols.py [--expect N] PACKAGE OUTPUT

A crash log from Windows gives a fault as an offset into the plugin (util/CrashLog.hpp). Only
the symbol file of the same link turns that into a function, so it is kept for every release:

  llvm-symbolizer --obj=OUTPUT/.../plugin.vst3 --relative-address 0x1abcd

The linker writes into the plugin where its symbol file is and which one it is. Both are
followed here, so the VST3 cannot end up with the symbols of the CLAP. Fails for a plugin
without them, when not exactly N plugins were found, and when the package itself holds a
.pdb: it is no part of the download.
"""
import argparse
from pathlib import Path
import shutil
import struct
import sys

import windows_pe

CODEVIEW = 2                                              # debug directory entry type
PDB_MAGIC = b"Microsoft C/C++ MSF 7.00\r\n\x1aDS\0\0\0"


def symbol_file(image):
    """The path and the GUID of the symbol file a PE image was linked with, or None."""
    address, size = image.directory(windows_pe.DEBUG)
    entries = image.offset(address) if size else 0
    for at in range(entries, entries + size, 28):
        kind, length, _, raw = struct.unpack_from("<4I", image.data, at + 12)
        record = image.data[raw:raw + length]
        if kind == CODEVIEW and record[:4] == b"RSDS":
            return Path(record[24:record.index(b"\0", 24)].decode("utf-8")), record[4:20]
    return None


def guid(pdb):
    """The GUID in a symbol file: in its second stream, found through its directory."""
    if pdb[:32] != PDB_MAGIC:
        raise ValueError("not a symbol file")
    block, _, _, length, _, block_map = struct.unpack_from("<6I", pdb, 32)

    def join(numbers, size):
        return b"".join(pdb[number * block:(number + 1) * block] for number in numbers)[:size]

    def blocks(size):
        return (size + block - 1) // block

    directory = join(struct.unpack_from(f"<{blocks(length)}I", pdb, block_map * block), length)
    streams, first, second = struct.unpack_from("<3I", directory)
    skipped = 0 if first == 0xFFFFFFFF else blocks(first)      # a stream that was removed has no blocks
    numbers = struct.unpack_from(f"<{blocks(second)}I", directory, 4 * (1 + streams + skipped))
    return join(numbers, second)[12:28]


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--expect", type=int, metavar="N", help="fail unless exactly N plugins were found")
    parser.add_argument("package", type=Path, metavar="PACKAGE")
    parser.add_argument("output", type=Path, metavar="OUTPUT")
    options = parser.parse_args(arguments)

    found, failed = 0, False
    for file, image in windows_pe.images([options.package]):
        found += 1
        record = symbol_file(image)
        if record is None:
            print(f"::error::{file} was linked without a symbol file (/DEBUG)")
            failed = True
            continue
        symbols, identity = record
        if not symbols.is_file() or guid(symbols.read_bytes()) != identity:
            print(f"::error::{symbols}, the symbol file of {file}, is missing or belongs to another link")
            failed = True
            continue
        folder = options.output / file.relative_to(options.package).parent
        folder.mkdir(parents=True, exist_ok=True)
        shutil.copy2(file, folder)
        shutil.copy2(symbols, folder)
        print(f"{file}: {symbols.name}, {symbols.stat().st_size / 1e6:.1f} MB")
    for stray in options.package.rglob("*.pdb"):
        print(f"::error::{stray} is in the package, which is what users download")
        failed = True
    if found == 0 or (options.expect is not None and found != options.expect):
        print(f"::error::found {found} Windows program files, expected {options.expect or 'at least one'}")
        failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
