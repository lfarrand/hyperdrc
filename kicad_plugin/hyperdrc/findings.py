# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Shared helpers for the KiCad SWIG and IPC plugins.

This module has no dependency on pcbnew, kipy or wx at import time so both plugins and all
unit tests can use it in any Python environment.
"""
import os
import platform
import shutil
import struct
import sys

HERE = os.path.dirname(os.path.realpath(__file__))  # realpath: works when the plugin folder is a symlink
EXE = "hyperdrc.exe" if os.name == "nt" else "hyperdrc"
MAX_LISTED = 40
FROM_TO_ORDER = "fromTo() selected different items"
UNSUPPORTED_FILL = "zone fill with a vertex other than xy not checked"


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
    for i in range(count):
        record = read(8 + i * arch.size, arch.size)
        if len(record) != arch.size:
            return set()
        cpu, _, offset, length, align, *reserved = arch.unpack(record)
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


def _binary_header_platforms(head, reader=None, file_size=None):
    """Return matching platforms, an empty set for invalid binaries, or None for wrappers."""
    if len(head) >= 2 and head[:2] == b"MZ":
        if len(head) >= 64:
            pe_off = struct.unpack_from("<I", head, 0x3C)[0]
            if pe_off + 26 <= len(head) and head[pe_off:pe_off + 4] == b"PE\0\0":
                mach = struct.unpack_from("<H", head, pe_off + 4)[0]
                chars = struct.unpack_from("<H", head, pe_off + 22)[0]
                opt_magic = struct.unpack_from("<H", head, pe_off + 24)[0]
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

            detected = _binary_header_platforms(head, reader=_reader, file_size=file_size)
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


def canonical_board_key(board_file):
    """Canonical key for one open board (empty string for an unsaved board)."""
    return os.path.realpath(board_file) if board_file else ""


def sync_rule_files(copy, rules, project):
    """Stage the selected rules and project under the temporary board's name."""
    for extension, source in ((".kicad_dru", rules), (".kicad_pro", project)):
        dst = os.path.splitext(copy)[0] + extension
        if source:
            try:
                os.lstat(source)
            except FileNotFoundError:
                pass
            else:
                shutil.copyfile(source, dst)
                continue
        if os.path.exists(dst):
            os.remove(dst)


def is_excluded_violation(violation):
    """Return True when a finding is excluded by project exclusions or (severity exclusion)."""
    if not isinstance(violation, dict):
        return False
    return violation.get("excluded") is True or str(violation.get("severity", "")).lower() == "exclusion"


def active_violations(report):
    """Return only active (non-excluded) findings from a report."""
    items = report.get("violations")
    if not isinstance(items, list):
        return []
    return [v for v in items if not is_excluded_violation(v)]


def excluded_violation_count(report):
    """Return the count of excluded findings in a report."""
    items = report.get("violations")
    listed = sum(1 for v in items if is_excluded_violation(v)) if isinstance(items, list) else 0
    ex = report.get("exclusions")
    if isinstance(ex, dict) and type(ex.get("excluded")) is int and ex["excluded"] >= 0:
        return max(listed, ex["excluded"])
    return listed


def finding_label(violation):
    """One-line label for a violation in the plugin's findings list."""
    severity = violation.get("severity", "")
    desc = violation.get("description") or violation.get("type") or "?"
    if severity:
        return "[%s] %s" % (severity, desc)
    return desc


def board_line_source(source):
    """Use the actual input, including file fallback on an older checker."""
    return "the live board text" if source == "-" else "the temporary copy"


def counts_include_excluded(report):
    """Return True when --severity-exclusions or --severity-all counts excluded findings."""
    included = report.get("included_severities")
    return isinstance(included, list) and "exclusion" in included


def counted_violations(report):
    """Return listed findings that count toward exit status and report counts."""
    items = report.get("violations")
    if not isinstance(items, list):
        return []
    if counts_include_excluded(report):
        return [v for v in items if isinstance(v, dict)]
    return [v for v in items if isinstance(v, dict) and not is_excluded_violation(v)]


def removed_violation_count(report):
    """Return the count of findings omitted by --max-per-type."""
    removed = report.get("removed")
    if not isinstance(removed, dict):
        return 0
    return sum(n for n in removed.values() if type(n) is int and n > 0)


def violation_count(report):
    """Return the effective violation count matching HyperDRC's exit status."""
    baseline = report.get("baseline")
    if isinstance(baseline, dict) and type(baseline.get("new")) is int and baseline["new"] >= 0:
        return baseline["new"]
    raw_counts = report.get("counts")
    if isinstance(raw_counts, dict):
        return sum(n for n in raw_counts.values() if type(n) is int and n > 0)
    return len(counted_violations(report)) + removed_violation_count(report)


def summary(report, limit=MAX_LISTED, include_violations=True):
    """Human summary of a hyperdrc report."""
    v = counted_violations(report)
    excluded = excluded_violation_count(report)
    removed = removed_violation_count(report)
    baseline = report.get("baseline")
    has_baseline = isinstance(baseline, dict) and type(baseline.get("new")) is int and baseline["new"] >= 0
    total = violation_count(report)
    raw_counts = report.get("counts", {})
    counts = (
        {k: n for k, n in raw_counts.items() if type(n) is int and n > 0}
        if isinstance(raw_counts, dict) and total > 0
        else {}
    )
    if has_baseline:
        head = "%d new violation%s" % (total, "" if total == 1 else "s")
        known = baseline.get("known")
        if counts and not known:
            head += " (" + ", ".join("%s: %d" % kv for kv in sorted(counts.items())) + ")"
        if type(known) is int and known > 0:
            head += ", %d known" % known
    else:
        head = "%d violation%s" % (total, "" if total == 1 else "s")
        if counts:
            head += " (" + ", ".join("%s: %d" % kv for kv in sorted(counts.items())) + ")"
    if excluded:
        head += ", %d excluded" % excluded
    lines = []
    if report.get("complete") is False:
        lines.append("The check is incomplete.")
    lines.append(head + " in %.3f s." % report.get("seconds", 0.0))
    if removed > 0:
        max_per_type = report.get("max_per_type")
        if type(max_per_type) is int and max_per_type >= 0:
            lines.append("%d finding%s omitted by --max-per-type %d." % (
                removed, "" if removed == 1 else "s", max_per_type))
        else:
            lines.append("%d finding%s omitted by --max-per-type." % (
                removed, "" if removed == 1 else "s"))
    notes = [n for n in report.get("notes", []) if "custom rules" in n or "no project" in n
             or "DRC exclusion" in n
             or n.startswith(("diff_pair_gap not fully checked", "diff_pair_uncoupled not fully checked",
                              "net-tie pad groups not fully checked", "creepage not fully checked",
                              "net class assignments not fully checked",
                              FROM_TO_ORDER, UNSUPPORTED_FILL))]
    if (any(item.get("line") for finding in v for item in finding.get("items", []))
            or any(n.startswith(UNSUPPORTED_FILL) for n in notes)):
        lines.append("Board line numbers refer to %s checked by HyperDRC." % board_line_source(report.get("source")))
    if include_violations:
        for item in v[:limit]:
            lines.append("  " + item.get("description", item.get("type", "?")))
        if len(v) > limit:
            lines.append("  ... and %d more (see the JSON report)" % (len(v) - limit))
    stats = report.get("stats", {})
    unchecked = []
    if stats.get("footprints_not_checked"):  # reports from HyperDRC 0.1
        unchecked.append("%d footprints (pads)" % stats["footprints_not_checked"])
    if stats.get("pads_not_checked"):  # reports from before pads were checked
        unchecked.append("%d pads" % stats["pads_not_checked"])
    if stats.get("zones_not_checked"):
        unchecked.append("%d zones (not filled)" % stats["zones_not_checked"])
    if stats.get("track_joints_unchecked"):
        unchecked.append("%d track joint(s)" % stats["track_joints_unchecked"])
    if stats.get("track_lengths_unchecked"):
        unchecked.append("%d track length(s)" % stats["track_lengths_unchecked"])
    if stats.get("net_lengths_unchecked"):
        unchecked.append("%d net length(s)" % stats["net_lengths_unchecked"])
    if stats.get("zone_pairs_unchecked"):
        unchecked.append("%d zone pair(s)" % stats["zone_pairs_unchecked"])
    if stats.get("connection_width_unchecked"):
        unchecked.append("connection width")
    if stats.get("sliver_layers_unchecked"):
        unchecked.append("copper slivers on %d layer(s)" % stats["sliver_layers_unchecked"])
    if stats.get("annular_widths_unchecked"):
        unchecked.append("annular width on %d pad layer(s)" % stats["annular_widths_unchecked"])
    if stats.get("items_not_checked"):
        unchecked.append("%d items of a kind HyperDRC does not check" % stats["items_not_checked"])
    if stats.get("text_thickness_unchecked"):
        unchecked.append("stroke thickness on %d text item(s)" % stats["text_thickness_unchecked"])
    if unchecked:
        lines.append("")
        lines.append("Not checked yet: %s. Run KiCad's DRC for those." % ", ".join(unchecked))
    if notes:
        lines.append("")
        lines.extend(notes)
    return "\n".join(lines)


def make_findings_dialog(wx_mod, parent, report, on_select,
                         on_inject_markers=None, markers_injected=False, status_text="",
                         background_factory=None):
    """Create a wx.Dialog listing every finding and invoking on_select(violation) on click.

    When `on_inject_markers` is provided (IPC plugin), an opt-in checkbox lets the user inject
    one HyperDRC marker per finding into the editor and shows status feedback without losing
    the findings list. When `background_factory` is provided, an opt-in checkbox starts and
    stops debounced background checking cleanly.
    """

    class FindingsDialog(wx_mod.Dialog):
        def __init__(self):
            super().__init__(
                parent,
                title="HyperDRC",
                style=getattr(wx_mod, "DEFAULT_DIALOG_STYLE", 0) | getattr(wx_mod, "RESIZE_BORDER", 0),
            )
            self.report = report
            self.violations = active_violations(report)
            self._markers_injected = bool(markers_injected)
            self._background_factory = background_factory
            self._bg_checker = None
            self._destroyed = False
            self.marker_checkbox = None
            self.bg_toggle = None
            self.status_label = None
            sizer = wx_mod.BoxSizer(wx_mod.VERTICAL)
            self.header = wx_mod.StaticText(self, label=summary(report, include_violations=False))
            sizer.Add(self.header, 0, wx_mod.ALL | wx_mod.EXPAND, 8)
            choices = [finding_label(v) for v in self.violations]
            self.listbox = wx_mod.ListBox(self, choices=choices)
            sizer.Add(self.listbox, 1, wx_mod.LEFT | wx_mod.RIGHT | wx_mod.EXPAND, 8)
            self.listbox.Bind(wx_mod.EVT_LISTBOX, self._on_select)
            self.listbox.Bind(wx_mod.EVT_LISTBOX_DCLICK, self._on_select)
            has_checkbox = hasattr(wx_mod, "CheckBox") and hasattr(wx_mod, "EVT_CHECKBOX")
            if on_inject_markers is not None and has_checkbox:
                self.marker_checkbox = wx_mod.CheckBox(self, label="Add HyperDRC markers (modifies the open board)")
                self.marker_checkbox.SetValue(self._markers_injected)
                self.marker_checkbox.Bind(wx_mod.EVT_CHECKBOX, self._on_toggle_markers)
                sizer.Add(self.marker_checkbox, 0, wx_mod.ALL, 8)
            if background_factory is not None and has_checkbox:
                self.bg_toggle = wx_mod.CheckBox(self, label="Check in background")
                self.bg_toggle.Bind(wx_mod.EVT_CHECKBOX, self._on_toggle_background)
                sizer.Add(self.bg_toggle, 0, wx_mod.LEFT | wx_mod.RIGHT, 8)
            if status_text or self.marker_checkbox is not None:
                self.status_label = wx_mod.StaticText(self, label=status_text)
                sizer.Add(self.status_label, 0, wx_mod.LEFT | wx_mod.RIGHT | wx_mod.EXPAND, 8)
            close_btn = wx_mod.Button(self, wx_mod.ID_OK, "Close")
            sizer.Add(close_btn, 0, wx_mod.ALL | wx_mod.ALIGN_RIGHT, 8)
            self.SetSizer(sizer)
            self.SetSize((720, 440))
            self._layout_header()

        def _layout_header(self):
            # Several checks can be incomplete at once. Allow the extra
            # lines to move the findings list down after a background check.
            self.header.Wrap(max(1, self.GetClientSize()[0] - 16))
            self.Layout()

        def _on_select(self, _event):
            idx = self.listbox.GetSelection()
            if 0 <= idx < len(self.violations):
                try:
                    on_select(self.violations[idx])
                except RuntimeError as exc:
                    self.header.SetLabel(str(exc))

        def _on_toggle_markers(self, _event):
            if self.report is None:
                self.marker_checkbox.SetValue(False)
                return
            if not self.marker_checkbox.GetValue() or self._markers_injected:
                return
            status, self._markers_injected = on_inject_markers()
            self.marker_checkbox.SetValue(self._markers_injected)
            if self.status_label is not None and hasattr(self.status_label, "SetLabel"):
                self.status_label.SetLabel(status)

        def _on_toggle_background(self, _event):
            if self.bg_toggle is not None and self.bg_toggle.GetValue():
                self._start_background()
            else:
                self._stop_background()

        def _start_background(self):
            if self._bg_checker is not None or self._background_factory is None:
                return
            dispatch_ui = getattr(wx_mod, "CallAfter", None)
            try:
                checker = self._background_factory(self.update_report, self.on_background_error, dispatch_ui)
            except (OSError, RuntimeError) as exc:
                self.bg_toggle.SetValue(False)
                self.on_background_error(exc)
                return
            self._bg_checker = checker
            checker.start()

        def _stop_background(self):
            checker = self._bg_checker
            self._bg_checker = None
            if checker is not None:
                checker.stop()

        def update_report(self, new_report):
            """Refresh the header and findings list with a new background report."""
            if self._destroyed:
                return
            self.report = new_report
            self.violations = active_violations(new_report)
            if hasattr(self.header, "SetLabel"):
                self.header.SetLabel(summary(new_report, include_violations=False))
                self._layout_header()
            set_items = getattr(self.listbox, "Set", None)
            if callable(set_items):
                set_items([finding_label(v) for v in self.violations])
            self._markers_injected = False
            if self.status_label is not None:
                self.status_label.SetLabel("")
            if self.marker_checkbox is not None and hasattr(self.marker_checkbox, "SetValue"):
                self.marker_checkbox.SetValue(False)

        def on_background_error(self, exc):
            """Display a background check error in the dialog header."""
            if self._destroyed:
                return
            self.update_report({})
            self.report = None
            self.header.SetLabel("HyperDRC background check failed: %s" % exc)
            self._layout_header()

        def Destroy(self):
            if self._destroyed:
                return
            self._destroyed = True
            self._stop_background()
            return super().Destroy()

    return FindingsDialog()


def show_findings_wx(wx_mod, report, on_select,
                     on_inject_markers=None, markers_injected=False, status_text="",
                     background_factory=None, modeless=False):
    """Keep the in-process editor usable. The IPC subprocess needs its own modal loop."""
    violations = active_violations(report)
    if not hasattr(wx_mod, "Dialog") or (not violations and background_factory is None):
        text = summary(report)
        if status_text:
            text += "\n\n" + status_text
        wx_mod.MessageBox(text, "HyperDRC", wx_mod.OK | wx_mod.ICON_INFORMATION)
        return None
    dlg = make_findings_dialog(
        wx_mod,
        None,
        report,
        on_select,
        on_inject_markers=on_inject_markers,
        markers_injected=markers_injected,
        status_text=status_text,
        background_factory=background_factory,
    )
    if modeless:
        def close(_event):
            dlg.Destroy()

        dlg.Bind(wx_mod.EVT_CLOSE, close)
        dlg.Bind(wx_mod.EVT_BUTTON, close, id=wx_mod.ID_OK)
        dlg.Bind(wx_mod.EVT_BUTTON, close, id=wx_mod.ID_CANCEL)
        dlg.Show()
        return dlg
    try:
        dlg.ShowModal()
    finally:
        dlg.Destroy()
    return dlg
