#!/usr/bin/env python3
"""Exercise the shared CMake download script with local success and failures."""
from __future__ import annotations

import hashlib
import http.server
import pathlib
import subprocess
import sys
import tempfile
import threading
import time


class Handler(http.server.BaseHTTPRequestHandler):
    payload = b"local fixture archive payload"

    def do_GET(self) -> None:
        if self.path == "/slow":
            self.send_response(200)
            self.send_header("Content-Length", "1000")
            self.end_headers()
            try:
                for _ in range(100):
                    self.wfile.write(b"x")
                    self.wfile.flush()
                    time.sleep(0.45)
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(self.payload)))
        self.end_headers()
        self.wfile.write(self.payload)

    def log_message(self, _format: str, *_args: object) -> None:
        pass


def main() -> int:
    if len(sys.argv) != 4:
        raise SystemExit("usage: cmake_download_timeout.py CMAKE SCRIPT OUTPUT_DIR")
    cmake, script, output = sys.argv[1:]
    cmake_lists = pathlib.Path(__file__).resolve().parents[3] / "client/provisioner/native-qa/CMakeLists.txt"
    source = cmake_lists.read_text(encoding="utf-8")
    prepare = source.index('motchi_prepare_owned_extraction("${nlohmann_root}"', source.index("else()", source.index("set(nlohmann_archive_owned FALSE)")))
    download = source.index('file(DOWNLOAD "${nlohmann_url}"')
    if prepare > download:
        raise RuntimeError("nlohmann extraction destination is not prepared before default archive download")
    if "set(nlohmann_archive_owned FALSE)" not in source or "set(nlohmann_archive_owned TRUE)" not in source:
        raise RuntimeError("nlohmann staging ownership is not explicitly tracked")
    if source.count("if(nlohmann_archive_owned)") != 3:
        raise RuntimeError("owned nlohmann staging cleanup is missing a hash-mismatch, extraction-failure, or post-extraction guard")
    for diagnostic in ("Unable to remove failed nlohmann staging archive",
                       "Unable to remove mismatched nlohmann staging archive",
                       "Unable to remove staging archive after extraction failure",
                       "Unable to remove extracted nlohmann staging archive"):
        if diagnostic not in source:
            raise RuntimeError(f"nlohmann cleanup branch lacks absence verification: {diagnostic}")
    print("PASS nlohmann owned-stage cleanup guards cover failure, hash mismatch, and extraction")
    worker = cmake_lists.with_name("archive-extract-worker.cmake")
    if ("Pinned nlohmann archive extraction failed" not in source or not worker.is_file()
            or "file(WRITE \"${worker}\"" in source or "set(worker \"${CMAKE_BINARY_DIR}/" in source):
        raise RuntimeError("nlohmann extraction is not isolated behind a recoverable child worker")
    print("PASS archive extraction uses recoverable child CMake worker")
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        # Exercise path spaces and non-ASCII in the -D argument, while the script stays ASCII.
        stage = pathlib.Path(output) / "download fixtures ü space"
        stage.mkdir()
        def invoke(url: str, name: str, digest: str, expect_success: bool) -> tuple[subprocess.CompletedProcess[str], pathlib.Path]:
            target = stage / name
            command = [cmake, f"-DMOTCHI_DOWNLOAD_URL={url}", f"-DMOTCHI_DOWNLOAD_PATH={target.as_posix()}",
                       f"-DMOTCHI_DOWNLOAD_SHA256={digest}", "-P", script]
            result = subprocess.run(command, capture_output=True, text=True, timeout=8)
            if expect_success:
                if result.returncode or not target.exists() or hashlib.sha256(target.read_bytes()).hexdigest() != digest:
                    raise RuntimeError(f"local good download failed: {result.stdout}{result.stderr}")
            elif result.returncode == 0 or target.exists():
                raise RuntimeError(f"failed download left partial bytes or succeeded: {name}\n{result.stdout}{result.stderr}")
            return result, target

        base = f"http://127.0.0.1:{server.server_port}"
        digest = hashlib.sha256(Handler.payload).hexdigest()
        invoke(base + "/good", "good.zip", digest, True)
        print("PASS local good archive download; path includes spaces and non-ASCII")
        started = time.monotonic()
        target = stage / "timeout.partial"
        timed = subprocess.run([cmake, f"-DMOTCHI_DOWNLOAD_URL={base}/slow", f"-DMOTCHI_DOWNLOAD_PATH={target.as_posix()}",
                                f"-DMOTCHI_DOWNLOAD_SHA256={digest}", "-DMOTCHI_DOWNLOAD_TIMEOUT=2",
                                "-DMOTCHI_DOWNLOAD_INACTIVITY_TIMEOUT=1", "-P", script],
                               capture_output=True, text=True, timeout=8)
        elapsed = time.monotonic() - started
        if elapsed >= 5 or timed.returncode == 0 or target.exists() or "Pinned archive download failed" not in timed.stderr + timed.stdout:
            raise RuntimeError(f"bounded timeout status branch not exercised ({elapsed:.2f}s): {timed.stdout}{timed.stderr}")
        print(f"PASS timeout status branch removed partial file ({elapsed:.2f}s)")
        mismatch, _ = invoke(base + "/good", "mismatch.zip", "0" * 64, False)
        if "SHA-256 mismatch" not in mismatch.stderr + mismatch.stdout:
            raise RuntimeError(f"hash mismatch branch not exercised: {mismatch.stdout}{mismatch.stderr}")
        print("PASS hash mismatch branch removed downloaded file")
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
