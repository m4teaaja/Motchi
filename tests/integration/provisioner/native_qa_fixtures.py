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

if len(sys.argv) != 3:
    raise SystemExit("usage: native_qa_fixtures.py <fresh-helper.exe> <fresh-startup.exe|--helper-only>")
helper = Path(sys.argv[1]).resolve(strict=True)
helper_only = sys.argv[2] == "--helper-only"
startup = None if helper_only else Path(sys.argv[2]).resolve(strict=True)
root = Path(__file__).resolve().parents[3]
vectors = {v["name"]: bytes.fromhex(v["wire"]) for v in json.loads(
    (root / "contracts/startup/fixtures/pipe-v2/frames.json").read_text())}


def sequence(frame, number):
    return frame[:12] + struct.pack("<I", number) + frame[16:]


def pair_context(lifetime_ms=10000):
    clock = ctypes.windll.kernel32.GetTickCount64
    clock.restype = ctypes.c_ulonglong
    start = clock()
    context = struct.pack("<4sHHQQQII16sI", b"MTSC", 1, 60, start, start + lifetime_ms,
                          17, 1, 1, os.urandom(16), 0)
    return bytearray(context), start


def exchange(name, request, expected, success, context=None, malformed_context=False):
    if context is None:
        context, _ = pair_context()
    with subprocess.Popen([helper], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
        try:
            response, errors = child.communicate(bytes(context) + vectors["hello"] + request, timeout=5)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()
            raise
        if malformed_context and (response.startswith(b"MTHA") or child.returncode in (None, 0)):
            raise RuntimeError(f"{name}: malformed pair context received an MTHA acknowledgement or exited successfully")
        ack = b"" if malformed_context else (
            b"MTHA" + struct.pack("<HH", 1, 68) + bytes(context[8:56]) +
            struct.pack("<I", child.pid) + bytes(8))
        expected_response = b"" if malformed_context else ack + vectors["hello-ack"] + expected
        if response != expected_response or errors or (child.returncode == 0) != success:
            raise RuntimeError(name)
    print("PASS", name)


for mode in ("remember-off", "remember-on", "remembered"):
    exchange(mode, vectors[mode], sequence(vectors["unavailable-602"], 2), True)

# The helper offers lifecycle generation 1 after HELLO, then consumes the
# DEVICE_AUTH frame. Hold back the frame until the pair deadline has
# passed. The helper must retire the generation before attempting the payload
# read, so it exits while the client has sent only the 24-byte frame header.
context, start = pair_context(lifetime_ms=3000)
deadline = struct.unpack_from("<Q", context, 16)[0]
with subprocess.Popen([helper], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                      stderr=subprocess.PIPE) as child:
    try:
        child.stdin.write(bytes(context) + vectors["hello"])
        child.stdin.flush()
        response = child.stdout.read(68 + len(vectors["hello-ack"]))
        ack = (b"MTHA" + struct.pack("<HH", 1, 68) + bytes(context[8:56]) +
               struct.pack("<I", child.pid) + bytes(8))
        if response != ack + vectors["hello-ack"]:
            raise RuntimeError("expiry composition: HELLO handshake did not complete")
        auth_header = sequence(vectors["remember-off"], 2)[:24]
        while ctypes.windll.kernel32.GetTickCount64() < deadline:
            time.sleep(0.01)
        child.stdin.write(auth_header)
        child.stdin.flush()
        if child.wait(timeout=2) != 1:
            raise RuntimeError("expiry composition: helper did not reject before reading DEVICE_AUTH payload")
        if child.stdout.read() or child.stderr.read():
            raise RuntimeError("expiry composition: helper emitted bytes after expired consume")
    finally:
        if child.poll() is None:
            child.kill()
            child.wait()
print("PASS lifecycle composed with expired DEVICE_AUTH before payload access")

for invalid in ("bad-mode", "bad-remember", "remembered-flag-on", "auth-reserved", "wrong-minor",
                "auth-short-length", "auth-eof", "auth-oversize", "auth-generation-zero"):
    exchange(invalid, sequence(vectors[invalid], 2), b"", False)

# The 60-byte MTSC context is a local native-process handshake, not a Pipe V2
# frame. Mutate one field per case, except expiry, which moves both timestamps
# into the past while preserving start < deadline; require rejection before ACK.
context_cases = []
for name, offset, fmt, value in (
        ("magic", 0, "<4s", b"NOPE"),
        ("version", 4, "<H", 2),
        ("declared-size", 6, "<H", 59),
        ("host-start-zero", 8, "<Q", 0),
        ("pair-id-zero", 24, "<Q", 0),
        ("generation-zero", 32, "<I", 0),
        ("profile-zero", 36, "<I", 0),
        ("reserved-nonzero", 56, "<I", 1)):
    context, _ = pair_context()
    struct.pack_into(fmt, context, offset, value)
    context_cases.append((f"context-{name}", context))

context, start = pair_context()
if start <= 10000:
    raise RuntimeError("Cannot form an independently expired pair context with a valid nonzero start on this host")
struct.pack_into("<Q", context, 8, start - 10000)
struct.pack_into("<Q", context, 16, start - 5000)
context_cases.append(("context-expired-deadline", context))
context, start = pair_context()
struct.pack_into("<Q", context, 16, start + 120001)
context_cases.append(("context-deadline-over-120s", context))
context, _ = pair_context()
context[40:56] = bytes(16)
context_cases.append(("context-zero-pair-nonce", context))

for name, context in context_cases:
    exchange(name, b"", b"", False, context=context, malformed_context=True)

exchange("shutdown", sequence(vectors["shutdown"], 2), b"", True)
exchange("EOF", b"", b"", False)

if helper_only:
    raise SystemExit(0)
assert startup is not None

# Address only a top-level window belonging to the test's own process.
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
    continue_clicked = [False]
    error_before_continue = [False]
    exit_sent = [False]

    def close_error(window, unused):
        owner = wintypes.DWORD()
        ui.GetWindowThreadProcessId(window, ctypes.byref(owner))
        if owner.value != host.pid:
            return True
        title = ctypes.create_unicode_buffer(128)
        if not ui.GetWindowTextW(window, title, len(title)) or title.value != "Motchi startup":
            return True
        status = ui.GetDlgItem(window, 102)
        message = ctypes.create_unicode_buffer(512)
        copied = ctypes.c_size_t()
        if status and ui.SendMessageTimeoutW(status, 13, len(message), ctypes.addressof(message),
                                             2, 500, ctypes.byref(copied)):
            if "Motchi could not connect" in message.value:
                if not continue_clicked[0]:
                    error_before_continue[0] = True
                    return False
                exit_button = ui.GetDlgItem(window, 107)
                exit_label = ctypes.create_unicode_buffer(128)
                if exit_button and ui.IsWindowVisible(exit_button) and \
                        ui.GetWindowTextW(exit_button, exit_label, len(exit_label)) and exit_label.value == "Exit":
                    exit_sent[0] = bool(ui.PostMessageW(window, 0x111, 107, exit_button))
                    return not exit_sent[0]
        if not continue_clicked[0]:
            button = ui.GetDlgItem(window, 104)  # Host's initial Continue securely action.
            label = ctypes.create_unicode_buffer(128)
            if button and ui.IsWindowVisible(button) and ui.GetWindowTextW(button, label, len(label)) and \
                    label.value == "Continue securely":
                if ui.SendMessageTimeoutW(button, 0x00F5, 0, 0, 2, 500, ctypes.byref(copied)):
                    continue_clicked[0] = True
        return True
    check = callback_type(close_error)
    try:
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline and host.poll() is None:
            if not ui.EnumWindows(check, 0):
                if error_before_continue[0]:
                    raise RuntimeError("Startup showed the expected error before Continue securely was confirmed")
                if exit_sent[0]:
                    break
                break
            time.sleep(0.05)
        else:
            if not continue_clicked[0]:
                raise RuntimeError("Owned startup did not confirm the Continue securely action")
            raise RuntimeError("Owned startup did not show the expected recoverable error")
        if not continue_clicked[0]:
            raise RuntimeError("Startup Exit flow was reached without a confirmed Continue securely action")
        if not exit_sent[0]:
            raise RuntimeError("Expected error-602 window did not accept its owned Exit action")
        if host.wait(timeout=5) != 1:
            raise RuntimeError("Unexpected standalone abort outcome")
    finally:
        if host.poll() is None:
            host.kill()
            host.wait()
print("PASS standalone startup error 602 and Exit")
