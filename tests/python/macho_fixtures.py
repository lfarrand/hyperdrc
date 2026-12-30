# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Small Mach-O fixtures shared by archive and plugin lookup tests."""
import struct

ARM = 0x0100000C
X64 = 0x01000007


def fake_macho(cpu, filetype=2, magic=b"\xcf\xfa\xed\xfe"):
    # One file-backed __TEXT segment, LC_MAIN and a few bytes of code.
    header = magic + struct.pack("<7I", cpu, 0, filetype, 2, 96, 0, 0)
    text = struct.pack("<II16s4Q4I", 0x19, 72, b"__TEXT", 0, 4096, 0, 136, 7, 5, 0, 0)
    main = struct.pack("<IIQQ", 0x80000028, 24, 128, 0)
    return header + text + main + bytes(8)


def universal(cpus=(X64, ARM), endian=">", wide=False):
    """Place slices beyond the initial 4 KiB read, in either fat_arch format."""
    header = struct.pack(endian + "II", 0xCAFEBABF if wide else 0xCAFEBABE, len(cpus))
    data = bytearray(header)
    for i, cpu in enumerate(cpus, 1):
        image = fake_macho(cpu)
        fields = (cpu, 0, i * 4096, len(image), 12)
        if wide:
            data.extend(struct.pack(endian + "IIQQII", *fields, 0))
        else:
            data.extend(struct.pack(endian + "IIIII", *fields))
    for i, cpu in enumerate(cpus, 1):
        data.extend(bytes(i * 4096 - len(data)))
        data.extend(fake_macho(cpu))
    return bytes(data)


def invalid_images():
    """One broken field at a time. The first fat slice matches arm64 and must not mask errors."""
    thin = fake_macho(ARM)
    for n in (1, 3, 4, 16, 31, 32, 100, 127, 128, 135):
        yield "thin length %d" % n, thin[:n]
    for name, offset, value in (
        ("no commands", 16, 0), ("too many commands", 16, 13),
        ("short command area", 20, 88), ("unused command bytes", 20, 104),
        ("zero command", 36, 0), ("unaligned command", 36, 71),
        ("short segment", 36, 64), ("past commands", 36, 104),
        ("segment offset", 72, 1), ("segment length", 80, 137),
        ("missing section", 96, 1), ("wrong main size", 108, 16),
        ("entry in header", 112, 8), ("entry past file", 112, 136),
    ):
        yield name, thin[:offset] + struct.pack("<I", value) + thin[offset + 4:]
    one = thin[:16] + struct.pack("<I", 1) + thin[20:32]
    yield "no segment or main", one + struct.pack("<II", 1, 96) + thin[40:]
    yield "missing second command", thin[:32] + struct.pack("<II", 1, 96) + thin[40:]
    fat = universal((ARM, X64))
    for n in (2, 3, 4, 7, 8, 47, 4096, len(fat) - 1):
        yield "fat length %d" % n, fat[:n]
    for name, offset, value in (
        ("empty table", 4, 0), ("impossible count", 4, 0xffffffff),
        ("slice in table", 16, 0), ("unaligned", 16, 4095),
        ("bad alignment", 24, 64), ("overlap", 36, 4096),
        ("wrong cpu", 28, ARM), ("slice too short", 40, 135),
        ("invalid second slice", 8192, 0),
    ):
        yield name, fat[:offset] + struct.pack(">I", value) + fat[offset + 4:]
    wide = universal(wide=True)
    yield "fat_arch_64 reserved", wide[:36] + struct.pack(">I", 1) + wide[40:]
