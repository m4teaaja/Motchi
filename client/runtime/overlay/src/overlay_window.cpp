// Provenance: reference A native/src/overlay/overlay_window.cpp (SHA-256 11f6eac78d2a5658132aeae2015326f75eada93ab820d292338e1bb59c3de60a),
// adapted (S02): see overlay_window.h. Kept from A: class registration, the click-through and no-activate
// extended styles, layered alpha 255 over DirectComposition, hit-test transparency, and target-process tracking
// (location changes and destruction).
// Changed: owner = target and no WS_EX_TOPMOST; WM_CLOSE ignored; WM_WINDOWPOSCHANGING keeps an intentionally
// hidden window hidden when its owner is restored; per-thread hook routing instead of a process global.
// The system-wide foreground/minimize WinEvent hook is deliberately absent: focus/minimize are host facts and
// that hook caused unrelated applications to wake the idle render thread.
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
    const detail::WinEventApi& api = eventApi_ ? *eventApi_ : detail::WinEventApi{};
    if (on) {
        if (hooks_[0] && hooks_[1]) {
            t_tracked = this;
            return true;
        }
        // The host publishes focus/minimize in Runtime V1, and an owned overlay window follows its owner.
        // Subscribe only to the target process for the two events not otherwise covered by host snapshots.
        // A system-wide foreground hook wakes this render thread for unrelated application focus changes.
        if (!hooks_[0])
            hooks_[0] = api.registerHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
                                         &OverlayWindow::winEvent, targetPid_, 0, WINEVENT_OUTOFCONTEXT);
        // Target destruction without a prior stop must be noticed promptly (host contract breach).
        if (!hooks_[1])
            hooks_[1] = api.registerHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY, nullptr, &OverlayWindow::winEvent,
                                         targetPid_, 0, WINEVENT_OUTOFCONTEXT);
        const bool complete = hooks_[0] && hooks_[1];
        // Never expose a partial subscription: if either event is unavailable, its sibling must not route
        // callbacks into this instance as if tracking were complete. Later updates retry the missing slot.
        if (complete) t_tracked = this;
        else if (t_tracked == this) t_tracked = nullptr;
        changed_ = true;
        if (!complete && log_) {
            log::Context c;
            c.text("WinEvent registration incomplete (location=").text(hooks_[0] ? "installed" : "missing")
                .text(", destroy=").text(hooks_[1] ? "installed" : "missing").text("); retrying");
            log_->warnEvery("overlay.winevent.register", 1.0, MOTCHI_RT_STAGE_FRAME, MOTCHI_RT_E_INTERNAL, c.view());
        }
        return complete;
    } else {
        // Clear the callback route before deregistration; retain any failed handle so a later stop can retry.
        if (t_tracked == this) t_tracked = nullptr;
        bool removed = true;
        constexpr const char* names[] = {"location", "destroy"};
        for (size_t i = 0; i < std::size(hooks_); ++i) {
            HWINEVENTHOOK& hook = hooks_[i];
            if (!hook) continue;
            if (api.unregisterHook(hook)) {
                hook = nullptr;
            } else {
                removed = false;
                if (log_) {
                    log::Context c;
                    c.text("WinEvent deregistration failed; ").text(names[i]).text(" hook retained for retry");
                    log_->warnEvery("overlay.winevent.unregister", 1.0, MOTCHI_RT_STAGE_FRAME, MOTCHI_RT_E_INTERNAL,
                                    c.view());
                }
            }
        }
        return removed && !tracking();
    }
}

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
        return;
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
