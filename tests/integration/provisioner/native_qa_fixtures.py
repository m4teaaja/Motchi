"""Exercise only the freshly built unenrolled QA pair and its frozen wire fixtures."""
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import queue
import struct
import sys
import subprocess
import threading
import time

# Upper bound for every read or wait on a child: a stalled child fails the run instead of hanging it.
TIMEOUT = 5.0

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


class Pipe:
    """Reads one child pipe; every call carries a deadline so a stalled child cannot hang the run."""

    def __init__(self, stream):
        self._fd = stream.fileno()
        self._chunks = queue.Queue()
        self._buffer = bytearray()
        self._closed = False
        threading.Thread(target=self._pump, daemon=True).start()

    def _pump(self):
        while True:
            try:
                chunk = os.read(self._fd, 65536)
            except OSError:
                chunk = b""
            self._chunks.put(chunk)
            if not chunk:
                return

    def _next(self, deadline):
        if self._closed:
            return b""
        try:
            chunk = self._chunks.get(timeout=max(0.0, deadline - time.monotonic()))
        except queue.Empty:
            raise RuntimeError("fixture pipe read timed out")
        if not chunk:
            self._closed = True
        return chunk

    def read_exact(self, count):
        deadline = time.monotonic() + TIMEOUT
        while len(self._buffer) < count:
            chunk = self._next(deadline)
            if not chunk:
                raise RuntimeError("fixture pipe closed before the expected bytes")
            self._buffer.extend(chunk)
        data = bytes(self._buffer[:count])
        del self._buffer[:count]
        return data

    def read_to_eof(self):
        deadline = time.monotonic() + TIMEOUT
        while True:
            chunk = self._next(deadline)
            if not chunk:
                break
            self._buffer.extend(chunk)
        data = bytes(self._buffer)
        self._buffer.clear()
        return data


def make_context(nonce, ident):
    clock = ctypes.windll.kernel32.GetTickCount64
    clock.restype = ctypes.c_ulonglong
    start = clock()
    return struct.pack("<4sHHQQQII16sI", b"MTSC", 1, 60, start, start + 10000,
                       ident, 1, 1, nonce, 0)


def sequence(frame, number):
    return frame[:12] + struct.pack("<I", number) + frame[16:]


def send(child, data):
    child.stdin.write(data)
    child.stdin.flush()


def run_exchange(name, command, context, request, expected, success, close_stdin=True):
    """Run one exchange. Unless close_stdin is set, stdin stays open until the child has exited on its own,
    so a rejection cannot be credited to EOF."""
    child = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    out, errs = Pipe(child.stdout), Pipe(child.stderr)
    try:
        send(child, context + vectors["hello"] + request)
        if close_stdin:
            child.stdin.close()
        ack = b"MTHA" + struct.pack("<HH", 1, 68) + context[8:56] + struct.pack("<I", child.pid) + bytes(8)
        response = out.read_exact(len(ack) + len(vectors["hello-ack"]) + len(expected))
        try:
            child.wait(timeout=TIMEOUT)
        except subprocess.TimeoutExpired:
            raise RuntimeError(f"did not exit on its own within {TIMEOUT} s")
        rest = out.read_to_eof()
        errors = errs.read_to_eof()
    except RuntimeError as exc:
        raise RuntimeError(f"{name}: {exc}") from None
    finally:
        try:
            child.stdin.close()
        except OSError:
            pass
        if child.poll() is None:
            child.kill()
            child.wait(timeout=2)
    if response != ack + vectors["hello-ack"] + expected or rest or errors or (child.returncode == 0) != success:
        raise RuntimeError(name)
    print("PASS", name)


def read_frame(pipe):
    header = pipe.read_exact(24)
    size = struct.unpack_from("<I", header, 20)[0]
    if size > 96:
        raise RuntimeError("fixture announced an oversize payload")
    return header + pipe.read_exact(size)


def expect_golden(pipe, name, generation, sequence_number):
    actual = read_frame(pipe)
    expected = sequence(vectors[name], sequence_number)
    expected = expected[:16] + struct.pack("<I", generation) + expected[20:]
    if actual != expected:
        raise RuntimeError(f"Pipe V2 fixture diverged from golden {name}: {actual.hex()}")


def expect_download(pipe):
    for name, number in (("verify-metadata", 3), ("download", 4), ("progress", 5), ("verify-artifact", 6)):
        expect_golden(pipe, name, 2, number)


def run_lifecycle(scenario):
    context = make_context(bytes.fromhex("0102030405060708090a0b0c0d0e0f10"), 17)
    child = subprocess.Popen([fixture_helper, scenario], stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    out, errs = Pipe(child.stdout), Pipe(child.stderr)
    try:
        send(child, context + vectors["hello"])
        ack = out.read_exact(68)
        if ack[:4] != b"MTHA" or ack[8:56] != context[8:56] or struct.unpack_from("<I", ack, 56)[0] != child.pid:
            raise RuntimeError("pair ack did not bind the inherited context and child")
        expect_golden(out, "hello-ack", 0, 1)
        send(child, sequence(vectors["remember-off"], 2))
        expect_golden(out, "browser-grants", 1, 2)
        send(child, sequence(vectors["select-beta"], 3))
        if scenario == "failure":
            # Exact ERROR frame: the golden unavailable-602 payload at sequence 3, generation 2. No frame may follow it.
            expect_golden(out, "unavailable-602", 2, 3)
            send(child, sequence(vectors["shutdown"], 4))
        elif scenario == "cancel":
            expect_download(out)
            send(child, sequence(vectors["cancel"], 4))
            expect_golden(out, "cleaned", 2, 7)
            send(child, sequence(vectors["shutdown"], 5))
        else:
            expect_download(out)
            expect_golden(out, "pending-offer", 2, 7)
            # The offer's signed deadline is 5100 ms of system uptime, so this match proves wire bytes only,
            # not that the offer is still live when it is consumed.
            send(child, sequence(vectors["consume"], 4))
            expect_golden(out, "consumed", 2, 8)
            # Launch outcome after READY_CONSUMED. It reports failed (2): a started outcome needs Runtime V1 readiness.
            send(child, sequence(vectors["failed"], 5))
            send(child, sequence(vectors["shutdown"], 6))
        child.stdin.close()
        child.wait(timeout=TIMEOUT)
        rest = out.read_to_eof()
        errors = errs.read_to_eof()
        if child.returncode != 0 or errors or rest:
            raise RuntimeError(f"{scenario} lifecycle did not retire cleanly: {child.returncode}, trailing {rest.hex()}")
    finally:
        if child.poll() is None:
            child.kill()
            child.wait(timeout=2)
    print("PASS disposable Pipe V2 lifecycle", scenario)


for mode in ("remember-off", "remember-on", "remembered"):
    run_exchange(mode, [helper], make_context(os.urandom(16), 17), vectors[mode],
                 sequence(vectors["unavailable-602"], 2), True)
for invalid in ("bad-mode", "bad-remember", "remembered-flag-on", "auth-reserved", "wrong-minor",
                "auth-short-length", "auth-eof", "auth-oversize", "auth-generation-zero"):
    # Only auth-eof is meant to end on EOF; every other rejection must come from the frame bytes alone.
    run_exchange(invalid, [helper], make_context(os.urandom(16), 17), sequence(vectors[invalid], 2),
                 b"", False, close_stdin=(invalid == "auth-eof"))
run_exchange("shutdown", [helper], make_context(os.urandom(16), 17), sequence(vectors["shutdown"], 2), b"", True)
run_exchange("EOF", [helper], make_context(os.urandom(16), 17), b"", b"", False)

for scenario in ("success", "failure", "cancel"):
    run_lifecycle(scenario)

for malformed_name in ("wrong-minor", "auth-short-length", "bad-mode", "auth-reserved", "auth-generation-zero"):
    malformed = sequence(vectors[malformed_name], 2)
    if malformed_name == "wrong-minor":
        malformed = malformed[:5] + bytes([1]) + malformed[6:]
    # stdin stays open: the fixture must reject the frame after the exact handshake, not on EOF.
    run_exchange(malformed_name, [fixture_helper, "success"],
                 make_context(bytes.fromhex("1112131415161718191a1b1c1d1e1f20"), 18),
                 malformed, b"", False, close_stdin=False)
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
            # Matches the "could not connect" text only; the error code itself is not read, so 602 is not distinguished.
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
print("PASS standalone startup showed a recoverable 'could not connect' page and Exit closed it (error code not checked)")
