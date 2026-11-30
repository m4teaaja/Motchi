// Provenance: reference A native/src/overlay/overlay_window.cpp (SHA-256 11f6eac78d2a5658132aeae2015326f75eada93ab820d292338e1bb59c3de60a),
// adapted (S02): see overlay_window.h. Kept from A: class registration, the click-through and no-activate
// extended styles, layered alpha 255 over DirectComposition, hit-test transparency, the tracking hooks
// (location changes and destruction of the target's process), and the change flag.
// Changed: owner = target and no WS_EX_TOPMOST; WM_CLOSE ignored; WM_WINDOWPOSCHANGING keeps an intentionally
// hidden window hidden when its owner is restored; per-thread hook routing instead of a process global; the
// system-wide foreground/minimize hook is removed (focus/minimize are host-driven, and the hook woke the idle
// render thread on unrelated applications' focus changes).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/overlay/overlay_window.h"

#include "motchi/core/log.h"

namespace motchi::overlay {
namespace {

constexpr wchar_t kClassName[] = L"MotchiOverlayWindow";

// WinEvent callbacks carry no user data. Out-of-context hooks are delivered on the thread that installed
// them, and each overlay owns exactly one render thread, so a thread-local route is instance-scoped.
thread_local OverlayWindow* t_tracked = nullptr;

HMODULE selfModule() {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&selfModule), &m);
    return m;
}

}  // namespace

bool OverlayWindow::create(HWND target, log::Log* log) {
    destroy();
    log_ = log;
    if (!target || !IsWindow(target)) {
        if (log_) log_->error(MOTCHI_RT_STAGE_INITIALIZE, MOTCHI_RT_E_SURFACE_MISMATCH, "target is not a window");
        return false;
    }
    target_ = target;
    GetWindowThreadProcessId(target, &targetPid_);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = &OverlayWindow::wndProc;
    wc.hInstance = selfModule();
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);  // fails harmlessly if already registered

    // Owned by the target: an owned window is never chosen as a process main window, always stays above its
    // owner and is hidden with it on minimize. Tool window: no taskbar button, no Alt+Tab entry.
    const DWORD ex = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_NOACTIVATE;
    hwnd_ = CreateWindowExW(ex, kClassName, L"Motchi Overlay", WS_POPUP, 0, 0, 8, 8, target, nullptr, wc.hInstance,
                            this);
    if (!hwnd_) {
        if (log_) {
            log::Context c;
            c.text("overlay window creation failed: ").number(GetLastError());
            log_->error(MOTCHI_RT_STAGE_INITIALIZE, MOTCHI_RT_E_INTERNAL, c.view());
        }
        target_ = nullptr;
        return false;
    }
    // Layered + transparent = genuinely click-through across threads; alpha 255 keeps DComp content intact.
    SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
    changed_ = true;
    lost_ = false;
    targetGone_ = false;
    return true;
}

void OverlayWindow::destroy() {
    setTracking(false);
    if (hwnd_) {
        destroying_ = true;
        if (!lost_) DestroyWindow(hwnd_);
        destroying_ = false;
        hwnd_ = nullptr;
    }
    shown_ = false;
    wantShown_ = false;
    target_ = nullptr;
}

bool OverlayWindow::targetAlive() const { return target_ && !targetGone_ && IsWindow(target_) != FALSE; }

bool OverlayWindow::clientOrigin(POINT& out) const {
    if (!targetAlive()) return false;
    POINT tl{0, 0};
    if (!ClientToScreen(target_, &tl)) return false;
    out = tl;
    return true;
}

bool OverlayWindow::setTracking(bool on) {
    if (on) {
        if (hooks_[0] && hooks_[1]) {
            t_tracked = this;  // re-arm the route after a prior disable whose OS deregistration failed
            return true;
        }
        // Only the target's own process is tracked, and only for the two facts the overlay needs while it is
        // visible: the target moving (re-place the overlay) and the target being destroyed without a prior
        // stop (a host contract breach). Focus and minimize are host-driven: the host publishes them in the
        // Runtime V1 surface snapshot, and the owned window is hidden/restored automatically with its owner.
        // There is deliberately no system-wide foreground/minimize hook: subscribing to it would wake the
        // idle render thread on every unrelated application's focus change, violating the low-idle-overhead
        // requirement (OD-09) without providing any behaviour the host snapshot does not already drive.
        //
        // Install only the hooks that are missing, so a partial registration (one hook failed) is retried
        // without overwriting — and leaking — the handle that did succeed.
        if (!hooks_[0])
            hooks_[0] = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
                                        &OverlayWindow::winEvent, targetPid_, 0, WINEVENT_OUTOFCONTEXT);
        if (!hooks_[1])
            hooks_[1] = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY, nullptr, &OverlayWindow::winEvent,
                                        targetPid_, 0, WINEVENT_OUTOFCONTEXT);
        if (tracking()) t_tracked = this;
        changed_ = true;
        return tracking();
    } else {
        // Clear the callback route before asking Windows to deregister either handle. A failed OS removal
        // retains the handle for a later retry; callbacks delivered during that retry see no live owner.
        if (t_tracked == this) t_tracked = nullptr;
        bool removed = true;
        for (HWINEVENTHOOK& hook : hooks_) {
            if (!hook) continue;
            if (UnhookWinEvent(hook)) hook = nullptr;
            else removed = false;
        }
        return removed && !tracking();
    }
}

bool OverlayWindow::trackedForTest() const { return t_tracked == this; }

bool OverlayWindow::takeTargetChanged() {
    const bool c = changed_;
    changed_ = false;
    return c;
}

void CALLBACK OverlayWindow::winEvent(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG, DWORD, DWORD) {
    OverlayWindow* self = t_tracked;
    if (!self) return;
    if (event == EVENT_OBJECT_LOCATIONCHANGE || event == EVENT_OBJECT_DESTROY) {
        if (hwnd == self->target_ && idObject == OBJID_WINDOW) {
            self->changed_ = true;
            // The event can arrive while the target is still inside its destruction (IsWindow still true).
            if (event == EVENT_OBJECT_DESTROY) self->targetGone_ = true;
        }
    }
}

void OverlayWindow::place(const RECT& r) {
    if (!hwnd_ || lost_) return;
    const bool same = shown_ && EqualRect(&r, &placed_);
    if (same) return;
    wantShown_ = true;
    // No Z-order change: an owned window is kept above its owner by the window manager.
    SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER | SWP_NOZORDER);
    placed_ = r;
    shown_ = true;
}

void OverlayWindow::hide() {
    wantShown_ = false;
    if (!hwnd_ || !shown_ || lost_) {
        shown_ = false;
        return;
    }
    ShowWindow(hwnd_, SW_HIDE);
    shown_ = false;
}

LRESULT OverlayWindow::handle(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NCHITTEST: return HTTRANSPARENT;
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_CLOSE:
            // External close (e.g. Process.CloseMainWindow, SC_CLOSE) must not destroy a window the renderer
            // still presents to. Only the overlay's own stop destroys it.
            ++closeIgnored_;
            return 0;
        case WM_WINDOWPOSCHANGING: {
            // The owner's restore re-shows owned popups the system hid; keep an intentionally hidden overlay
            // hidden until the overlay itself places it again.
            auto* wpos = reinterpret_cast<WINDOWPOS*>(lp);
            if (!wantShown_ && (wpos->flags & SWP_SHOWWINDOW)) {
                wpos->flags &= ~SWP_SHOWWINDOW;
                ++showsSuppressed_;
            }
            break;
        }
        case WM_SHOWWINDOW:
            if (wp && !wantShown_ && (lp == SW_PARENTOPENING)) {
                ++showsSuppressed_;
                return 0;
            }
            break;
        case WM_DISPLAYCHANGE:
        case WM_DPICHANGED: changed_ = true; return 0;
        case WM_DESTROY:
            if (!destroying_) {
                lost_ = true;
                shown_ = false;
                wantShown_ = false;
            }
            break;
        default: break;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

LRESULT CALLBACK OverlayWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        auto* self = static_cast<OverlayWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self) self->hwnd_ = hwnd;
    }
    auto* self = reinterpret_cast<OverlayWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    return self->handle(msg, wp, lp);
}

}  // namespace motchi::overlay
