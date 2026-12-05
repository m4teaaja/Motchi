// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/host/desktop.h"

#include <algorithm>
#include <windowsx.h>

#include "motchi/core/utf8.h"

namespace motchi::host {
namespace {

struct NativePlatform final : DesktopPlatform {
    HWND foreground() noexcept override { return GetForegroundWindow(); }
    HWND captured() noexcept override { return GetCapture(); }
    void capture(HWND window) noexcept override { SetCapture(window); }
    void release() noexcept override { ReleaseCapture(); }
    HCURSOR cursor(HCURSOR value) noexcept override { return SetCursor(value); }
};

}  // namespace

DesktopPlatform& nativeDesktopPlatform() noexcept {
    static NativePlatform platform;
    return platform;
}

bool Desktop::event(UINT message, WPARAM wparam, LPARAM lparam) {
    motchi_rt_input_event event{};
    event.timestamp_ns = Clock::nanoseconds();
    if (GetKeyState(VK_SHIFT) < 0) event.modifiers |= MOTCHI_RT_MOD_SHIFT;
    if (GetKeyState(VK_CONTROL) < 0) event.modifiers |= MOTCHI_RT_MOD_CTRL;
    if (GetKeyState(VK_MENU) < 0) event.modifiers |= MOTCHI_RT_MOD_ALT;
    if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) event.modifiers |= MOTCHI_RT_MOD_SUPER;
    POINT position{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    bool hasPosition = false;
    switch (message) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        const auto bits = static_cast<uint32_t>(lparam);
        event.kind = MOTCHI_RT_INPUT_KEY;
        event.code = ((bits >> 16) & 0xffu) | ((bits & (1u << 24)) ? 0xe000u : 0u);
        event.value = (bits & (1u << 31)) ? 0 : (bits & (1u << 30)) ? 2 : 1;
        // Keep the native close shortcut. Repeats and breaks still go through
        // the ledger in case the key was already held when Alt was pressed.
        if (wparam == VK_F4 && event.value == 1 && (event.modifiers & MOTCHI_RT_MOD_ALT)) {
            session.supersede(event);
            return false;
        }
        break;
    }
    case WM_CHAR: case WM_UNICHAR: {
        const auto cp = static_cast<uint32_t>(wparam);
        if (message == WM_CHAR && cp >= 0xd800 && cp <= 0xdbff) {
            surrogate = static_cast<uint16_t>(cp);
            return false;
        }
        event.kind = MOTCHI_RT_INPUT_TEXT;
        event.code = cp;
        if (message == WM_CHAR && cp >= 0xdc00 && cp <= 0xdfff && surrogate)
            event.code = 0x10000u + ((static_cast<uint32_t>(surrogate) - 0xd800u) << 10) + (cp - 0xdc00u);
        surrogate = 0;
        if (!motchi::utf::isValidScalar(event.code) || !event.code) return false;
        break;
    }
    case WM_MOUSEMOVE:
        event.kind = MOTCHI_RT_INPUT_MOUSE_MOVE;
        hasPosition = true;
        break;
    case WM_NCLBUTTONDOWN: case WM_NCLBUTTONUP: case WM_NCRBUTTONDOWN: case WM_NCRBUTTONUP:
    case WM_NCMBUTTONDOWN: case WM_NCMBUTTONUP: case WM_NCXBUTTONDOWN: case WM_NCXBUTTONUP:
    case WM_NCLBUTTONDBLCLK: case WM_NCRBUTTONDBLCLK: case WM_NCMBUTTONDBLCLK: case WM_NCXBUTTONDBLCLK: {
        // Non-client buttons are not client input, but a release still closes its make.
        // A make is passed to the system and supersedes its slot; a release is matched.
        event.kind = MOTCHI_RT_INPUT_MOUSE_BUTTON;
        if (message == WM_NCLBUTTONDOWN || message == WM_NCLBUTTONUP || message == WM_NCLBUTTONDBLCLK) event.code = 1;
        else if (message == WM_NCRBUTTONDOWN || message == WM_NCRBUTTONUP || message == WM_NCRBUTTONDBLCLK) event.code = 2;
        else if (message == WM_NCMBUTTONDOWN || message == WM_NCMBUTTONUP || message == WM_NCMBUTTONDBLCLK) event.code = 3;
        else event.code = GET_XBUTTON_WPARAM(wparam) == XBUTTON1 ? 4u : 5u;
        const bool up = message == WM_NCLBUTTONUP || message == WM_NCRBUTTONUP ||
                        message == WM_NCMBUTTONUP || message == WM_NCXBUTTONUP;
        event.value = up ? 0 : 1;
        if (!up) {
            session.supersede(event);
            return false;
        }
        // Non-client messages carry screen coordinates.
        hasPosition = ScreenToClient(window, &position) != FALSE;
        break;
    }
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
        event.kind = MOTCHI_RT_INPUT_WHEEL;
        event.code = message == WM_MOUSEHWHEEL ? 1u : 0u;
        event.value = GET_WHEEL_DELTA_WPARAM(wparam);
        if (!ScreenToClient(window, &position)) return false;
        hasPosition = true;
        break;
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_XBUTTONDOWN: case WM_XBUTTONUP:
        event.kind = MOTCHI_RT_INPUT_MOUSE_BUTTON;
        if (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP) event.code = 1;
        else if (message == WM_RBUTTONDOWN || message == WM_RBUTTONUP) event.code = 2;
        else if (message == WM_MBUTTONDOWN || message == WM_MBUTTONUP) event.code = 3;
        else event.code = GET_XBUTTON_WPARAM(wparam) == XBUTTON1 ? 4u : 5u;
        event.value = message == WM_LBUTTONUP || message == WM_RBUTTONUP ||
                      message == WM_MBUTTONUP || message == WM_XBUTTONUP ? 0 : 1;
        hasPosition = true;
        break;
    default:
        return false;
    }
    if (hasPosition) {
        RECT rect{};
        if (GetClientRect(window, &rect) && rect.right > 0 && rect.bottom > 0) {
            event.x = std::clamp(static_cast<float>(position.x) / static_cast<float>(rect.right), 0.0f, 1.0f);
            event.y = std::clamp(static_cast<float>(position.y) / static_cast<float>(rect.bottom), 0.0f, 1.0f);
        } else if (event.kind != MOTCHI_RT_INPUT_MOUSE_BUTTON || event.value != 0) {
            // The host passes this make to the system, so it must supersede any stale slot.
            session.supersede(event);
            return false;
        }
    }
    return session.input(event) != MOTCHI_RT_DISPOSITION_PASS;
}

LRESULT CALLBACK Desktop::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        auto* desktop = static_cast<Desktop*>(creation->lpCreateParams);
        desktop->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(desktop));
        return TRUE;
    }
    auto* desktop = reinterpret_cast<Desktop*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!desktop) return DefWindowProcW(window, message, wparam, lparam);
    switch (message) {
    case WM_CLOSE:
        desktop->session.close();
        if (desktop->window) desktop->wakeDispatch();
        return 0;
    case WM_DESTROY:
        PostQuitMessage(desktop->session.result() == MOTCHI_RT_OK ? 0 : 1);
        return 0;
    case WM_NCDESTROY:
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        desktop->window = nullptr;
        break;
    case WM_TIMER:
        if (wparam == kHostTimer) desktop->tick();
        return 0;
    case kHostWake:
        desktop->tick();
        return 0;
    case WM_ACTIVATE: case WM_WINDOWPOSCHANGED: case WM_SHOWWINDOW:
        desktop->surfacePending = true;
        desktop->wakeDispatch();
        break;
    case WM_DPICHANGED: {
        const auto& rect = *reinterpret_cast<const RECT*>(lparam);
        SetWindowPos(window, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        desktop->surface();
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (desktop->cursorLease && reinterpret_cast<HWND>(lparam) != window) {
            desktop->surrogate = 0;
            desktop->session.cancel();
            desktop->wakeDispatch();
        }
        return 0;
    case WM_CANCELMODE:
        desktop->surrogate = 0;
        desktop->session.cancel();
        desktop->wakeDispatch();
        break;
    case WM_SETCURSOR:
        if (desktop->cursorLease && LOWORD(lparam) == HTCLIENT) {
            desktop->platform.cursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        if (dc) {
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(220, 220, 226));
            RECT bounds{};
            GetClientRect(window, &bounds);
            DrawTextW(dc, L"Right Shift opens ClickGUI", -1, &bounds, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        EndPaint(window, &paint);
        return 0;
    }
    case WM_UNICHAR:
        if (wparam == UNICODE_NOCHAR) return TRUE;
        break;
    default:
        break;
    }
    if (desktop->event(message, wparam, lparam))
        return message == WM_XBUTTONDOWN || message == WM_XBUTTONUP || message == WM_NCXBUTTONDOWN ||
               message == WM_NCXBUTTONUP || message == WM_NCXBUTTONDBLCLK ? TRUE : 0;
    return DefWindowProcW(window, message, wparam, lparam);
}

}  // namespace motchi::host
