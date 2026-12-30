#!/usr/bin/env python3
# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
"""Run the C++ runtime check on PE files built here: what it must reject, and what it must pass."""
import contextlib
import io
from pathlib import Path
import struct
import tempfile

import check_windows_runtime as check
import windows_pe

# The redistributable's DLLs, release and debug, and DLLs that Windows itself has.
REJECT = ("MSVCP140.dll", "msvcp140_1.dll", "MSVCP140_ATOMIC_WAIT.dll", "MSVCR120.dll", "VCRUNTIME140.dll",
          "VCRUNTIME140_1.dll", "VCRUNTIME140D.dll", "VCOMP140.DLL", "CONCRT140.dll", "vccorlib140.dll",
          "mfc140u.dll", "atl110.dll", "ucrtbased.dll")
PASS = ("KERNEL32.dll", "USER32.dll", "OPENGL32.dll", "MSVCRT.dll", "ucrtbase.dll", "ATL.DLL", "msvcp_win.dll",
        "api-ms-win-crt-runtime-l1-1-0.dll")


def image(normal=(), delayed=(), plus=True, debug=()):
    """A PE file with these import and delay-import tables, in a section whose address is not its file offset, and
    a debug directory of these (type, content) entries."""
    address, raw = 0x3000, 0x400
    names, body = {}, bytearray(b"\0" * 0x20)   # a non-zero start, so a table's address is not the section's

    def place(blob):
        at = address + len(body)
        body.extend(blob)
        return at

    for name in (*normal, *delayed):
        names[name] = place(name.encode() + b"\0")
    # The first field that is not the name stays set: an empty descriptor is what ends each table.
    imports = b"".join(struct.pack("<IIIII", 1, 0, 0, names[name], 1) for name in normal) + b"\0" * 20
    delays = b"".join(struct.pack("<8I", 1, names[name], 0, 0, 0, 0, 0, 0) for name in delayed) + b"\0" * 32
    directories = [(0, 0)] * 16
    if normal:
        directories[windows_pe.IMPORT] = (place(imports), len(imports))
    if delayed:
        directories[windows_pe.DELAY_IMPORT] = (place(delays), len(delays))
    if debug:
        places = [(kind, len(content), place(content)) for kind, content in debug]
        entries = b"".join(struct.pack("<IIHHIIII", 0, 0, 0, 0, kind, size, at, at - address + raw)
                           for kind, size, at in places)
        directories[windows_pe.DEBUG] = (place(entries), len(entries))

    fixed = 112 if plus else 96                 # the optional header up to its data directories
    optional = bytearray(fixed)
    struct.pack_into("<H", optional, 0, windows_pe.PE32_PLUS if plus else windows_pe.PE32)
    struct.pack_into("<I", optional, fixed - 4, len(directories))
    optional += b"".join(struct.pack("<II", *entry) for entry in directories)
    coff = struct.pack("<HHIIIHH", 0x8664 if plus else 0x14C, 1, 0, 0, 0, len(optional), 0x2022)
    section = struct.pack("<8sIIIIIIHHI", b".rdata", len(body), address, len(body), raw, 0, 0, 0, 0, 0)
    head = b"MZ" + b"\0" * 58 + struct.pack("<I", 0x80) + b"\0" * 64
    head += b"PE\0\0" + coff + optional + section
    assert len(head) <= raw
    return head.ljust(raw, b"\0") + bytes(body)


def run(*arguments):
    output = io.StringIO()
    with contextlib.redirect_stdout(output):
        status = check.main([str(argument) for argument in arguments])
    return status, output.getvalue()


def main():
    assert check.imports(windows_pe.Image(image())) == []
    for plus in (True, False):
        built = windows_pe.Image(image(("A.dll", "B.dll"), ("C.dll",), plus))
        assert check.imports(built) == ["A.dll", "B.dll", "C.dll"]

    with tempfile.TemporaryDirectory(prefix="dusk-windows-runtime-") as temporary:
        package = Path(temporary) / "plugin-windows"
        clap = package / "CLAP/plugin.clap"
        vst3 = package / "VST3/plugin.vst3/Contents/x86_64-win/plugin.vst3"
        for file in (clap, vst3):
            file.parent.mkdir(parents=True)
            file.write_bytes(image(PASS))
        (package / "LICENSE").write_text("not a program\n")
        (package / "manual.pdf").write_bytes(b"MZ, but not a program either".ljust(200))
        status, output = run("--expect", "2", package)
        assert status == 0 and "2 Windows program files need no" in output, output

        # Each DLL alone, among system DLLs, in either table, in either file.
        for name in REJECT:
            for file in (clap, vst3):
                for tables in ((PASS + (name,), ()), ((name,) + PASS, ()), (PASS, (name,))):
                    file.write_bytes(image(*tables))
                    status, output = run("--expect", "2", package)
                    assert status == 1 and f"{file.name} needs {name}," in output, (name, file, output)
                file.write_bytes(image(PASS))

        # A package that lost a plugin, or gained a file, or holds none.
        assert run("--expect", "3", package)[0] == 1
        extra = package / "helper.dll"
        extra.write_bytes(image(PASS))
        assert run("--expect", "2", package)[0] == 1
        assert run(package)[0] == 0
        empty = Path(temporary) / "empty"
        empty.mkdir()
        assert run(empty)[0] == 1
        # A file named on the command line has to be a program, and a damaged one is no pass.
        for bad in (package / "LICENSE", package / "damaged.dll"):
            if not bad.exists():
                bad.write_bytes(image(PASS)[:0x410])
            try:
                run(bad)
            except (ValueError, struct.error):
                continue
            raise AssertionError(f"{bad} passed")
    print(f"C++ runtime check: {len(REJECT)} redistributable DLLs reject in both import tables, {len(PASS)} system "
          "DLLs pass, lost and damaged files reject")


if __name__ == "__main__":
    main()
