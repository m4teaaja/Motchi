#!/usr/bin/env python3
"""Create a separately stored, exact-image-bound MSVC PDB archive.

This utility writes one ZIP archive to an explicitly selected destination. It
does not select or enforce released-symbol storage, retention, or access policy.
Those decisions remain open under ADR-005. It does not sign the archive or
qualify a release.
"""

from __future__ import annotations

import argparse
import contextlib
import ctypes
import ctypes.wintypes
import hashlib
import json
import os
import re
import stat
import struct
import sys
import uuid
import zipfile
from pathlib import Path

MAX_IMAGE_BYTES = 1 << 30
MAX_PDB_BYTES = 1 << 31
MAX_PAGES = 1 << 20
MAX_STREAMS = 1 << 16
MAX_DEBUG_ENTRIES = 64
MSF7_MAGIC = b"Microsoft C/C++ MSF 7.00\r\n\x1aDS\0\0\0"
REPARSE_POINT = 0x400


class ArchiveError(ValueError):
    pass


def _is_link(path: Path) -> bool:
    info = os.lstat(path)
    return stat.S_ISLNK(info.st_mode) or bool(getattr(info, "st_file_attributes", 0) & REPARSE_POINT)


def _regular_path(path: Path) -> Path:
    absolute = Path(os.path.abspath(path))
    current = Path(absolute.anchor)
    for part in absolute.parts[1:]:
        current /= part
        if _is_link(current):
            raise ArchiveError(f"linked path component refused: {path}")
    info = os.stat(absolute, follow_symlinks=False)
    if not stat.S_ISREG(info.st_mode):
        raise ArchiveError(f"not a regular file: {path}")
    return absolute


def _directory_path(path: Path) -> Path:
    absolute = Path(os.path.abspath(path))
    current = Path(absolute.anchor)
    for part in absolute.parts[1:]:
        current /= part
        if _is_link(current):
            raise ArchiveError(f"linked directory component refused: {path}")
    if not absolute.is_dir():
        raise ArchiveError(f"directory does not exist: {path}")
    return absolute


def _stable_bytes(path: Path, limit: int) -> bytes:
    path = _regular_path(path)
    before = os.stat(path, follow_symlinks=False)
    if before.st_size > limit:
        raise ArchiveError(f"input exceeds size limit: {path}")
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    fd = os.open(path, flags)
    try:
        opened = os.fstat(fd)
        if (opened.st_dev, opened.st_ino, opened.st_size, opened.st_mtime_ns) != (
                before.st_dev, before.st_ino, before.st_size, before.st_mtime_ns):
            raise ArchiveError(f"input changed before read: {path}")
        chunks = []
        remaining = limit + 1
        while remaining:
            chunk = os.read(fd, min(1 << 20, remaining))
            if not chunk:
                break
            chunks.append(chunk)
            remaining -= len(chunk)
        data = b"".join(chunks)
        after = os.fstat(fd)
        if len(data) != before.st_size or (after.st_dev, after.st_ino, after.st_size, after.st_mtime_ns) != (
                before.st_dev, before.st_ino, before.st_size, before.st_mtime_ns):
            raise ArchiveError(f"input changed while read: {path}")
        return data
    finally:
        os.close(fd)


def _pe_codeview(image: bytes) -> tuple[bytes, int]:
    def need(offset: int, length: int) -> None:
        if offset < 0 or length < 0 or offset > len(image) or length > len(image) - offset:
            raise ArchiveError("malformed PE image bounds")

    def u16(offset: int) -> int:
        need(offset, 2)
        return struct.unpack_from("<H", image, offset)[0]

    def u32(offset: int) -> int:
        need(offset, 4)
        return struct.unpack_from("<I", image, offset)[0]

    if len(image) < 64 or image[:2] != b"MZ":
        raise ArchiveError("image is not a PE file")
    pe_at = u32(0x3C)
    need(pe_at, 24)
    if image[pe_at:pe_at + 4] != b"PE\0\0":
        raise ArchiveError("missing PE signature")
    coff = pe_at + 4
    sections_n = u16(coff + 2)
    optional_size = u16(coff + 16)
    optional = coff + 20
    need(optional, optional_size)
    magic = u16(optional)
    if magic == 0x10B:
        count_at, directories_at = optional + 92, optional + 96
    elif magic == 0x20B:
        count_at, directories_at = optional + 108, optional + 112
    else:
        raise ArchiveError("unsupported PE optional header")
    if count_at + 4 > optional + optional_size:
        raise ArchiveError("truncated PE optional header")
    directory_count = min(u32(count_at), 16)
    if directories_at + directory_count * 8 > optional + optional_size:
        raise ArchiveError("truncated PE data directory table")
    need(directories_at, directory_count * 8)
    if directory_count <= 6:
        raise ArchiveError("PE image has no debug data directory")
    debug_rva, debug_size = struct.unpack_from("<II", image, directories_at + 6 * 8)
    if debug_size == 0 or debug_size % 28 or debug_size // 28 > MAX_DEBUG_ENTRIES:
        raise ArchiveError("PE debug directory is absent or malformed")
    section_at = optional + optional_size
    need(section_at, sections_n * 40)
    sections = []
    for i in range(sections_n):
        off = section_at + 40 * i
        _, virtual_address, raw_size, raw_pointer = struct.unpack_from("<IIII", image, off + 8)
        sections.append((virtual_address, raw_size, raw_pointer))

    def rva_to_file(rva: int, size: int) -> int:
        for va, raw_size, raw in sections:
            if va <= rva and rva + size <= va + raw_size:
                result = raw + rva - va
                need(result, size)
                return result
        raise ArchiveError("PE debug data RVA is not backed by file bytes")

    table_at = rva_to_file(debug_rva, debug_size)
    found = []
    for i in range(debug_size // 28):
        entry = table_at + i * 28
        _characteristics, _stamp, _major, _minor, kind, size, _rva, pointer = struct.unpack_from(
            "<IIHHIIII", image, entry)
        if kind != 2:
            continue
        need(pointer, size)
        data = image[pointer:pointer + size]
        if len(data) < 25 or data[:4] != b"RSDS" or b"\0" not in data[24:]:
            raise ArchiveError("CodeView RSDS record lacks a NUL-terminated PDB pathname")
        if data[24] == 0:
            raise ArchiveError("CodeView RSDS record has an empty PDB pathname")
        found.append((data[4:20], struct.unpack_from("<I", data, 20)[0]))
    if len(found) != 1:
        raise ArchiveError("PE image must contain exactly one CodeView RSDS record")
    return found[0]


def _pdb_identity(pdb: bytes) -> tuple[bytes, int]:
    if len(pdb) < 56 or pdb[:32] != MSF7_MAGIC:
        raise ArchiveError("PDB is not MSF 7.0")
    page_size, _free_map, num_pages, directory_bytes, _reserved, block_map = struct.unpack_from(
        "<IIIIII", pdb, 32)
    if page_size < 512 or page_size > (1 << 20) or page_size & (page_size - 1):
        raise ArchiveError("invalid PDB page size")
    if num_pages == 0 or num_pages > MAX_PAGES or num_pages * page_size > len(pdb):
        raise ArchiveError("invalid PDB page count")
    if directory_bytes < 4 or directory_bytes > MAX_PDB_BYTES:
        raise ArchiveError("invalid PDB directory size")
    directory_pages = (directory_bytes + page_size - 1) // page_size
    block_map_at = block_map * page_size
    if block_map >= num_pages or block_map_at + directory_pages * 4 > len(pdb):
        raise ArchiveError("invalid PDB block map")
    blocks = struct.unpack_from(f"<{directory_pages}I", pdb, block_map_at)
    if any(n >= num_pages for n in blocks):
        raise ArchiveError("PDB directory references an invalid page")
    directory = b"".join(pdb[n * page_size:(n + 1) * page_size] for n in blocks)[:directory_bytes]
    stream_count = struct.unpack_from("<I", directory, 0)[0]
    if stream_count < 2 or stream_count > MAX_STREAMS:
        raise ArchiveError("invalid PDB stream count")
    size_table_end = 4 + stream_count * 4
    if size_table_end > len(directory):
        raise ArchiveError("truncated PDB stream size table")
    sizes = struct.unpack_from(f"<{stream_count}I", directory, 4)
    cursor = size_table_end
    stream0_pages = 0 if sizes[0] == 0xFFFFFFFF else (sizes[0] + page_size - 1) // page_size
    cursor += stream0_pages * 4
    stream1_pages = (sizes[1] + page_size - 1) // page_size
    if sizes[1] < 28 or sizes[1] == 0xFFFFFFFF or cursor + stream1_pages * 4 > len(directory):
        raise ArchiveError("missing or truncated PDB info stream")
    stream_pages = struct.unpack_from(f"<{stream1_pages}I", directory, cursor)
    if any(n >= num_pages for n in stream_pages):
        raise ArchiveError("PDB info stream references an invalid page")
    info = b"".join(pdb[n * page_size:(n + 1) * page_size] for n in stream_pages)[:sizes[1]]
    version = struct.unpack_from("<I", info, 0)[0]
    if version != 20000404:  # PDB v7 info stream used by current MSVC linkers.
        raise ArchiveError("unsupported PDB info stream version")
    age = struct.unpack_from("<I", info, 8)[0]
    return info[12:28], age


def _safe_field(value: str, label: str, pattern: str | None = None) -> str:
    if not value or len(value) > 256 or "\0" in value:
        raise ArchiveError(f"invalid {label}")
    if pattern and re.fullmatch(pattern, value) is None:
        raise ArchiveError(f"invalid {label}")
    return value


def _within(child: Path, parent: Path) -> bool:
    if os.name == "nt":
        child_parts = tuple(part.casefold() for part in child.parts)
        parent_parts = tuple(part.casefold() for part in parent.parts)
        return len(child_parts) >= len(parent_parts) and child_parts[:len(parent_parts)] == parent_parts
    try:
        child.relative_to(parent)
        return True
    except ValueError:
        return False


def _extended_windows_path(path: Path) -> str:
    value = str(path)
    if value.startswith("\\\\") or not re.match(r"^[A-Za-z]:\\", value):
        raise ArchiveError("symbol archives require a local drive path")
    return "\\\\?\\" + value


def _directory_chains_overlap(destination_ids: list[tuple[int, int, int]],
                              shipping_ids: list[tuple[int, int, int]]) -> bool:
    return (destination_ids[-1] in shipping_ids or shipping_ids[-1] in destination_ids)


@contextlib.contextmanager
def _lock_windows_directory_chains(*directories: Path):
    """Pin every path component against rename/reparse substitution until publication ends."""
    if os.name != "nt":
        raise ArchiveError("handle-bound symbol publication requires Windows")
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    create_file = kernel32.CreateFileW
    create_file.argtypes = [ctypes.c_wchar_p, ctypes.wintypes.DWORD, ctypes.wintypes.DWORD,
                            ctypes.c_void_p, ctypes.wintypes.DWORD, ctypes.wintypes.DWORD,
                            ctypes.wintypes.HANDLE]
    create_file.restype = ctypes.wintypes.HANDLE
    get_info = kernel32.GetFileInformationByHandleEx
    get_info.argtypes = [ctypes.wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, ctypes.wintypes.DWORD]
    get_info.restype = ctypes.wintypes.BOOL
    get_file_info = kernel32.GetFileInformationByHandle
    get_file_info.argtypes = [ctypes.wintypes.HANDLE, ctypes.c_void_p]
    get_file_info.restype = ctypes.wintypes.BOOL
    get_drive_type = kernel32.GetDriveTypeW
    get_drive_type.argtypes = [ctypes.c_wchar_p]
    get_drive_type.restype = ctypes.wintypes.UINT
    close_handle = kernel32.CloseHandle
    close_handle.argtypes = [ctypes.wintypes.HANDLE]
    close_handle.restype = ctypes.wintypes.BOOL
    invalid = ctypes.c_void_p(-1).value
    share_read_write = 0x1 | 0x2  # FILE_SHARE_READ | FILE_SHARE_WRITE; omit FILE_SHARE_DELETE.
    flags = 0x02000000 | 0x00200000  # FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT
    file_read_attributes = 0x80
    file_attribute_directory = 0x10
    file_attribute_reparse_point = 0x400

    class AttributeTag(ctypes.Structure):
        _fields_ = [("attributes", ctypes.wintypes.DWORD), ("tag", ctypes.wintypes.DWORD)]

    class FileTime(ctypes.Structure):
        _fields_ = [("low", ctypes.wintypes.DWORD), ("high", ctypes.wintypes.DWORD)]

    class FileInformation(ctypes.Structure):
        _fields_ = [("attributes", ctypes.wintypes.DWORD), ("creation", FileTime),
                    ("last_access", FileTime), ("last_write", FileTime),
                    ("volume_serial", ctypes.wintypes.DWORD), ("size_high", ctypes.wintypes.DWORD),
                    ("size_low", ctypes.wintypes.DWORD), ("links", ctypes.wintypes.DWORD),
                    ("index_high", ctypes.wintypes.DWORD), ("index_low", ctypes.wintypes.DWORD)]

    handles = []
    try:
        chains = []
        for requested in directories:
            absolute = Path(os.path.abspath(requested))
            if not re.fullmatch(r"[A-Za-z]:", absolute.drive):
                raise ArchiveError("symbol archives require a local drive path")
            if get_drive_type(absolute.anchor) != 3:  # DRIVE_FIXED; avoid remote/removable namespace semantics.
                raise ArchiveError("symbol archives require a fixed local volume")
            components = [Path(absolute.anchor)]
            current = Path(absolute.anchor)
            for part in absolute.parts[1:]:
                current /= part
                components.append(current)
            chain = []
            for component in components:
                access = file_read_attributes
                handle = create_file(_extended_windows_path(component), access,
                                     share_read_write, None, 3, flags, None)  # OPEN_EXISTING
                if handle == invalid:
                    error = ctypes.get_last_error()
                    raise OSError(error, f"cannot pin directory component {component}")
                handles.append(handle)
                info = AttributeTag()
                if not get_info(handle, 9, ctypes.byref(info), ctypes.sizeof(info)):
                    error = ctypes.get_last_error()
                    raise OSError(error, f"cannot inspect directory component {component}")
                if not info.attributes & file_attribute_directory or info.attributes & file_attribute_reparse_point:
                    raise ArchiveError(f"non-directory or reparse point in directory chain: {component}")
                chain.append(handle)
            chains.append(chain)
        if len(chains) != 2:
            raise ArchiveError("destination and shipping directory chains are required")

        def directory_ids(chain):
            identities = []
            for handle in chain:
                info = FileInformation()
                if not get_file_info(handle, ctypes.byref(info)):
                    error = ctypes.get_last_error()
                    raise OSError(error, "cannot identify a pinned directory component")
                identities.append((info.volume_serial, info.index_high, info.index_low))
            return identities

        destination_ids = directory_ids(chains[0])
        shipping_ids = directory_ids(chains[1])
        if _directory_chains_overlap(destination_ids, shipping_ids):
            raise ArchiveError("archive destination aliases or overlaps the shipping tree")
        yield
    finally:
        for handle in reversed(handles):
            close_handle(handle)


def _publish_windows_archive(destination: Path, build_id: str, manifest: dict,
                             pdb: bytes) -> None:
    """Stage and publish while the destination and shipping namespaces stay pinned."""
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    create_file = kernel32.CreateFileW
    create_file.argtypes = [ctypes.c_wchar_p, ctypes.wintypes.DWORD, ctypes.wintypes.DWORD,
                            ctypes.c_void_p, ctypes.wintypes.DWORD, ctypes.wintypes.DWORD,
                            ctypes.wintypes.HANDLE]
    create_file.restype = ctypes.wintypes.HANDLE
    duplicate_handle = kernel32.DuplicateHandle
    duplicate_handle.argtypes = [ctypes.wintypes.HANDLE, ctypes.wintypes.HANDLE, ctypes.wintypes.HANDLE,
                                 ctypes.POINTER(ctypes.wintypes.HANDLE), ctypes.wintypes.DWORD,
                                 ctypes.wintypes.BOOL, ctypes.wintypes.DWORD]
    duplicate_handle.restype = ctypes.wintypes.BOOL
    get_current_process = kernel32.GetCurrentProcess
    get_current_process.restype = ctypes.wintypes.HANDLE
    set_info = kernel32.SetFileInformationByHandle
    set_info.argtypes = [ctypes.wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, ctypes.wintypes.DWORD]
    set_info.restype = ctypes.wintypes.BOOL
    close_handle = kernel32.CloseHandle
    close_handle.argtypes = [ctypes.wintypes.HANDLE]
    close_handle.restype = ctypes.wintypes.BOOL
    invalid = ctypes.c_void_p(-1).value

    temporary_name = f".{destination.name}.{uuid.uuid4().hex}.tmp"
    temporary = destination.parent / temporary_name
    file_handle = create_file(_extended_windows_path(temporary), 0xC0000000 | 0x00010000,
                              0x1 | 0x2, None, 1, 0x100 | 0x00200000, None)
    if file_handle == invalid:
        error = ctypes.get_last_error()
        raise OSError(error, "cannot exclusively create the archive staging file")

    duplicate = ctypes.wintypes.HANDLE()
    fd = None
    published = False
    try:
        process = get_current_process()
        if not duplicate_handle(process, file_handle, process, ctypes.byref(duplicate), 0, False, 2):
            error = ctypes.get_last_error()
            raise OSError(error, "cannot retain archive staging handle")
        import msvcrt
        fd = msvcrt.open_osfhandle(int(duplicate.value), os.O_RDWR | os.O_BINARY)
        duplicate = ctypes.wintypes.HANDLE()  # fd now owns the duplicate.
        with os.fdopen(fd, "w+b") as output:
            fd = None
            encoded = (json.dumps(manifest, sort_keys=True, indent=2) + "\n").encode("utf-8")
            with zipfile.ZipFile(output, "w", compression=zipfile.ZIP_STORED) as archive:
                archive.writestr("manifest.json", encoded)
                archive.writestr(f"symbols/{build_id}.pdb", pdb)
            output.flush()
            os.fsync(output.fileno())

        _rename_staged_windows_file(file_handle, temporary, destination, set_info)
        published = True
    finally:
        if fd is not None:
            os.close(fd)
        if duplicate.value:
            close_handle(duplicate)
        if not published:
            class FileDispositionInfo(ctypes.Structure):
                _fields_ = [("delete_file", ctypes.wintypes.BOOL)]

            disposition = FileDispositionInfo(True)
            if not set_info(file_handle, 4, ctypes.byref(disposition), ctypes.sizeof(disposition)):
                error = ctypes.get_last_error()
                close_handle(file_handle)
                raise OSError(error, "archive staging cleanup failed; staging file remains outside ship tree")
        close_handle(file_handle)


def _rename_staged_windows_file(file_handle, temporary: Path, destination: Path, set_info) -> None:
    """Atomically rename the retained staging file to its absolute destination."""
    # A NULL RootDirectory selects the absolute destination. Every ancestor in
    # both trees is held open without FILE_SHARE_DELETE, so those path components
    # cannot be renamed or substituted meanwhile. The source handle likewise
    # denies delete sharing, pinning the staging pathname until this rename.
    name_bytes = _extended_windows_path(destination).encode("utf-16-le")

    class FileRenameInfo(ctypes.Structure):
        _fields_ = [("replace_if_exists", ctypes.c_byte),
                    ("root_directory", ctypes.wintypes.HANDLE),
                    ("file_name_length", ctypes.wintypes.DWORD),
                    ("file_name", ctypes.wintypes.WCHAR * 1)]

    name_offset = FileRenameInfo.file_name.offset
    buffer = ctypes.create_string_buffer(name_offset + len(name_bytes) + 2)
    rename_info = ctypes.cast(buffer, ctypes.POINTER(FileRenameInfo)).contents
    rename_info.replace_if_exists = 0
    rename_info.root_directory = None
    rename_info.file_name_length = len(name_bytes)
    ctypes.memmove(ctypes.addressof(buffer) + name_offset, name_bytes, len(name_bytes))
    if not set_info(file_handle, 3, buffer, len(buffer)):  # FileRenameInfo; no replacement.
        error = ctypes.get_last_error()
        raise OSError(error, "cannot atomically publish the archive without replacement")


def create_archive(*, image_path: Path, pdb_path: Path, destination: Path,
                   ship_root: Path, build_id: str, source_commit: str,
                   toolchain: str) -> dict:
    build_id = _safe_field(build_id, "build ID", r"[A-Za-z0-9._-]{1,128}")
    source_commit = _safe_field(source_commit, "source commit", r"[0-9a-fA-F]{40,64}")
    toolchain = _safe_field(toolchain, "toolchain identity")
    ship_root = Path(os.path.abspath(ship_root))
    if _is_link(ship_root):
        raise ArchiveError("shipping root is linked")
    image_path = _regular_path(image_path)
    pdb_path = _regular_path(pdb_path)
    if not _within(image_path, ship_root):
        raise ArchiveError("image must be inside the declared shipping tree")
    if _within(pdb_path, ship_root):
        raise ArchiveError("PDB must be outside the shipping tree")
    image = _stable_bytes(image_path, MAX_IMAGE_BYTES)
    pdb = _stable_bytes(pdb_path, MAX_PDB_BYTES)
    image_guid, image_age = _pe_codeview(image)
    pdb_guid, pdb_age = _pdb_identity(pdb)
    if (image_guid, image_age) != (pdb_guid, pdb_age):
        raise ArchiveError("PDB GUID/age does not match the exact image CodeView record")

    destination = Path(os.path.abspath(destination))
    _directory_path(destination.parent)
    if _within(destination, ship_root) or _within(ship_root, destination):
        raise ArchiveError("archive destination must be separate from shipping tree")
    manifest = {
        "schema": 1,
        "build_id": build_id,
        "source_commit": source_commit.lower(),
        "toolchain_identity": toolchain,
        "image": {
            "name": image_path.name,
            "sha256": hashlib.sha256(image).hexdigest(),
            "length": len(image),
            "codeview_guid": image_guid.hex(),
            "codeview_age": image_age,
        },
        "pdb": {
            "name": f"{build_id}.pdb",
            "sha256": hashlib.sha256(pdb).hexdigest(),
            "length": len(pdb),
            "codeview_guid": pdb_guid.hex(),
            "codeview_age": pdb_age,
        },
    }
    # Keep both namespaces pinned throughout the final collision check, staging,
    # atomic publication and handle-based cleanup. The final rename uses the
    # retained staging-file handle; its absolute destination ancestors stay pinned.
    with _lock_windows_directory_chains(destination.parent, ship_root):
        if destination.exists() or destination.is_symlink():
            raise ArchiveError("archive destination already exists")
        _publish_windows_archive(destination, build_id, manifest, pdb)
    return manifest


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, required=True, help="exact shipped EXE or DLL")
    parser.add_argument("--pdb", type=Path, required=True, help="matching PDB outside shipping tree")
    parser.add_argument("--ship-root", type=Path, required=True)
    parser.add_argument("--destination", type=Path, required=True, help="new archive path outside shipping tree")
    parser.add_argument("--build-id", required=True)
    parser.add_argument("--source-commit", required=True)
    parser.add_argument("--toolchain", required=True)
    args = parser.parse_args(argv)
    try:
        result = create_archive(image_path=args.image, pdb_path=args.pdb,
                                destination=args.destination, ship_root=args.ship_root,
                                build_id=args.build_id, source_commit=args.source_commit,
                                toolchain=args.toolchain)
        print(json.dumps({"result": "archived", "manifest": result}, sort_keys=True))
        return 0
    except (ArchiveError, OSError, zipfile.BadZipFile) as exc:
        print(f"symbol_archive: refused: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
