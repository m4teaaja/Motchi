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
    raise SystemExit("usage: native_qa_fixtures.py <fresh-helper.exe> <fresh-startup.exe>")
helper = Path(sys.argv[1]).resolve(strict=True)
startup = Path(sys.argv[2]).resolve(strict=True)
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
