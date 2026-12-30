# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
"""What the checks of the Windows packages read from a PE file (.vst3, .clap and .dll are all DLLs), without dumpbin
and so on every OS: check_windows_runtime.py, collect_windows_symbols.py."""
import struct

IMPORT, DEBUG, DELAY_IMPORT = 1, 6, 13   # data directory entries
PE32, PE32_PLUS = 0x10B, 0x20B           # optional header magic


class NotPE(Exception):
    """The file is not a PE image."""


class Image:
    def __init__(self, data):
        self.data = data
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
        self._directories = optional + (108 if magic == PE32_PLUS else 92)
        self._sections = []
        for index in range(sections):
            at = optional + optional_size + 40 * index
            virtual_size, address, raw_size, raw = struct.unpack_from("<IIII", data, at + 8)
            self._sections.append((address, max(virtual_size, raw_size), raw))

    def directory(self, index):
        """The address and size of a data directory entry, both 0 when the image has none."""
        count, = struct.unpack_from("<I", self.data, self._directories)
        if index >= count:
            return 0, 0
        return struct.unpack_from("<II", self.data, self._directories + 4 + 8 * index)

    def offset(self, address):
        """Where in the file the byte at `address` is."""
        for start, size, raw in self._sections:
            if start <= address < start + size:
                return raw + address - start
        raise ValueError(f"address 0x{address:X} is in no section")

    def text(self, address):
        at = self.offset(address)
        return self.data[at:self.data.index(b"\0", at)].decode("ascii")


def images(paths):
    """(path, Image) of every PE file at or below `paths`."""
    for path in paths:
        files = sorted(p for p in path.rglob("*") if p.is_file()) if path.is_dir() else [path]
        for file in files:
            try:
                yield file, Image(file.read_bytes())
            except NotPE:
                if not path.is_dir():
                    raise ValueError(f"{file} is not a Windows program file") from None
