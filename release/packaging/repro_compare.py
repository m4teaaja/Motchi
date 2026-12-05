#!/usr/bin/env python3
"""Compare two unsigned build output directories by canonical manifest.

Each directory becomes a manifest of its regular files (relative POSIX path,
size and SHA-256), sorted by path and free of timestamps, absolute paths and
user names. Exit status: 0 when the manifests are identical, 1 when they differ
(the JSON names the missing, extra and changed files), 2 when an input or the
output is refused. "missing" lists files present only in --first; "extra" lists
files present only in --second. Changed PE files are diagnosed by region (COFF
TimeDateStamp, optional header CheckSum, debug directory and CodeView data,
Authenticode certificate table, other bytes), but no difference is ever treated
as acceptable: PLAN permits exemptions only under an ADR, and none exists.

This is a reproducibility check aid. It is not a signed attestation, an SBOM or
Q12 acceptance. It performs no network access and runs no build tool.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import stat
import struct
import sys
from collections import Counter
from pathlib import Path


SCHEMA = 1
SCOPE = "local comparison of two unsigned build outputs; not a signed attestation, SBOM or Q12 acceptance"
MAX_FILES = 10000
MAX_FILE_BYTES = 1 << 30
CHUNK_BYTES = 1 << 20
WINDOWS_REPARSE_POINT = 0x400
DEBUG_ENTRY_BYTES = 28
MAX_DEBUG_ENTRIES = 1024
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


def digest_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(CHUNK_BYTES), b""):
            digest.update(chunk)
    return digest.hexdigest()


def walk_error(exc: OSError) -> None:
    raise CompareError(f"cannot list a directory ({exc.strerror})")


def manifest_for(directory: str) -> tuple[Path, list[dict]]:
    given = Path(directory)
    if not given.is_dir():
        raise CompareError(f"directory missing: {directory}")
    if is_link(os.lstat(given)):
        raise CompareError(f"symlink or reparse point refused as input: {directory}")
    root = given.resolve()
    entries: list[dict] = []
    seen: dict[str, str] = {}
    for dirpath, dirnames, filenames in os.walk(root, onerror=walk_error):
        for name in dirnames + filenames:
            full = Path(dirpath, name)
            if is_link(os.lstat(full)):
                raise CompareError(f"symlink or reparse point refused: {full.relative_to(root).as_posix()}")
        for name in filenames:
            full = Path(dirpath, name)
            rel = full.relative_to(root).as_posix()
            st = os.lstat(full)
            if not stat.S_ISREG(st.st_mode):
                raise CompareError(f"not a regular file: {rel}")
            key = rel.casefold()
            if key in seen:
                raise CompareError(f"paths differ only by case: {seen[key]} and {rel}")
            seen[key] = rel
            if len(entries) >= MAX_FILES:
                raise CompareError(f"more than {MAX_FILES} files in {directory}")
            if st.st_size > MAX_FILE_BYTES:
                raise CompareError(f"file above 1 GiB refused: {rel}")
            try:
                sha = digest_file(full)
            except OSError as exc:
                raise CompareError(f"cannot read file: {rel} ({exc.strerror})") from exc
            entries.append({"path": rel, "size": st.st_size, "sha256": sha})
    if not entries:
        raise CompareError(f"directory is empty: {directory}")
    entries.sort(key=lambda entry: entry["path"])
    return root, entries


def manifest_digest(entries: list[dict]) -> str:
    canonical = json.dumps(entries, sort_keys=True, separators=(",", ":"))
    return hashlib.sha256(canonical.encode("ascii")).hexdigest()


def check_layout(first: str, second: str, output: str | None) -> None:
    for directory in (first, second):
        if not Path(directory).is_dir():
            raise CompareError(f"directory missing: {directory}")
    a, b = Path(first).resolve(), Path(second).resolve()
    if a == b or os.path.samefile(a, b) or a in b.parents or b in a.parents:
        raise CompareError("--first and --second must be different, non-nested directories")
    if output is not None:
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
        return ranges


def name_at(offset: int, ranges: list[tuple[int, int, str]]) -> str:
    for start, end, name in ranges:
        if start <= offset < end:
            return name
    return "other"


def count_span(start: int, end: int, ranges: list[tuple[int, int, str]], counts: Counter) -> None:
    cuts = sorted({start, end} | {point for s, e, _ in ranges for point in (s, e) if start < point < end})
    for low, high in zip(cuts, cuts[1:]):
        counts[name_at(low, ranges)] += high - low


def diagnose_pe(first: Path, second: Path) -> dict:
    regions: dict[str, list[tuple[int, int, str]]] = {}
    reasons: dict[str, str] = {}
    for side, path in (("first", first), ("second", second)):
        try:
            regions[side] = pe_regions(path)
        except (PeError, OSError) as exc:
            reasons[side] = str(exc)
    if reasons:
        return {"status": "unparseable", "reasons": dict(sorted(reasons.items()))}
    combined = regions["first"] + regions["second"]
    first_size, second_size = first.stat().st_size, second.stat().st_size
    common = min(first_size, second_size)
    counts: Counter = Counter()
    with first.open("rb") as left_file, second.open("rb") as right_file:
        offset = 0
        while offset < common:
            length = min(CHUNK_BYTES, common - offset)
            left, right = left_file.read(length), right_file.read(length)
            if left != right:
                for index in range(length):
                    if left[index] != right[index]:
                        counts[name_at(offset + index, combined)] += 1
            offset += length
    if first_size != second_size:
        count_span(common, max(first_size, second_size), combined, counts)
    return {"status": "parsed", "differing_bytes": {name: counts[name] for name in sorted(counts)}}


def is_mz(path: Path) -> bool:
    try:
        with path.open("rb") as handle:
            return handle.read(2) == b"MZ"
    except OSError:
        return False


def build_document(first: str, second: str) -> dict:
    first_root, first_entries = manifest_for(first)
    second_root, second_entries = manifest_for(second)
    first_map = {entry["path"]: entry for entry in first_entries}
    second_map = {entry["path"]: entry for entry in second_entries}
    missing = sorted(set(first_map) - set(second_map))
    extra = sorted(set(second_map) - set(first_map))
    changed = []
    for rel in sorted(set(first_map) & set(second_map)):
        left, right = first_map[rel], second_map[rel]
        if left == right:
            continue
        item = {"path": rel, "first_size": left["size"], "second_size": right["size"],
                "first_sha256": left["sha256"], "second_sha256": right["sha256"]}
        left_path, right_path = first_root / rel, second_root / rel
        if is_mz(left_path) or is_mz(right_path):
            item["pe"] = diagnose_pe(left_path, right_path)
        changed.append(item)
    identical = not (missing or extra or changed)
    return {"schema": SCHEMA, "scope": SCOPE,
            "result": "identical" if identical else "different",
            "first_manifest_sha256": manifest_digest(first_entries),
            "second_manifest_sha256": manifest_digest(second_entries),
            "first_file_count": len(first_entries), "second_file_count": len(second_entries),
            "missing": missing, "extra": extra, "changed": changed}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--first", required=True, help="first unsigned build output directory")
    parser.add_argument("--second", required=True, help="second unsigned build output directory")
    parser.add_argument("--output", help="write the JSON report here; default is stdout")
    args = parser.parse_args(argv)
    try:
        check_layout(args.first, args.second, args.output)
        document = build_document(args.first, args.second)
        rendered = json.dumps(document, indent=2, sort_keys=True) + "\n"
        if args.output:
            Path(args.output).write_text(rendered, encoding="utf-8", newline="\n")
        else:
            sys.stdout.write(rendered)
    except CompareError as exc:
        print(f"repro_compare: refused: {exc}", file=sys.stderr)
        return 2
    except OSError as exc:
        print(f"repro_compare: refused: cannot write output ({exc.strerror})", file=sys.stderr)
        return 2
    return 0 if document["result"] == "identical" else 1


if __name__ == "__main__":
    raise SystemExit(main())
