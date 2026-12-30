# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Select a HyperDRC executable for the host platform."""
import os
import platform
import shutil
import struct
import sys

HERE = os.path.dirname(os.path.realpath(__file__))  # realpath: works when the plugin folder is a symlink
EXE = "hyperdrc.exe" if os.name == "nt" else "hyperdrc"


def host_platform_dir(sys_platform=None, machine=None):
    """Return the PCM bin subdirectory for the host OS and CPU architecture, or None."""
    plat = (sys.platform if sys_platform is None else sys_platform).lower()
    arch = (platform.machine() if machine is None else machine).lower()
    if plat in ("win32", "cygwin", "msys"):
        return "windows-x86_64" if arch in ("amd64", "x86_64", "x64") else None
    if plat.startswith("linux"):
        return "linux-x86_64" if arch in ("x86_64", "amd64") else None
    if plat == "darwin":
        if arch in ("arm64", "aarch64"):
            return "macos-arm64"
        if arch in ("x86_64", "amd64"):
            return "macos-x86_64"
    return None


ELF_PT_LOAD = 1
ELF_PT_DYNAMIC = 2
ELF_PT_INTERP = 3
ELF_PF_X = 1
ELF_PHDR_SIZE = 56
ELF_DT_NULL = 0
ELF_DT_SONAME = 14
ELF_DT_FLAGS_1 = 0x6FFFFFFB
ELF_DF_1_PIE = 0x08000000
ELF_MAX_PHNUM = 65536 // ELF_PHDR_SIZE  # Linux fs/binfmt_elf.c limit (1170)
ELF_MAX_DYN_BYTES = 1024 * 1024


def _read_slice(head, offset, size, reader=None):
    """Read [offset:offset+size] from head or seekable reader callback."""
    if offset < 0 or size <= 0:
        return b""
    if offset + size <= len(head):
        return head[offset:offset + size]
    if reader is not None:
        try:
            return reader(offset, size)
        except (OSError, ValueError, OverflowError):
            return b""
    return b""


def _within_bounds(head, end, reader=None, file_size=None):
    """Return True if byte range [0, end) fits within the ELF file."""
    if end < 0:
        return False
    if end == 0:
        return True
    if file_size is not None:
        return end <= file_size
    if end <= len(head):
        return True
    if reader is not None:
        try:
            return len(reader(end - 1, 1)) == 1
        except (OSError, ValueError, OverflowError):
            return False
    return False


def _is_elf64_x86_64_executable(head, reader=None, file_size=None):
    """Return True if an ELF64 x86-64 binary is an executable (ET_EXEC or PIE ET_DYN).

    Enforces Linux fs/binfmt_elf.c program-header limits (e_phentsize == 56,
    1 <= e_phnum <= 1170, rejecting PN_XNUM), validates program and section table
    bounds (including extended section numbering e_shnum == 0), requires an
    executable PT_LOAD segment, validates NUL-terminated non-empty PT_INTERP
    strings, and rejects shared libraries (ET_DYN without PT_INTERP/DF_1_PIE,
    or any binary carrying DT_SONAME) and truncated/unterminated PT_DYNAMIC.
    """
    if len(head) < 64 or head[:4] != b"\x7fELF" or head[4] != 2 or head[5] != 1:
        return False
    e_type, e_mach = struct.unpack_from("<HH", head, 16)
    if e_mach != 62 or e_type not in (2, 3):
        return False

    e_phoff, e_shoff = struct.unpack_from("<QQ", head, 32)
    e_phentsize, e_phnum, e_shentsize, e_shnum = struct.unpack_from("<HHHH", head, 54)

    if e_shoff == 0:
        if e_shnum != 0:
            return False
    else:
        if e_shoff < 64 or e_shentsize < 64:
            return False
        if e_shnum == 0:
            if not _within_bounds(head, e_shoff + e_shentsize, reader=reader, file_size=file_size):
                return False
            shdr0 = _read_slice(head, e_shoff, 64, reader=reader)
            if len(shdr0) < 64:
                return False
            shnum = struct.unpack_from("<Q", shdr0, 32)[0]
        else:
            shnum = e_shnum
        if shnum == 0:
            return False
        if not _within_bounds(head, e_shoff + shnum * e_shentsize, reader=reader, file_size=file_size):
            return False

    if e_phoff < 64 or e_phentsize != ELF_PHDR_SIZE or e_phnum == 0 or e_phnum > ELF_MAX_PHNUM:
        return False
    ph_total = e_phnum * ELF_PHDR_SIZE
    if not _within_bounds(head, e_phoff + ph_total, reader=reader, file_size=file_size):
        return False
    phdrs = _read_slice(head, e_phoff, ph_total, reader=reader)
    if len(phdrs) < ph_total:
        return False

    has_exec_load = False
    has_interp = False
    dyn_segments = []
    for i in range(e_phnum):
        p_type, p_flags, p_offset, _vaddr, _paddr, p_filesz, _memsz, _align = struct.unpack_from(
            "<IIQQQQQQ", phdrs, i * e_phentsize,
        )
        if p_filesz > 0 and not _within_bounds(head, p_offset + p_filesz, reader=reader, file_size=file_size):
            return False
        if p_type == ELF_PT_LOAD and (p_flags & ELF_PF_X) and p_filesz > 0:
            has_exec_load = True
        elif p_type == ELF_PT_INTERP:
            if p_filesz < 2 or p_filesz > 4096:
                return False
            interp = _read_slice(head, p_offset, p_filesz, reader=reader)
            if len(interp) < p_filesz:
                return False
            nul = interp.find(b"\x00")
            if nul <= 0 or interp[-1] != 0:
                return False
            has_interp = True
        elif p_type == ELF_PT_DYNAMIC:
            if p_filesz < 16 or p_filesz > ELF_MAX_DYN_BYTES:
                return False
            dyn_segments.append((p_offset, p_filesz))

    if not has_exec_load:
        return False

    has_soname = False
    has_pie_flag = False
    for d_off, d_sz in dyn_segments:
        dyn = _read_slice(head, d_off, d_sz, reader=reader)
        if len(dyn) < d_sz:
            return False
        found_null = False
        limit = len(dyn) - (len(dyn) % 16)
        for off in range(0, limit, 16):
            d_tag, d_val = struct.unpack_from("<QQ", dyn, off)
            if d_tag == ELF_DT_NULL:
                found_null = True
                break
            if d_tag == ELF_DT_SONAME:
                has_soname = True
            elif d_tag == ELF_DT_FLAGS_1 and (d_val & ELF_DF_1_PIE):
                has_pie_flag = True
        if not found_null:
            return False

    if has_soname:
        return False
    if e_type == 2:
        return True
    return has_interp or has_pie_flag


MACHO_CPUS = {0x0100000C: "macos-arm64", 0x01000007: "macos-x86_64"}
MACHO_64 = b"\xcf\xfa\xed\xfe"
FAT_ARCH = {
    b"\xca\xfe\xba\xbe": struct.Struct(">IIIII"),
    b"\xbe\xba\xfe\xca": struct.Struct("<IIIII"),
    b"\xca\xfe\xba\xbf": struct.Struct(">IIQQII"),
    b"\xbf\xba\xfe\xca": struct.Struct("<IIQQII"),
}
MACHO_MAGICS = (*FAT_ARCH, MACHO_64, b"\xfe\xed\xfa\xcf", b"\xce\xfa\xed\xfe", b"\xfe\xed\xfa\xce")


def _macho_cpu(read, base, size):
    """Check a mach_header_64 and its load commands. All offsets are slice-relative."""
    if size < 32:
        return None
    header = read(base, 32)
    if len(header) != 32 or header[:4] != MACHO_64:
        return None
    cpu, _, filetype, count, cmd_bytes = struct.unpack_from("<5I", header, 4)
    end = 32 + cmd_bytes
    if filetype != 2 or not count or count * 8 > cmd_bytes or end > size:
        return None

    pos = 32
    has_payload = False
    for _ in range(count):
        if pos + 8 > end:
            return None
        command = read(base + pos, 8)
        if len(command) != 8:
            return None
        cmd, length = struct.unpack("<II", command)
        if length < 8 or length % 8 or pos + length > end:
            return None
        if cmd == 0x19:  # LC_SEGMENT_64, followed by nsects section_64 records
            if length < 72:
                return None
            segment = read(base + pos + 40, 28)
            if len(segment) != 28:
                return None
            offset, nbytes, _, _, nsects = struct.unpack("<QQIII", segment)
            if length != 72 + 80 * nsects or offset + nbytes > size:
                return None
            if nbytes and offset + nbytes > end:
                has_payload = True
        elif cmd == 0x80000028:  # LC_MAIN
            if length != 24:
                return None
            entry = read(base + pos + 8, 8)
            if len(entry) != 8 or not end <= struct.unpack("<Q", entry)[0] < size:
                return None
            has_payload = True
        pos += length
    return cpu if pos == end and has_payload else None


def macho_platforms(head, reader=None, file_size=None):
    """Return supported targets only if the entire thin or universal executable is valid."""
    def read(offset, size):
        return _read_slice(head, offset, size, reader)

    size = len(head) if file_size is None else file_size
    if reader is None and size > len(head):
        return set()
    arch = FAT_ARCH.get(bytes(head[:4]))
    if arch is None:
        cpu = _macho_cpu(read, 0, size)
        return {MACHO_CPUS[cpu]} if cpu in MACHO_CPUS else set()

    if len(head) < 8:
        return set()
    count = struct.unpack_from(arch.format[0] + "I", head, 4)[0]
    table_end = 8 + count * arch.size
    if not count or table_end > size:
        return set()
    slices = []
    seen_cpus = set()
    for i in range(count):
        record = read(8 + i * arch.size, arch.size)
        if len(record) != arch.size:
            return set()
        cpu, _, offset, length, align, *reserved = arch.unpack(record)
        if cpu in seen_cpus:
            return set()
        seen_cpus.add(cpu)
        if any(reserved) or offset + length > size or align > 63 or offset % (1 << align):
            return set()
        slices.append((offset, length, cpu))

    # Reject overlap with the table or another slice. Scan in file order for ZIP streams.
    previous_end = table_end
    targets = set()
    for offset, length, cpu in sorted(slices):
        if offset < previous_end or _macho_cpu(read, offset, length) != cpu:
            return set()
        if cpu in MACHO_CPUS:
            targets.add(MACHO_CPUS[cpu])
        previous_end = offset + length
    return targets


def binary_header_platforms(head, reader=None, file_size=None):
    """Return matching platforms, an empty set for invalid binaries, or None for wrappers."""
    if len(head) >= 2 and head[:2] == b"MZ":
        if len(head) >= 64:
            pe_off = struct.unpack_from("<I", head, 0x3C)[0]
            pe = _read_slice(head, pe_off, 26, reader)
            if len(pe) == 26 and pe[:4] == b"PE\0\0":
                mach = struct.unpack_from("<H", pe, 4)[0]
                chars = struct.unpack_from("<H", pe, 22)[0]
                opt_magic = struct.unpack_from("<H", pe, 24)[0]
                if mach == 0x8664 and (chars & 0x0002) and not (chars & 0x2000) and opt_magic == 0x020B:
                    return {"windows-x86_64"}
        return set()
    if len(head) >= 4 and head[:4] == b"\x7fELF":
        if _is_elf64_x86_64_executable(head, reader=reader, file_size=file_size):
            return {"linux-x86_64"}
        return set()
    # A truncated magic must not fall through as a non-native wrapper.
    if any(magic.startswith(head[:4]) for magic in MACHO_MAGICS):
        return macho_platforms(head, reader, file_size)
    return None


def binary_matches_host(path, sys_platform=None, machine=None):
    """Return True if path is compatible with the host OS and CPU architecture.

    Native binaries (PE, ELF, Mach-O) must match host_platform_dir(); wrong-OS,
    wrong-arch, non-executable objects/libraries, and native binaries on unsupported
    hosts are rejected. Non-native wrappers (such as shell scripts) are allowed.
    """
    try:
        with open(path, "rb") as f:
            file_size = os.fstat(f.fileno()).st_size
            head = f.read(4096)
            if not head:
                return False

            def _reader(off, sz):
                f.seek(off)
                return f.read(sz)

            detected = binary_header_platforms(head, reader=_reader, file_size=file_size)
    except OSError:
        return False
    if detected is None:
        return True
    want = host_platform_dir(sys_platform=sys_platform, machine=machine)
    return want in detected


def find_checker(env=None, here=HERE, which=shutil.which, sys_platform=None, machine=None):
    """Find the hyperdrc binary: $HYPERDRC, then PCM bin/<platform-arch>/, then bin/,
    then a build/ folder in a source checkout, then PATH. Rejects native binaries for
    another OS or architecture. Returns None if no compatible binary is found."""
    env = os.environ if env is None else env
    plat = (sys.platform if sys_platform is None else sys_platform).lower()
    is_win = plat in ("win32", "cygwin", "msys")
    exe = "hyperdrc.exe" if is_win else "hyperdrc"
    plat_dir = host_platform_dir(sys_platform=sys_platform, machine=machine)
    cands = [env.get("HYPERDRC", "")]
    if plat_dir:
        cands.append(os.path.join(here, "bin", plat_dir, exe))
    cands.extend([
        os.path.join(here, "bin", exe),
        os.path.join(here, "..", "..", "build", exe),
        os.path.join(here, "..", "..", "build", "Release", exe),
    ])
    for c in cands:
        if c and os.path.isfile(c) and (is_win or os.access(c, os.X_OK)):
            if binary_matches_host(c, sys_platform=sys_platform, machine=machine):
                return os.path.abspath(c)
    found = which("hyperdrc")
    if found and os.path.isfile(found):
        if not binary_matches_host(found, sys_platform=sys_platform, machine=machine):
            return None
    return found
