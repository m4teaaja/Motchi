"""Exercise only the freshly built unenrolled QA pair and its frozen wire fixtures."""
import ctypes
from ctypes import wintypes
import json
import msvcrt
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
    start = tick_ms()
    context = struct.pack("<4sHHQQQII16sI", b"MTSC", 1, 60, start, start + lifetime_ms,
                          17, 1, 1, os.urandom(16), 0)
    return bytearray(context), start


_kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
_kernel32.GetTickCount64.restype = ctypes.c_ulonglong
_peek_named_pipe = _kernel32.PeekNamedPipe
_peek_named_pipe.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
                             ctypes.c_void_p, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p]
_peek_named_pipe.restype = wintypes.BOOL


def tick_ms():
    return _kernel32.GetTickCount64()


def read_pipe_exact_before(stream, size, timeout_seconds):
    deadline = time.monotonic() + timeout_seconds
    handle = wintypes.HANDLE(msvcrt.get_osfhandle(stream.fileno()))
    result = bytearray()
    while len(result) < size:
        available = wintypes.DWORD()
        if not _peek_named_pipe(handle, None, 0, None, ctypes.byref(available), None):
            raise RuntimeError("helper stdout closed before bounded handshake completed")
        if available.value:
            chunk = os.read(stream.fileno(), min(size - len(result), available.value))
            if not chunk:
                raise RuntimeError("helper stdout reached EOF during bounded handshake")
            result.extend(chunk)
        elif time.monotonic() >= deadline:
            raise TimeoutError("helper handshake exceeded its bounded read deadline")
        else:
            time.sleep(0.005)
    return bytes(result)


def wait_until_tick(child, target, label, timeout_seconds=8):
    deadline = time.monotonic() + timeout_seconds
    while tick_ms() < target:
        if child.poll() is not None:
            raise RuntimeError(f"{label}: helper exited early with code {child.returncode}")
        if time.monotonic() >= deadline:
            raise TimeoutError(f"{label}: host tick wait exceeded its bound")
        time.sleep(0.005)
    if child.poll() is not None:
        raise RuntimeError(f"{label}: helper exited before the required observation with code {child.returncode}")


def wait_expired(child, expected_code, label):
    try:
        result = child.wait(timeout=2)
    except subprocess.TimeoutExpired as error:
        raise TimeoutError(f"{label}: helper did not exit at its lifecycle deadline") from error
    if result != expected_code:
        raise RuntimeError(f"{label}: expected expiry result {expected_code}, got {result}")


def assert_pipe_closed_after_expiry(child, payload, label):
    try:
        child.stdin.write(payload)
        child.stdin.flush()
    except (BrokenPipeError, OSError):
        return
    raise RuntimeError(f"{label}: helper remained writable after expiry")


def close_child_streams(child):
    for stream in (child.stdin, child.stdout, child.stderr):
        try:
            stream.close()
        except (OSError, ValueError):
            pass


def start_helper_session(lifetime_ms, label):
    context, _ = pair_context(lifetime_ms=lifetime_ms)
    deadline = struct.unpack_from("<Q", context, 16)[0]
    child = subprocess.Popen([helper], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE)
    try:
        child.stdin.write(bytes(context) + vectors["hello"])
        child.stdin.flush()
        response = read_pipe_exact_before(child.stdout, 68 + len(vectors["hello-ack"]), 5)
        ack = (b"MTHA" + struct.pack("<HH", 1, 68) + bytes(context[8:56]) +
               struct.pack("<I", child.pid) + bytes(8))
        if response != ack + vectors["hello-ack"]:
            raise RuntimeError(f"{label}: HELLO handshake bytes differed")
        return child, deadline
    except BaseException:
        if child.poll() is None:
            child.kill()
        child.wait()
        close_child_streams(child)
        raise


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

# A delayed HELLO body must expire before HELLO_ACK can be published. This
# catches the old ordering where ACK was written before offer validation.
context, _ = pair_context(lifetime_ms=3000)
hello_deadline = struct.unpack_from("<Q", context, 16)[0]
child = subprocess.Popen([helper], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE)
try:
    child.stdin.write(bytes(context) + vectors["hello"][:24])
    child.stdin.flush()
    pair_ack = read_pipe_exact_before(child.stdout, 68, 5)
    expected_pair_ack = (b"MTHA" + struct.pack("<HH", 1, 68) + bytes(context[8:56]) +
                         struct.pack("<I", child.pid) + bytes(8))
    if pair_ack != expected_pair_ack:
        raise RuntimeError("HELLO_ACK ordering: local pair acknowledgment differed")
    wait_until_tick(child, hello_deadline - 300, "HELLO_ACK ordering pre-deadline")
    wait_expired(child, 5, "HELLO_ACK ordering")
    assert_pipe_closed_after_expiry(child, vectors["hello"][24:], "HELLO_ACK ordering")
    if child.stdout.read() or child.stderr.read():
        raise RuntimeError("HELLO_ACK ordering: response was emitted after offer expiry")
finally:
    if child.poll() is None:
        child.kill()
    child.wait()
    close_child_streams(child)
print("PASS HELLO offer deadline precedes HELLO_ACK")

# The helper must remain alive while waiting for DEVICE_AUTH, then retire the
# offered generation at expiry when the header has not arrived.
child, deadline = start_helper_session(3000, "header timeout")
try:
    wait_until_tick(child, deadline - 300, "header timeout pre-deadline")
    wait_expired(child, 5, "header timeout")
    assert_pipe_closed_after_expiry(child, sequence(vectors["remember-off"], 2)[:24],
                                    "header timeout")
    if child.stdout.read() or child.stderr.read():
        raise RuntimeError("header timeout: helper emitted a response after expiry")
finally:
    if child.poll() is None:
        child.kill()
    child.wait()
    close_child_streams(child)
print("PASS lifecycle header wait remains live then expires")

# Send a valid header before expiry and withhold the payload. The distinct
# payload-expiry result proves the header was consumed and the bounded body
# reader, rather than an early protocol failure, reached the deadline.
child, deadline = start_helper_session(3000, "payload timeout")
try:
    child.stdin.write(sequence(vectors["remember-off"], 2)[:24])
    child.stdin.flush()
    wait_until_tick(child, deadline - 300, "payload timeout pre-deadline")
    wait_expired(child, 6, "payload timeout")
    assert_pipe_closed_after_expiry(child, sequence(vectors["remember-off"], 2)[24:],
                                    "payload timeout")
    if child.stdout.read() or child.stderr.read():
        raise RuntimeError("payload timeout: helper emitted a response before reading the body")
finally:
    if child.poll() is None:
        child.kill()
    child.wait()
    close_child_streams(child)
print("PASS lifecycle body wait expires without consuming a late payload")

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
