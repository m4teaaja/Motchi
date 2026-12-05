"""Exercise only the freshly built unenrolled QA pair and its frozen wire fixtures."""
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import struct
import sys
import subprocess
import time

if len(sys.argv) != 4:
    raise SystemExit("usage: native_qa_fixtures.py <fresh-helper.exe> <fresh-startup.exe> <disposable-pipe-fixture.exe>")
if sys.argv[1] == "--lifecycle-only":
    helper = Path(sys.argv[2]).resolve(strict=True)
    startup = None
    fixture_helper = Path(sys.argv[3]).resolve(strict=True)
else:
    helper = Path(sys.argv[1]).resolve(strict=True)
    startup = Path(sys.argv[2]).resolve(strict=True)
    fixture_helper = Path(sys.argv[3]).resolve(strict=True)
root = Path(__file__).resolve().parents[3]
vectors = {v["name"]: bytes.fromhex(v["wire"]) for v in json.loads(
    (root / "contracts/startup/fixtures/pipe-v2/frames.json").read_text())}


def sequence(frame, number):
    return frame[:12] + struct.pack("<I", number) + frame[16:]


def exchange(name, request, expected, success):
    clock = ctypes.windll.kernel32.GetTickCount64
    clock.restype = ctypes.c_ulonglong
    start = clock()
    context = struct.pack("<4sHHQQQII16sI", b"MTSC", 1, 60, start, start + 10000,
                          17, 1, 1, os.urandom(16), 0)
    with subprocess.Popen([helper], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
        try:
            response, errors = child.communicate(context + vectors["hello"] + request, timeout=5)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()
            raise
        ack = b"MTHA" + struct.pack("<HH", 1, 68) + context[8:56] + struct.pack("<I", child.pid) + bytes(8)
        if response != ack + vectors["hello-ack"] + expected or errors or (child.returncode == 0) != success:
            raise RuntimeError(name)
    print("PASS", name)


for mode in ("remember-off", "remember-on", "remembered"):
    exchange(mode, vectors[mode], sequence(vectors["unavailable-602"], 2), True)
for invalid in ("bad-mode", "bad-remember", "remembered-flag-on", "auth-reserved", "wrong-minor",
                "auth-short-length", "auth-eof", "auth-oversize", "auth-generation-zero"):
    exchange(invalid, sequence(vectors[invalid], 2), b"", False)
exchange("shutdown", sequence(vectors["shutdown"], 2), b"", True)
exchange("EOF", b"", b"", False)

def read_exact(stream, count):
    chunks = bytearray()
    while len(chunks) < count:
        part = stream.read(count - len(chunks))
        if not part:
            raise RuntimeError("fixture pipe closed mid-frame")
        chunks.extend(part)
    return bytes(chunks)

def read_frame(stream):
    header = read_exact(stream, 24)
    size = struct.unpack_from("<I", header, 20)[0]
    return header + read_exact(stream, size)

def expect_golden(child, name, generation, sequence_number):
    actual = read_frame(child.stdout)
    expected = sequence(vectors[name], sequence_number)
    expected = expected[:16] + struct.pack("<I", generation) + expected[20:]
    if actual != expected:
        raise RuntimeError(f"Pipe V2 fixture diverged from golden {name}: {actual.hex()}")

def run_lifecycle(scenario):
    clock = ctypes.windll.kernel32.GetTickCount64
    clock.restype = ctypes.c_ulonglong
    start = clock()
    context = struct.pack("<4sHHQQQII16sI", b"MTSC", 1, 60, start, start + 10000,
                          17, 1, 1, bytes.fromhex("0102030405060708090a0b0c0d0e0f10"), 0)
    child = subprocess.Popen([fixture_helper, scenario], stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        child.stdin.write(context + vectors["hello"])
        child.stdin.flush()
        ack = read_exact(child.stdout, 68)
        if ack[:4] != b"MTHA" or ack[8:56] != context[8:56] or struct.unpack_from("<I", ack, 56)[0] != child.pid:
            raise RuntimeError("pair ack did not bind the inherited context and child")
        expect_golden(child, "hello-ack", 0, 1)
        child.stdin.write(sequence(vectors["remember-off"], 2)); child.stdin.flush()
        expect_golden(child, "browser-grants", 1, 2)
        child.stdin.write(sequence(vectors["select-beta"], 3)); child.stdin.flush()
        if scenario == "failure":
            error = read_frame(child.stdout)
            if error[:4] != b"MTSP" or struct.unpack_from("<H", error, 6)[0] != 0x8005 or struct.unpack_from("<I", error, 20)[0] != 24:
                raise RuntimeError("failure did not emit a typed error")
            if b"\x06\x80" in error:
                raise RuntimeError("failed backend offered an artifact")
            child.stdin.write(sequence(vectors["shutdown"], 4))
        elif scenario == "cancel":
            expect_golden(child, "verify-metadata", 2, 3)
            expect_golden(child, "download", 2, 4)
            expect_golden(child, "progress", 2, 5)
            expect_golden(child, "verify-artifact", 2, 6)
            child.stdin.write(sequence(vectors["cancel"], 4)); child.stdin.flush()
            expect_golden(child, "cleaned", 2, 7)
            child.stdin.write(sequence(vectors["shutdown"], 5))
        else:
            expect_golden(child, "verify-metadata", 2, 3)
            expect_golden(child, "download", 2, 4)
            expect_golden(child, "progress", 2, 5)
            expect_golden(child, "verify-artifact", 2, 6)
            expect_golden(child, "pending-offer", 2, 7)
            child.stdin.write(sequence(vectors["failed"], 4))
            child.stdin.write(sequence(vectors["shutdown"], 5))
        child.stdin.flush()
        child.stdin.close()
        child.wait(timeout=5)
        errors = child.stderr.read()
        if child.returncode != 0 or errors:
            raise RuntimeError(f"{scenario} lifecycle did not retire cleanly: {child.returncode}")
    finally:
        if child.poll() is None:
            child.kill(); child.wait(timeout=2)
    print("PASS disposable Pipe V2 lifecycle", scenario)

for scenario in ("success", "failure", "cancel"):
    run_lifecycle(scenario)

for malformed_name in ("wrong-minor", "auth-short-length", "bad-mode", "auth-reserved", "auth-generation-zero"):
    clock = ctypes.windll.kernel32.GetTickCount64
    clock.restype = ctypes.c_ulonglong
    start = clock()
    context = struct.pack("<4sHHQQQII16sI", b"MTSC", 1, 60, start, start + 10000,
                          18, 1, 1, bytes.fromhex("1112131415161718191a1b1c1d1e1f20"), 0)
    malformed = sequence(vectors[malformed_name], 2)
    if malformed_name == "wrong-minor":
        malformed = malformed[:5] + bytes([1]) + malformed[6:]
    child = subprocess.Popen([fixture_helper, "success"], stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        response, errors = child.communicate(context + vectors["hello"] + malformed, timeout=5)
        if child.returncode == 0 or errors or len(response) != 68 + len(vectors["hello-ack"]):
            raise RuntimeError(f"malformed frame {malformed_name} was accepted or produced a later lifecycle frame")
    finally:
        if child.poll() is None:
            child.kill(); child.wait(timeout=2)
    print("PASS malformed inherited Pipe V2 frame", malformed_name)

# Address only a top-level window belonging to the test's own process.
if startup is None:
    raise SystemExit(0)
ui = ctypes.windll.user32
ui.GetDlgItem.argtypes = [wintypes.HWND, ctypes.c_int]
ui.GetDlgItem.restype = wintypes.HWND
ui.SendMessageTimeoutW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM,
                                   wintypes.UINT, wintypes.UINT, ctypes.POINTER(ctypes.c_size_t)]
ui.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
ui.EnumWindows.argtypes = [callback_type, wintypes.LPARAM]
ui.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]

with subprocess.Popen([startup]) as host:
    def close_error(window, unused):
        owner = wintypes.DWORD()
        ui.GetWindowThreadProcessId(window, ctypes.byref(owner))
        if owner.value != host.pid:
            return True
        status = ui.GetDlgItem(window, 102)
        message = ctypes.create_unicode_buffer(512)
        copied = ctypes.c_size_t()
        if status and ui.SendMessageTimeoutW(status, 13, len(message), ctypes.addressof(message),
                                             2, 500, ctypes.byref(copied)):
            if "Choose whether this device may be remembered" in message.value:
                # Startup is dormant until its own primary action (104) is clicked.
                ui.PostMessageW(window, 0x111, 104, ui.GetDlgItem(window, 104))
                return True
            if "Motchi could not connect" in message.value:
                return not ui.PostMessageW(window, 0x111, 107, ui.GetDlgItem(window, 107))  # Host's Exit action.
        return True
    check = callback_type(close_error)
    try:
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline and host.poll() is None:
            if not ui.EnumWindows(check, 0):
                break
            time.sleep(0.05)
        else:
            raise RuntimeError("Owned startup did not show the expected recoverable error")
        if host.wait(timeout=5) != 1:
            raise RuntimeError("Unexpected standalone abort outcome")
    finally:
        if host.poll() is None:
            host.kill()
            host.wait()
print("PASS standalone startup error 602 and Exit")
