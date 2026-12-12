#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Write a copy of Df2.exe whose PE section headers analysis tools understand.

    tools/pe_fix.py path/to/Df2.exe out/Df2.exe

Watcom's linker (2.18, 1999) leaves every section's VirtualSize at 0 and gives
the uninitialised .bss section a SizeOfRawData with no file data behind it
(PointerToRawData 0). Windows copes; Ghidra maps such sections as empty and
then cannot resolve the import, relocation and resource directories.

The copy gets, for each section, VirtualSize = the distance to the next
section (or to SizeOfImage), and SizeOfRawData = 0 where PointerToRawData is
0. Nothing else changes; the code and data bytes are identical.
"""
import struct
import sys


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    src, dst = sys.argv[1], sys.argv[2]
    data = bytearray(open(src, "rb").read())

    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        print(f"{src}: not a PE file", file=sys.stderr)
        return 1
    nsect, opt_size = struct.unpack_from("<H12xH", data, pe + 6)
    opt = pe + 24
    size_of_image = struct.unpack_from("<I", data, opt + 56)[0]
    table = opt + opt_size

    sections = []
    for i in range(nsect):
        off = table + 40 * i
        name = data[off:off + 8].rstrip(b"\0").decode("latin-1")
        vsize, va, rawsize, rawptr = struct.unpack_from("<4I", data, off + 8)
        sections.append([off, name, vsize, va, rawsize, rawptr])

    sections.sort(key=lambda s: s[3])
    for i, (off, name, vsize, va, rawsize, rawptr) in enumerate(sections):
        end = sections[i + 1][3] if i + 1 < len(sections) else size_of_image
        new_vsize = vsize or (end - va)
        new_rawsize = 0 if rawptr == 0 else rawsize
        struct.pack_into("<I", data, off + 8, new_vsize)
        struct.pack_into("<I", data, off + 16, new_rawsize)
        print(f"{name:8} va {va:#09x} vsize {vsize:#x} -> {new_vsize:#x}"
              f"  raw {rawsize:#x} -> {new_rawsize:#x}")

    open(dst, "wb").write(data)
    return 0


if __name__ == "__main__":
    sys.exit(main())
