#!/usr/bin/env python3
"""Prove default nlohmann download is skipped when extraction is unowned."""
from __future__ import annotations

import contextlib
import ctypes
import hashlib
import http.server
import json
import pathlib
import shutil
import subprocess
import sys
import threading
import re
import tempfile


class Handler(http.server.BaseHTTPRequestHandler):
    requested = False
    archive = b"controlled invalid archive"

    def do_GET(self) -> None:
        type(self).requested = True
        self.send_response(200)
        self.send_header("Content-Length", str(len(self.archive)))
        self.end_headers()
        self.wfile.write(self.archive)

    def log_message(self, _format: str, *_args: object) -> None:
        pass


@contextlib.contextmanager
def workspace_drive_alias(root: pathlib.Path):
    """Temporarily alias the same workspace root to bound nested CMake paths."""
    if sys.platform != "win32":
        yield root
        return
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.GetLogicalDrives.restype = ctypes.c_uint32
    drives = kernel32.GetLogicalDrives()
    for index in range(25, 1, -1):
        if drives & (1 << index):
            continue
        drive = f"{chr(ord('A') + index)}:"
        mapped = subprocess.run(["subst", drive, str(root)], capture_output=True, text=True)
        if mapped.returncode != 0:
            continue
        try:
            yield pathlib.Path(drive + "\\")
        finally:
            removed = subprocess.run(["subst", drive, "/d"], capture_output=True, text=True)
            if removed.returncode != 0:
                raise RuntimeError(f"temporary workspace drive alias cleanup failed: {removed.stderr}")
        return
    raise RuntimeError("no unused drive letter is available for the bounded CMake fixture")


def run_probes(cmake: str, source: pathlib.Path, output: pathlib.Path,
               sodium: str, ninja: str, cl: str, linker: str) -> None:
    with tempfile.TemporaryDirectory(prefix="unowned-download-", dir=output) as temp:
        probe_root = pathlib.Path(temp)
        build = probe_root / "build"
        sentinel_dir = build / "verified-nlohmann-json"
        sentinel_dir.mkdir(parents=True)
        sentinel = sentinel_dir / "user-owned.txt"
        sentinel.write_text("preserve me", encoding="ascii")
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        probe_source = probe_root / "source"
        try:
            shutil.copytree(source, probe_source)
            lock_path = probe_source / "dependency-lock.json"
            lock = json.loads(lock_path.read_text(encoding="utf-8"))
            lock["nlohmann_json"]["archive"] = f"http://127.0.0.1:{server.server_port}/archive"
            lock_path.write_text(json.dumps(lock, indent=2) + "\n", encoding="utf-8")
            thread.start()
            command = [cmake, "-S", str(probe_source), "-B", str(build), "-G", "Ninja",
                   f"-DCMAKE_MAKE_PROGRAM={ninja}", f"-DCMAKE_CXX_COMPILER={cl}",
                   f"-DCMAKE_LINKER={linker}", f"-DMOTCHI_SODIUM_ARCHIVE={sodium}"]
            result = subprocess.run(command, capture_output=True, text=True, timeout=90)
            output_text = result.stdout + result.stderr
            normalized = re.sub(r"\s+", " ", output_text)
            if result.returncode == 0 or "Refusing to remove dependency source directory without Motchi ownership marker" not in normalized:
                raise RuntimeError(f"configure did not reject unowned extraction destination:\n{output_text}")
            leftovers = list(build.glob(".motchi-nlohmann-*.part"))
            if leftovers:
                raise RuntimeError(f"default-download failure left staging archives: {leftovers}")
            if Handler.requested:
                raise RuntimeError("CMake sent an HTTP request before rejecting the unowned extraction destination")
            if sentinel.read_text(encoding="ascii") != "preserve me":
                raise RuntimeError("unowned extraction sentinel changed")
            print("PASS default-download path rejects unowned destination before HTTP request; no .part; sentinel preserved")

            # A matching digest lets this invalid local archive reach the child extraction worker.
            failure_source = probe_root / "extraction-failure-source"
            shutil.copytree(source, failure_source)
            failure_lock_path = failure_source / "dependency-lock.json"
            failure_lock = json.loads(failure_lock_path.read_text(encoding="utf-8"))
            failure_lock["nlohmann_json"]["archive"] = f"http://127.0.0.1:{server.server_port}/invalid"
            failure_lock["nlohmann_json"]["archive_sha256"] = hashlib.sha256(Handler.archive).hexdigest()
            failure_lock_path.write_text(json.dumps(failure_lock, indent=2) + "\n", encoding="utf-8")
            failure_build = probe_root / "extraction-failure-build"
            failure_result = subprocess.run(
                [cmake, "-S", str(failure_source), "-B", str(failure_build), "-G", "Ninja",
                 f"-DCMAKE_MAKE_PROGRAM={ninja}", f"-DCMAKE_CXX_COMPILER={cl}",
                 f"-DCMAKE_LINKER={linker}", f"-DMOTCHI_SODIUM_ARCHIVE={sodium}"],
                capture_output=True, text=True, timeout=90)
            failure_text = re.sub(r"\s+", " ", failure_result.stdout + failure_result.stderr)
            failure_marker = failure_build / "verified-nlohmann-json/.motchi-native-qa-owned-dependency"
            if failure_result.returncode == 0 or "Pinned nlohmann archive extraction failed" not in failure_text:
                raise RuntimeError(f"controlled extraction failure did not return recoverable status:\n{failure_text}")
            if not failure_marker.is_file() or list(failure_build.glob(".motchi-nlohmann-*.part")):
                raise RuntimeError("extraction failure did not preserve ownership marker or remove archive staging")
            print("PASS controlled extraction failure returned to parent; archive removed; extraction directory remains marked")
        finally:
            if thread.ident is not None:
                server.shutdown()
            server.server_close()
            if thread.ident is not None:
                thread.join(timeout=2)


def main() -> int:
    if len(sys.argv) != 9:
        raise SystemExit("usage: CMAKE REPO_ROOT OUTPUT_DIR SODIUM_ARCHIVE NLohmann_ARCHIVE NINJA CL LINK")
    cmake, repo_raw, output_raw, sodium, _nlohmann_raw, ninja, cl, linker = sys.argv[1:]
    repo = pathlib.Path(repo_raw).resolve()
    output = pathlib.Path(output_raw).resolve()
    relative_output = output.relative_to(repo)
    source = repo / "client/provisioner/native-qa"
    with workspace_drive_alias(repo) as alias:
        # The alias points into this same repository; only nested temporary
        # paths use it. The caller's main helper and pairing paths stay canonical.
        run_probes(cmake, source, alias / relative_output, sodium, ninja, cl, linker)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
