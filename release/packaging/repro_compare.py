#!/usr/bin/env python3
"""Compare two unsigned build output directories by canonical manifest.

Each directory becomes a manifest of its entries, sorted by relative POSIX path:
regular files (size and SHA-256) and directories, with no timestamps, absolute
paths or user names. Exit status: 0 when the manifests are identical, 1 when they
differ (directory-only differences can still exit 1 with a report), 2 when an
input or the output is refused. File-set mismatches exit 2 before a report.
"missing" lists entries present only in --first; "extra"
lists entries present only in --second; directory names end in "/". Changed PE
files are diagnosed by region (COFF TimeDateStamp, optional header CheckSum, debug
directory and CodeView data, Authenticode certificate table, other bytes), but no
difference is ever treated as acceptable. ADR-005's 2026-12-05 amendment excludes
PDBs from distribution and comparison and keeps all other shipped files subject to
byte-for-byte comparison. An explicit --inventory must name the complete expected
file set for both trees.

Inputs are refused for symbolic links or reparse points anywhere in the path,
links inside the tree, non-default NTFS alternate data streams (or a failed
stream enumeration), case collisions and changes while the tree is read. Each
file is opened once and verified with fstat before and after hashing, and the
tree is scanned again before the report is written. The output must not already
exist and is created exclusively.

This is a reproducibility check aid. It is not a signed attestation, an SBOM or
Q12 acceptance. It performs no network access and runs no build tool.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import operator
import os
import stat
import struct
import sys
from collections import Counter
from pathlib import Path, PurePosixPath


SCHEMA = 1
SCOPE = "local comparison of two unsigned build outputs; not a signed attestation, SBOM or Q12 acceptance"
MAX_FILES = 10000  # files and directories together
MAX_FILE_BYTES = 1 << 30
CHUNK_BYTES = 1 << 20
WINDOWS_REPARSE_POINT = 0x400
WINDOWS_DEFAULT_STREAM = "::$DATA"
ERROR_HANDLE_EOF = 38
WIN32_FIND_STREAM_DATA_BYTES = 600
STREAM_NAME_OFFSET = 8
DEBUG_ENTRY_BYTES = 28
MAX_DEBUG_ENTRIES = 64
MAX_REGIONS = 512
REPOSITORY_INVENTORY = Path(__file__).with_name("windows-msvc-release-ship-inventory.txt")
CANONICAL_INVENTORY = REPOSITORY_INVENTORY
CODEVIEW_TYPE = 2
CODEVIEW_HEADER_BYTES = 24
DIRECTORY_SECURITY = 4
DIRECTORY_DEBUG = 6


class CompareError(ValueError):
    pass


class PeError(ValueError):
    pass


def is_link(st: os.stat_result) -> bool:
    return stat.S_ISLNK(st.st_mode) or bool(getattr(st, "st_file_attributes", 0) & WINDOWS_REPARSE_POINT)


def identity(st: os.stat_result) -> tuple:
    return (st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns)


def walk_error(exc: OSError) -> None:
    raise CompareError(f"cannot list a directory ({exc.strerror})")


def refuse_linked_ancestors(directory: str) -> None:
    """Refuse when any component of the given path, not only the last, is a link or reparse point."""
    absolute = Path(os.path.abspath(directory))
    current = Path(absolute.anchor)
    for part in absolute.parts[1:]:
        current = current / part
        if is_link(os.lstat(current)):
            raise CompareError(f"symlink or reparse point in input path: {directory}")


def stream_names(path: Path) -> list[str]:
    """Return the NTFS stream names of a path; raise OSError when enumeration fails (fail closed)."""
    if os.name != "nt":
        return [WINDOWS_DEFAULT_STREAM]
    import ctypes  # only the Windows path needs ctypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    find_first = kernel32.FindFirstStreamW
    find_first.argtypes = [ctypes.c_wchar_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_uint32]
    find_first.restype = ctypes.c_void_p
    find_next = kernel32.FindNextStreamW
    find_next.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    find_next.restype = ctypes.c_int
    find_close = kernel32.FindClose
    find_close.argtypes = [ctypes.c_void_p]
    find_close.restype = ctypes.c_int
    invalid = ctypes.c_void_p(-1).value
    buffer = ctypes.create_string_buffer(WIN32_FIND_STREAM_DATA_BYTES)
    address = ctypes.addressof(buffer)
    handle = find_first(str(path), 0, address, 0)
    if handle is None or handle == invalid:
        error = ctypes.get_last_error()
        if error == ERROR_HANDLE_EOF:
            return []  # directories with no named streams report no entries at all
        raise OSError(error, "FindFirstStreamW failed")
    names: list[str] = []
    try:
        while True:
            names.append(ctypes.wstring_at(address + STREAM_NAME_OFFSET))
            if not find_next(handle, address):
                error = ctypes.get_last_error()
                if error == ERROR_HANDLE_EOF:
                    return names
                raise OSError(error, "FindNextStreamW failed")
    finally:
        find_close(handle)


def refuse_named_streams(path: Path, label: str) -> None:
    try:
        names = stream_names(path)
    except OSError as exc:
        raise CompareError(f"cannot enumerate alternate data streams: {label} ({exc.strerror})") from exc
    if any(name != WINDOWS_DEFAULT_STREAM for name in names):
        raise CompareError(f"alternate data stream refused: {label}")


def scan(root: Path) -> dict[str, tuple]:
    """Return {relative path: (kind, identity)} for every entry under root; refuse anything out of contract."""
    records: dict[str, tuple] = {}
    seen: dict[str, str] = {}
    refuse_named_streams(root, "input root")
    for dirpath, dirnames, filenames in os.walk(root, onerror=walk_error):
        listed = [(name, "dir") for name in dirnames] + [(name, "file") for name in filenames]
        for name, kind in listed:
            full = Path(dirpath, name)
            rel = full.relative_to(root).as_posix()
            st = os.lstat(full)
            if is_link(st):
                raise CompareError(f"symlink or reparse point refused: {rel}")
            if kind == "dir" and not stat.S_ISDIR(st.st_mode):
                raise CompareError(f"unsupported entry type: {rel}")
            if kind == "file" and not stat.S_ISREG(st.st_mode):
                raise CompareError(f"not a regular file: {rel}")
            key = rel.casefold()
            if key in seen:
                raise CompareError(f"paths differ only by case: {seen[key]} and {rel}")
            seen[key] = rel
            if len(records) >= MAX_FILES:
                raise CompareError(f"more than {MAX_FILES} files or directories in input")
            if kind == "file" and st.st_size > MAX_FILE_BYTES:
                raise CompareError(f"file above 1 GiB refused: {rel}")
            refuse_named_streams(full, rel)
            records[rel] = (kind, identity(st))
    return records


def hash_file(full: Path, rel: str, expected: tuple) -> tuple[str, int]:
    """Hash one file through a single handle; refuse if its identity moves before, during or after hashing."""
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    changed = CompareError(f"input changed during comparison: {rel}")
    try:
        fd = os.open(full, flags)
    except OSError as exc:
        raise CompareError(f"cannot read file: {rel} ({exc.strerror})") from exc
    try:
        with os.fdopen(fd, "rb") as handle:
            before = os.fstat(handle.fileno())
            if not stat.S_ISREG(before.st_mode) or identity(before) != expected:
                raise changed
            digest = hashlib.sha256()
            total = 0
            for chunk in iter(lambda: handle.read(CHUNK_BYTES), b""):
                total += len(chunk)
                digest.update(chunk)
            after = os.fstat(handle.fileno())
    except OSError as exc:
        raise CompareError(f"cannot read file: {rel} ({exc.strerror})") from exc
    if identity(after) != expected or total != expected[2]:
        raise changed
    return digest.hexdigest(), total


def read_tree(directory: str) -> tuple[Path, dict[str, tuple], list[dict]]:
    root = Path(directory).resolve()
    snapshot = scan(root)
    for rel, (kind, _) in sorted(snapshot.items()):
        if kind == "file" and rel.casefold().endswith(".pdb"):
            # Symbols are not distributed or compared (ADR-005); finding one here means the tree is wrong.
            raise CompareError(f"symbol file in distribution tree: {rel}")
    entries: list[dict] = []
    for rel, (kind, ident) in sorted(snapshot.items()):
        if kind == "dir":
            entries.append({"kind": "dir", "path": rel})
        else:
            sha, size = hash_file(root / rel, rel, ident)
            entries.append({"kind": "file", "path": rel, "size": size, "sha256": sha})
    if not any(entry["kind"] == "file" for entry in entries):
        raise CompareError(f"directory has no files: {directory}")
    return root, snapshot, entries


def read_inventory(path: str) -> tuple[set[str], str]:
    """Read a non-empty UTF-8 inventory of canonical relative POSIX file paths."""
    try:
        raw = Path(path).read_bytes()
        canonical = CANONICAL_INVENTORY.read_bytes()
        text = raw.decode("utf-8")
    except (OSError, UnicodeError) as exc:
        raise CompareError(f"cannot read inventory: {path}") from exc
    if raw != canonical:
        raise CompareError("inventory does not match the committed Windows MSVC release ship inventory")
    paths: set[str] = set()
    casefolded: set[str] = set()
    for line_number, line in enumerate(text.splitlines(), start=1):
        if not line or line.strip() != line:
            raise CompareError(f"invalid inventory entry on line {line_number}")
        item = PurePosixPath(line)
        if ("\\" in line or item.is_absolute() or item.as_posix() != line
                or any(part in ("", ".", "..") for part in item.parts)):
            raise CompareError(f"invalid inventory path on line {line_number}")
        folded = line.casefold()
        if line in paths or folded in casefolded:
            raise CompareError(f"duplicate inventory path on line {line_number}")
        paths.add(line)
        casefolded.add(folded)
    if not paths:
        raise CompareError("expected ship inventory is empty")
    if CANONICAL_INVENTORY == REPOSITORY_INVENTORY and (
            len(paths) != 15 or sum(path.lower().endswith(".exe") for path in paths) != 3
            or sum(path.lower().endswith(".lib") for path in paths) != 12):
        raise CompareError("committed expected ship inventory must contain 3 EXEs and 12 static libraries")
    return paths, hashlib.sha256(raw).hexdigest()


def check_inventory(snapshot: dict[str, tuple], expected: set[str], label: str) -> None:
    actual = {path for path, (kind, _) in snapshot.items() if kind == "file"}
    missing, extra = sorted(expected - actual), sorted(actual - expected)
    if missing or extra:
        raise CompareError(f"{label} file set differs from expected ship inventory; missing={missing}; extra={extra}")


def manifest_digest(entries: list[dict]) -> str:
    canonical = json.dumps(entries, sort_keys=True, separators=(",", ":"))
    return hashlib.sha256(canonical.encode("ascii")).hexdigest()


def check_layout(first: str, second: str, output: str | None) -> None:
    for directory in (first, second):
        if not Path(directory).is_dir():
            raise CompareError(f"directory missing: {directory}")
        refuse_linked_ancestors(directory)
    a, b = Path(first).resolve(), Path(second).resolve()
    if a == b or os.path.samefile(a, b) or a in b.parents or b in a.parents:
        raise CompareError("--first and --second must be different, non-nested directories")
    if output is not None:
        if os.path.lexists(output):
            raise CompareError("--output already exists; refusing to overwrite or write through a link")
        target = Path(output).resolve()
        for directory in (a, b):
            if target == directory or directory in target.parents:
                raise CompareError("--output must lie outside both input directories")


class PeReader:
    def __init__(self, handle, size: int) -> None:
        self.handle = handle
        self.size = size

    def check(self, offset: int, length: int) -> None:
        if offset < 0 or length < 0 or offset + length > self.size:
            raise PeError(f"structure outside file at offset {offset}")

    def read(self, offset: int, length: int) -> bytes:
        self.check(offset, length)
        self.handle.seek(offset)
        data = self.handle.read(length)
        if len(data) != length:
            raise PeError("short read")
        return data

    def u16(self, offset: int) -> int:
        return struct.unpack("<H", self.read(offset, 2))[0]

    def u32(self, offset: int) -> int:
        return struct.unpack("<I", self.read(offset, 4))[0]


def pe_regions(path: Path) -> list[tuple[int, int, str]]:
    """Return named file byte ranges of a PE image, most specific first; raise PeError when malformed."""
    with path.open("rb") as handle:
        pe = PeReader(handle, os.fstat(handle.fileno()).st_size)
        if pe.read(0, 2) != b"MZ":
            raise PeError("no MZ header")
        e_lfanew = pe.u32(0x3C)
        if pe.read(e_lfanew, 4) != b"PE\0\0":
            raise PeError("missing PE signature")
        coff = e_lfanew + 4
        section_count = pe.u16(coff + 2)
        timestamp = coff + 4
        optional_size = pe.u16(coff + 16)
        optional = coff + 20
        magic = pe.u16(optional)
        if magic == 0x10B:
            count_at, directories_at = optional + 92, optional + 96
        elif magic == 0x20B:
            count_at, directories_at = optional + 108, optional + 112
        else:
            raise PeError("unknown optional header magic")
        directory_count = min(pe.u32(count_at), 16)
        directories = pe.read(directories_at, 8 * directory_count)
        table = pe.read(optional + optional_size, 40 * section_count)
        sections = []
        for index in range(section_count):
            _, virtual_address, raw_size, raw_pointer = struct.unpack_from("<IIII", table, 40 * index + 8)
            sections.append((virtual_address, raw_size, raw_pointer))

        def directory(index: int) -> tuple[int, int]:
            if index >= directory_count:
                return 0, 0
            return struct.unpack_from("<II", directories, 8 * index)

        def file_offset(rva: int, length: int) -> int:
            for virtual_address, raw_size, raw_pointer in sections:
                if virtual_address <= rva and rva + length <= virtual_address + raw_size:
                    return raw_pointer + rva - virtual_address
            raise PeError(f"RVA {rva:#x} is not backed by file data")

        pe.check(timestamp, 4)
        pe.check(optional + 64, 4)
        ranges = [(timestamp, timestamp + 4, "coff_time_date_stamp"),
                  (optional + 64, optional + 68, "optional_header_checksum")]

        debug_rva, debug_size = directory(DIRECTORY_DEBUG)
        if debug_size:
            if debug_size % DEBUG_ENTRY_BYTES or debug_size > DEBUG_ENTRY_BYTES * MAX_DEBUG_ENTRIES:
                raise PeError("debug directory size malformed")
            debug_at = file_offset(debug_rva, debug_size)
            entries = pe.read(debug_at, debug_size)
            for index in range(debug_size // DEBUG_ENTRY_BYTES):
                entry = debug_at + DEBUG_ENTRY_BYTES * index
                _, _, _, _, kind, data_size, _, data_pointer = struct.unpack_from(
                    "<IIHHIIII", entries, DEBUG_ENTRY_BYTES * index)
                ranges.append((entry + 4, entry + 8, "debug_directory_timestamp"))
                ranges.append((entry, entry + DEBUG_ENTRY_BYTES, "debug_directory_entry"))
                if data_size and data_pointer:
                    pe.check(data_pointer, data_size)
                    if (kind == CODEVIEW_TYPE and data_size >= CODEVIEW_HEADER_BYTES
                            and pe.read(data_pointer, 4) == b"RSDS"):
                        ranges.append((data_pointer, data_pointer + CODEVIEW_HEADER_BYTES, "codeview_guid_age"))
                        ranges.append((data_pointer + CODEVIEW_HEADER_BYTES, data_pointer + data_size,
                                       "codeview_pdb_path"))
                    else:
                        ranges.append((data_pointer, data_pointer + data_size, "debug_data"))

        # The Authenticode table is located by a file offset, not an RVA.
        certificate_at, certificate_size = directory(DIRECTORY_SECURITY)
        if certificate_size:
            pe.check(certificate_at, certificate_size)
            ranges.append((certificate_at, certificate_at + certificate_size, "authenticode_certificate_table"))
        if len(ranges) > MAX_REGIONS:
            raise PeError("too many named regions")
        return ranges


def name_at(offset: int, ranges: list[tuple[int, int, str]]) -> str:
    for start, end, name in ranges:
        if start <= offset < end:
            return name
    return "other"


def partition(ranges: list[tuple[int, int, str]], start: int, end: int) -> list[tuple[int, int, str]]:
    """Split [start, end) into disjoint segments, each named by the first range covering it."""
    cuts = sorted({start, end} | {point for s, e, _ in ranges for point in (s, e) if start < point < end})
    return [(low, high, name_at(low, ranges)) for low, high in zip(cuts, cuts[1:])]


def diagnose_pe(first: Path, second: Path, first_size: int, second_size: int) -> dict:
    regions: dict[str, list[tuple[int, int, str]]] = {}
    reasons: dict[str, str] = {}
    for side, path in (("first", first), ("second", second)):
        try:
            regions[side] = pe_regions(path)
        except (PeError, OSError) as exc:
            reasons[side] = str(exc)
    if reasons:
        return {"status": "unparseable", "reasons": dict(sorted(reasons.items()))}
    common = min(first_size, second_size)
    segments = partition(regions["first"] + regions["second"], 0, max(first_size, second_size))
    counts: Counter = Counter()
    try:
        with first.open("rb") as left_file, second.open("rb") as right_file:
            for low, high, name in segments:
                # Bytes beyond the shorter file differ by definition.
                counts[name] += max(0, high - max(low, common))
                position, stop = low, min(high, common)
                while position < stop:
                    length = min(CHUNK_BYTES, stop - position)
                    left_file.seek(position)
                    right_file.seek(position)
                    left, right = left_file.read(length), right_file.read(length)
                    if len(left) != length or len(right) != length:
                        raise CompareError("input changed during comparison (PE diagnosis)")
                    if left != right:
                        counts[name] += sum(map(operator.ne, left, right))
                    position += length
    except OSError as exc:
        raise CompareError(f"cannot read file during PE diagnosis ({exc.strerror})") from exc
    return {"status": "parsed",
            "differing_bytes": {name: counts[name] for name in sorted(counts) if counts[name]}}


def is_mz(path: Path) -> bool:
    try:
        with path.open("rb") as handle:
            return handle.read(2) == b"MZ"
    except OSError:
        return False


def label(entry: dict) -> str:
    return entry["path"] + ("/" if entry["kind"] == "dir" else "")


def build_document(first: str, second: str, inventory: str) -> dict:
    expected, inventory_digest = read_inventory(inventory)
    first_root, first_snapshot, first_entries = read_tree(first)
    second_root, second_snapshot, second_entries = read_tree(second)
    check_inventory(first_snapshot, expected, "first")
    check_inventory(second_snapshot, expected, "second")
    first_map = {entry["path"]: entry for entry in first_entries}
    second_map = {entry["path"]: entry for entry in second_entries}
    missing = sorted(label(first_map[path]) for path in set(first_map) - set(second_map))
    extra = sorted(label(second_map[path]) for path in set(second_map) - set(first_map))
    changed = []
    for rel in sorted(set(first_map) & set(second_map)):
        left, right = first_map[rel], second_map[rel]
        if left == right:
            continue
        item = {"path": rel, "first_kind": left["kind"], "second_kind": right["kind"],
                "first_size": left.get("size"), "second_size": right.get("size"),
                "first_sha256": left.get("sha256"), "second_sha256": right.get("sha256")}
        if left["kind"] == "file" and right["kind"] == "file":
            left_path, right_path = first_root / rel, second_root / rel
            if is_mz(left_path) or is_mz(right_path):
                item["pe"] = diagnose_pe(left_path, right_path, left["size"], right["size"])
        changed.append(item)
    # Final re-check: nothing may have moved since the trees were read.
    if scan(first_root) != first_snapshot or scan(second_root) != second_snapshot:
        raise CompareError("input changed during comparison")
    identical = not (missing or extra or changed)
    return {"schema": SCHEMA, "scope": SCOPE, "inventory_sha256": inventory_digest,
            "result": "identical" if identical else "different",
            "first_manifest_sha256": manifest_digest(first_entries),
            "second_manifest_sha256": manifest_digest(second_entries),
            "first_entry_count": len(first_entries), "second_entry_count": len(second_entries),
            "missing": missing, "extra": extra, "changed": changed}


def write_report(path: str, text: str) -> None:
    """Create the report exclusively: an existing file or link is never opened for writing."""
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_BINARY", 0)
    fd = os.open(path, flags, 0o644)
    with os.fdopen(fd, "wb") as handle:
        handle.write(text.encode("utf-8"))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--first", required=True, help="first unsigned build output directory")
    parser.add_argument("--second", required=True, help="second unsigned build output directory")
    parser.add_argument("--inventory", required=True,
                        help="required expected ship file inventory (use windows-msvc-release-ship-inventory.txt)")
    parser.add_argument("--output", help="create this new JSON report file; default is stdout")
    args = parser.parse_args(argv)
    try:
        check_layout(args.first, args.second, args.output)
        document = build_document(args.first, args.second, args.inventory)
        rendered = json.dumps(document, indent=2, sort_keys=True) + "\n"
        if args.output:
            write_report(args.output, rendered)
        else:
            sys.stdout.write(rendered)
    except (CompareError, OSError) as exc:
        print(f"repro_compare: refused: {exc}", file=sys.stderr)
        return 2
    except Exception as exc:  # fail closed: an input-driven failure is never a traceback
        print(f"repro_compare: refused: internal error ({type(exc).__name__})", file=sys.stderr)
        return 2
    return 0 if document["result"] == "identical" else 1


if __name__ == "__main__":
    raise SystemExit(main())
