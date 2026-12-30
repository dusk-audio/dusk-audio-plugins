#!/usr/bin/env python3
# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
"""Run the collection of the Windows symbol files on programs and symbol files built here."""
import contextlib
import io
from pathlib import Path
import struct
import tempfile

import collect_windows_symbols as collect
from test_check_windows_runtime import image

COMPILER_FEATURES = 12   # another debug directory entry type, which the linker writes as well


def pdb(identity, removed_stream=False, size=9000):
    """A symbol file with this GUID, its second stream in two blocks that do not follow each other."""
    block = 64
    info = struct.pack("<III", 20000404, 1, 1) + identity + b"names".ljust(size - 28, b"\1")
    content = [info[at:at + block].ljust(block, b"\0") for at in range(0, len(info), block)]
    first = 0xFFFFFFFF if removed_stream else 100          # the stream before it: none, or two blocks long
    used = 5 + (0 if removed_stream else 2)
    order = [used + len(content) - 1 - index for index in range(len(content))]
    directory = struct.pack("<3I", 2, first, len(info))
    if not removed_stream:
        directory += struct.pack("<2I", 5, 6)
    directory += struct.pack(f"<{len(order)}I", *order)
    directory_at = used + len(content)
    pages = [directory[at:at + block].ljust(block, b"\0") for at in range(0, len(directory), block)]
    listing = struct.pack(f"<{len(pages)}I", *range(directory_at, directory_at + len(pages)))
    map_at = directory_at + len(pages)
    head = collect.PDB_MAGIC + struct.pack("<6I", block, 1, 0, len(directory), 0, map_at)
    blocks = [head.ljust(block, b"\0")] + [b"\0" * block] * (used - 1)
    blocks += [content[order.index(at)] for at in range(used, used + len(content))]
    return b"".join(blocks + pages) + listing.ljust(block, b"\0")


def linked(path, identity):
    """A program whose link wrote the symbol file at `path`."""
    record = b"RSDS" + identity + struct.pack("<I", 3) + str(path).encode() + b"\0"
    return image(("KERNEL32.dll",), debug=((COMPILER_FEATURES, b"\0" * 20), (collect.CODEVIEW, record)))


def run(*arguments):
    output = io.StringIO()
    with contextlib.redirect_stdout(output):
        status = collect.main([str(argument) for argument in arguments])
    return status, output.getvalue()


def main():
    one, two = bytes(range(16)), bytes(range(16, 32))
    for removed_stream in (True, False):
        assert collect.guid(pdb(one, removed_stream)) == one

    with tempfile.TemporaryDirectory(prefix="dusk-windows-symbols-") as temporary:
        root = Path(temporary)
        package, symbols = root / "plugin-windows", root / "build/symbols"
        clap = package / "CLAP/plugin.clap"
        vst3 = package / "VST3/plugin.vst3/Contents/x86_64-win/plugin.vst3"
        links = {clap: (symbols / "plugin-clap.pdb", one), vst3: (symbols / "plugin-vst3.pdb", two)}
        symbols.mkdir(parents=True)
        for file, (path, identity) in links.items():
            file.parent.mkdir(parents=True)
            file.write_bytes(linked(path, identity))
            path.write_bytes(pdb(identity))
        (package / "LICENSE").write_text("not a program\n")

        output = root / "kept"
        status, text = run("--expect", "2", package, output)
        assert status == 0, text
        kept = sorted(str(file.relative_to(output)) for file in output.rglob("*") if file.is_file())
        assert kept == ["CLAP/plugin-clap.pdb", "CLAP/plugin.clap",
                        "VST3/plugin.vst3/Contents/x86_64-win/plugin-vst3.pdb",
                        "VST3/plugin.vst3/Contents/x86_64-win/plugin.vst3"], kept
        for file, (path, _) in links.items():
            beside = output / file.relative_to(package).parent
            assert (beside / file.name).read_bytes() == file.read_bytes()
            assert (beside / path.name).read_bytes() == path.read_bytes()

        def rejects(reason, *arguments):
            status, text = run(*arguments, package, root / "rejected")
            assert status == 1 and reason in text, (reason, status, text)

        rejects("found 2", "--expect", "3")
        path, identity = links[clap]
        for broken in (pdb(two), None):                    # of the other plugin's link; not there
            path.unlink()
            if broken is not None:
                path.write_bytes(broken)
            rejects("is missing or belongs to another link")
        path.write_bytes(pdb(identity))
        for without in (image(), image(debug=((COMPILER_FEATURES, b"\0" * 20),))):
            clap.write_bytes(without)
            rejects("was linked without a symbol file")
        clap.write_bytes(linked(path, identity))
        shipped = vst3.with_suffix(".pdb")
        shipped.write_bytes(pdb(two))
        rejects("is in the package")
        shipped.unlink()
        assert run("--expect", "2", package, output)[0] == 0
        path.write_bytes(b"not a symbol file")
        try:
            run(package, output)
        except ValueError:
            pass
        else:
            raise AssertionError("a file that is no symbol file passed")
        for file in links:
            file.unlink()
        rejects("found 0")
    print("Windows symbols: each plugin keeps its own; missing, swapped, foreign and shipped symbol files reject")


if __name__ == "__main__":
    main()
