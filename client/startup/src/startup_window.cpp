#include "motchi/startup/window.h"

#include <algorithm>
#include <new>
#include <string>
#include <string_view>

#include <commctrl.h>

namespace motchi::startup {
namespace {
constexpr wchar_t kClassName[] = L"Motchi.Startup.Window.V1";
constexpr int kChannelLabel = 100;
constexpr int kChannel = 101;
constexpr int kStatus = 102;
constexpr int kProgress = 103;
constexpr int kPrimary = 104;
constexpr int kRetry = 105;
constexpr int kContinue = 106;
constexpr int kExit = 107;
constexpr int kHeading = 108;
constexpr int kRemember = 109;
constexpr int kRemembered = 110;
constexpr DWORD kWindowStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
constexpr DWORD kWindowExStyle = WS_EX_APPWINDOW | WS_EX_CONTROLPARENT;
constexpr int kClientWidth = 400;
constexpr int kClientHeight = 420;
constexpr UINT kRefresh = WM_APP + 0x281;
constexpr UINT kProviderEventMessage = WM_APP + 0x282;
constexpr UINT_PTR kDeadlineTimer = 1;
struct WindowState final {
    StartupController* controller = nullptr;
    std::shared_ptr<StartupEventQueue> events;
    View lastView = View::Dormant;
    uint32_t selectionGeneration = 0;
    std::array<uint8_t, MOTCHI_STARTUP_MAX_CHANNELS> channels{};
    HFONT font = nullptr;
};

void setStatus(HWND window, const wchar_t* value) {
    HWND status = GetDlgItem(window, kStatus);
    wchar_t previous[256]{};
    GetWindowTextW(status, previous, static_cast<int>(std::size(previous)));
    if (std::wstring_view(previous) == value) return;
    SetWindowTextW(status, value);
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status, OBJID_CLIENT, CHILDID_SELF);
}

const wchar_t* errorMessage(uint16_t code) noexcept {
    switch (code) {
        case MOTCHI_STARTUP_ERR_AUTHENTICATION_FAILED:
            return L"Discord sign-in or device authorization failed.";
        case MOTCHI_STARTUP_ERR_SESSION_EXPIRED:
            return L"Discord authorization expired. Startup will clean up before fresh sign-in.";
        case MOTCHI_STARTUP_ERR_NOT_ENTITLED:
        case MOTCHI_STARTUP_ERR_ENTITLEMENT_WITHDRAWN:
            return L"Your current Discord role or device does not authorize a Motchi build.";
        case MOTCHI_STARTUP_ERR_NETWORK_UNREACHABLE:
        case MOTCHI_STARTUP_ERR_NETWORK_TIMEOUT:
        case MOTCHI_STARTUP_ERR_SERVICE_UNAVAILABLE:
        case MOTCHI_STARTUP_ERR_RATE_LIMITED:
            return L"Motchi could not connect. Check your connection and retry.";
        case MOTCHI_STARTUP_ERR_VERSION_UNSUPPORTED:
            return L"This startup helper version is not supported. Restart and try again.";
        case MOTCHI_STARTUP_ERR_PROTOCOL_VIOLATION:
            return L"The startup helper returned an invalid response. The attempt was stopped.";
        case MOTCHI_STARTUP_ERR_TLS_IDENTITY:
        case MOTCHI_STARTUP_ERR_METADATA_INVALID:
        case MOTCHI_STARTUP_ERR_METADATA_EXPIRED:
        case MOTCHI_STARTUP_ERR_ROLLBACK_DETECTED:
        case MOTCHI_STARTUP_ERR_ARTIFACT_DIGEST_MISMATCH:
            return L"Motchi could not verify the selected build. It will not be started.";
        default: return L"Motchi could not start.";
    }
}

unsigned percentage(uint64_t done, uint64_t total) noexcept {
    // Compare against ceil(total * percent / 100) without multiplying the full byte count.
    unsigned low = 0;
    unsigned high = 100;
    while (low < high) {
        const auto middle = (low + high + 1) / 2;
        const auto threshold = (total / 100) * middle + ((total % 100) * middle + 99) / 100;
        if (done >= threshold) low = middle;
        else high = middle - 1;
    }
    return low;
}

void update(HWND window) {
    auto* state = reinterpret_cast<WindowState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!state || !state->controller) return;
    StartupController& controller = *state->controller;
    const View view = controller.view();
    const bool selecting = view == View::SelectBuild;
    const bool dormant = view == View::Dormant;
    const bool error = view == View::Error;
    const bool recovery = controller.recoveryActionsAvailable();
    ShowWindow(GetDlgItem(window, kChannelLabel), selecting ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(window, kChannel), selecting ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(window, kProgress), view == View::Progress ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(window, kPrimary), (selecting || dormant) ? SW_SHOW : SW_HIDE);
    const bool interactiveDormant = dormant &&
        controller.authenticationRequestMode() == AuthenticationRequestMode::Interactive;
    ShowWindow(GetDlgItem(window, kRemember), interactiveDormant ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(window, kRemembered), interactiveDormant ? SW_SHOW : SW_HIDE);
    EnableWindow(GetDlgItem(window, kRemembered), dormant);
    ShowWindow(GetDlgItem(window, kRetry), error ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(window, kContinue), recovery ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(window, kExit), recovery ? SW_SHOW : SW_HIDE);
    EnableWindow(GetDlgItem(window, kPrimary), selecting || dormant);
    HWND retryButton = GetDlgItem(window, kRetry);
    const bool retryEnabled = error && controller.retryAvailable();
    EnableWindow(retryButton, retryEnabled);
    LONG_PTR retryStyle = GetWindowLongPtrW(retryButton, GWL_STYLE);
    retryStyle = retryEnabled ? (retryStyle | WS_TABSTOP) : (retryStyle & ~static_cast<LONG_PTR>(WS_TABSTOP));
    SetWindowLongPtrW(retryButton, GWL_STYLE, retryStyle);

    if (view == View::Dormant) {
        setStatus(window, L"Choose whether this device may be remembered, then continue to secure authorization.");
    } else if (view == View::AwaitingPair || view == View::Authenticating) {
        setStatus(window, controller.authenticationRequestMode() == AuthenticationRequestMode::Remembered ?
            L"Checking secure remembered authorization for this device." :
            L"Preparing secure Discord authorization. The helper handles any browser step.");
    } else if (view == View::DiscordLogin) {
        setStatus(window, L"Complete Discord authorization in the browser opened by the helper.");
    } else if (selecting) {
        setStatus(window, controller.authenticationResultMode() == AuthenticationResultMode::ExistingDeviceSession ?
            L"Remembered device authorization verified. Choose an authorized build." :
            L"Discord authorization complete. Choose an authorized build.");
        HWND combo = GetDlgItem(window, kChannel);
        std::array<uint8_t, MOTCHI_STARTUP_MAX_CHANNELS> channels{};
        std::copy(controller.channels().begin(), controller.channels().end(), channels.begin());
        const bool changed = channels != state->channels;
        if (changed) {
            state->channels = channels;
            SendMessageW(combo, CB_RESETCONTENT, 0, 0);
            for (const uint8_t channel : controller.channels()) {
                const wchar_t* name = channel == MOTCHI_STARTUP_CHANNEL_STABLE ? L"Stable" :
                                     channel == MOTCHI_STARTUP_CHANNEL_BETA ? L"Beta" : L"Dev";
                const LRESULT index = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
                if (index >= 0) SendMessageW(combo, CB_SETITEMDATA, static_cast<WPARAM>(index), channel);
            }
        }
        if (changed || state->selectionGeneration != controller.generation()) {
            SendMessageW(combo, CB_SETCURSEL, 0, 0);
            state->selectionGeneration = controller.generation();
        }
    } else if (view == View::Progress) {
        const Progress p = controller.currentProgress();
        const wchar_t* message = p.stage == Stage::VerifyMetadata ? L"Verifying current release metadata…" :
                                 p.stage == Stage::Download ? L"Downloading a fresh authorized build…" :
                                 p.stage == Stage::VerifyArtifact ? L"Verifying downloaded build…" :
                                 L"Preparing a fresh authorized build…";
        setStatus(window, message);
        HWND bar = GetDlgItem(window, kProgress);
        const auto style = GetWindowLongPtrW(bar, GWL_STYLE);
        const bool marquee = (style & PBS_MARQUEE) != 0;
        if (p.total == 0 && !marquee) SetWindowLongPtrW(bar, GWL_STYLE, style | PBS_MARQUEE);
        SendMessageW(bar, PBM_SETMARQUEE, p.total == 0, 50);
        if (p.total != 0) {
            if (marquee) SetWindowLongPtrW(bar, GWL_STYLE, style & ~static_cast<LONG_PTR>(PBS_MARQUEE));
            SendMessageW(bar, PBM_SETPOS, percentage(p.done, p.total), 0);
        }
    } else if (view == View::Starting) {
        setStatus(window, L"Starting the verified Motchi runtime…");
    } else if (view == View::OfferPending) {
        setStatus(window, L"Verified build offer received. Waiting for startup custody checks.");
    } else if (view == View::ConsumePending) {
        setStatus(window, L"Confirming the verified build handoff with the startup host.");
    } else if (error) {
        const uint64_t remaining = controller.remainingMs();
        const auto seconds = static_cast<unsigned long long>((remaining + 999) / 1000);
        std::wstring message = errorMessage(controller.currentError().code);
        message += L"\nMinecraft is waiting. It will continue without Motchi in ";
        message += std::to_wstring(seconds);
        message += L" seconds unless you choose an action.";
        setStatus(window, message.c_str());
    } else if (view == View::Cancelling) {
        setStatus(window, L"Cleaning up startup work…");
    } else {
        setStatus(window, L"Startup has ended.");
    }
    // The default-button styling must agree with keyboard routing (DM_GETDEFID) and focus: the
    // enabled Retry is default on a retryable error, otherwise Continue is the default action.
    const bool retryDefault = recovery && controller.retryAvailable();
    SendMessageW(GetDlgItem(window, kRetry), BM_SETSTYLE, retryDefault ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON, TRUE);
    SendMessageW(GetDlgItem(window, kContinue), BM_SETSTYLE,
                 recovery && !retryDefault ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON, TRUE);
    SendMessageW(GetDlgItem(window, kPrimary), BM_SETSTYLE, (selecting || dormant) ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON, TRUE);
    SetWindowTextW(GetDlgItem(window, kPrimary), selecting ? L"Start fresh build" : L"Continue securely");
    if (recovery && state->lastView != view)
        SetFocus(GetDlgItem(window, kRetry) && IsWindowEnabled(GetDlgItem(window, kRetry)) ?
            GetDlgItem(window, kRetry) : GetDlgItem(window, kContinue));
    if (selecting && state->lastView != View::SelectBuild) SetFocus(GetDlgItem(window, kChannel));
    state->lastView = view;
}

void createControl(HWND parent, const wchar_t* klass, const wchar_t* label, DWORD style,
                   int id, int x, int y, int width, int height, DWORD exStyle = 0) {
    CreateWindowExW(exStyle, klass, label, WS_CHILD | WS_VISIBLE | style, x, y, width, height, parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(parent, GWLP_HINSTANCE)), nullptr);
}

void layoutControls(HWND window, UINT dpi, WindowState& state) noexcept {
    struct Placement final { int id; int x; int y; int width; int height; };
    constexpr Placement placements[] = {
        {kHeading, 28, 18, 344, 24}, {kChannelLabel, 28, 120, 344, 20}, {kChannel, 28, 144, 344, 180},
        {kStatus, 28, 40, 344, 68}, {kProgress, 28, 102, 344, 14},
        {kRemember, 28, 144, 220, 24}, {kRemembered, 28, 176, 344, 36},
        {kPrimary, 188, 356, 184, 36}, {kRetry, 28, 356, 104, 36},
        {kContinue, 140, 356, 152, 36}, {kExit, 300, 356, 72, 36},
    };
    NONCLIENTMETRICSW metrics{sizeof(metrics)};
    HFONT font = SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi) ?
        CreateFontIndirectW(&metrics.lfMessageFont) : nullptr;
    for (const Placement& p : placements) {
        HWND control = GetDlgItem(window, p.id);
        if (!control) continue;
        if (font) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        MoveWindow(control, MulDiv(p.x, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI),
            MulDiv(p.y, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI),
            MulDiv(p.width, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI),
            MulDiv(p.height, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI), TRUE);
    }
    if (font) {
        if (state.font) DeleteObject(state.font);
        state.font = font;
    }
}

void settleWindow(HWND window, StartupController& controller) {
    auto* state = reinterpret_cast<WindowState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (state && state->events) state->events->setGenerationFloor(controller.generation());
    (void)controller.poll();
    if (!controller.jvmWaiting() && !controller.awaitingCleanup()) DestroyWindow(window);
    else update(window);
}

void finishWindow(HWND window, StartupController& controller) {
    (void)controller.exit();
    settleWindow(window, controller);
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<WindowState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_CREATE) {
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&controls);
        createControl(window, L"STATIC", L"Motchi", SS_LEFT, kHeading, 28, 18, 344, 24);
        createControl(window, L"STATIC", L"", SS_LEFT | SS_NOPREFIX, kStatus, 28, 48, 344, 68);
        createControl(window, PROGRESS_CLASSW, L"", PBS_MARQUEE, kProgress, 28, 102, 344, 14);
        createControl(window, L"STATIC", L"Authorized build channel", SS_LEFT, kChannelLabel, 28, 120, 344, 20);
        createControl(window, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
                      kChannel, 28, 144, 344, 180);
        createControl(window, L"BUTTON", L"Remember Me on this device", WS_TABSTOP | BS_AUTOCHECKBOX,
                      kRemember, 28, 144, 220, 24);
        // Explicit remembered request: never starts automatically, and it always sends remember=off.
        createControl(window, L"BUTTON", L"Use remembered sign-in", WS_TABSTOP | BS_PUSHBUTTON,
                      kRemembered, 28, 176, 344, 36);
        createControl(window, L"BUTTON", L"Start fresh build", WS_TABSTOP | BS_DEFPUSHBUTTON,
                      kPrimary, 188, 356, 184, 36);
        createControl(window, L"BUTTON", L"Retry", WS_TABSTOP | BS_PUSHBUTTON, kRetry, 28, 356, 104, 36);
        createControl(window, L"BUTTON", L"Continue without Motchi", WS_TABSTOP | BS_PUSHBUTTON,
                      kContinue, 140, 356, 152, 36);
        createControl(window, L"BUTTON", L"Exit", WS_TABSTOP | BS_PUSHBUTTON, kExit, 300, 356, 72, 36);
        return 0;
    }
    if (!state) return DefWindowProcW(window, message, wParam, lParam);
    StartupController& controller = *state->controller;
    if (message == kRefresh || message == kProviderEventMessage ||
        (message == WM_TIMER && wParam == kDeadlineTimer)) {
        if (message != kRefresh && state->events) (void)state->events->drain(controller);
        settleWindow(window, controller);
        return 0;
    }
    if (message == DM_GETDEFID) {
        if (controller.view() == View::Dormant) {
            // Enter follows the focused remembered action, never the interactive default.
            const bool rememberedFocused = GetFocus() == GetDlgItem(window, kRemembered);
            return MAKELRESULT(rememberedFocused ? kRemembered : kPrimary, DC_HASDEFID);
        }
        if (controller.view() == View::SelectBuild) return MAKELRESULT(kPrimary, DC_HASDEFID);
        if (controller.recoveryActionsAvailable())
            return MAKELRESULT(controller.retryAvailable() ? kRetry : kContinue, DC_HASDEFID);
        return 0;
    }
    if (message == WM_COMMAND) {
        const int id = LOWORD(wParam);
        if (HIWORD(wParam) != BN_CLICKED) return 0;
        if (id == IDCANCEL && lParam == 0) { finishWindow(window, controller); return 0; }
        if (lParam == 0 || reinterpret_cast<HWND>(lParam) != GetDlgItem(window, id)) return 0;
        if (id == kExit && controller.recoveryActionsAvailable()) { finishWindow(window, controller); return 0; }
        if (id == kRetry) {
            // settleWindow() advances the generation floor only after Retry is admitted, so a
            // rejected Retry never drops the current generation's cleanup traffic.
            (void)controller.retry();
        }
        else if (id == kContinue) (void)controller.continueWithoutMotchi();
        else if (id == kPrimary && controller.view() == View::Dormant) {
            // A preconfigured remembered request starts as configured. Any other dormant choice applies the
            // checkbox, even when the shell presets Interactive (the preset only selects the V2 flow).
            const bool remember = SendMessageW(GetDlgItem(window, kRemember), BM_GETCHECK, 0, 0) == BST_CHECKED;
            if (controller.authenticationRequestMode() == AuthenticationRequestMode::Remembered ||
                controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, remember))
                (void)controller.begin();
        }
        else if (id == kRemembered && controller.view() == View::Dormant) {
            // The checkbox is deliberately not read here: a remembered request is always remember=off.
            if (controller.setAuthenticationRequest(AuthenticationRequestMode::Remembered, false))
                (void)controller.begin();
        }
        else if (id == kPrimary && controller.view() == View::SelectBuild) {
            const LRESULT selected = SendMessageW(GetDlgItem(window, kChannel), CB_GETCURSEL, 0, 0);
            const LRESULT channel = selected >= 0 ? SendMessageW(GetDlgItem(window, kChannel), CB_GETITEMDATA,
                                                                  static_cast<WPARAM>(selected), 0) : CB_ERR;
            if (channel != CB_ERR) (void)controller.selectBuild(static_cast<uint8_t>(channel));
        } else return 0;
        settleWindow(window, controller);
        return 0;
    }
    if (message == WM_KEYDOWN && wParam == VK_ESCAPE) {
        finishWindow(window, controller);
        return 0;
    }
    if (message == WM_DPICHANGED) {
        const auto* rect = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(window, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        layoutControls(window, HIWORD(wParam), *state);
        return 0;
    }
    if (message == WM_CLOSE) {
        finishWindow(window, controller);
        return 0;
    }
    if (message == WM_NCDESTROY) {
        (void)controller.exit();
        controller.bindEventQueue(nullptr);
        if (state->events) state->events->detach();
        if (state->font) DeleteObject(state->font);
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        delete state;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}
}  // namespace

HWND createStartupWindow(HINSTANCE instance, StartupController* controller, HWND owner,
                         std::shared_ptr<StartupEventQueue> events, bool show) noexcept {
    if (!instance || !controller) return nullptr;
    WNDCLASSEXW klass{sizeof(klass)};
    klass.lpfnWndProc = windowProc;
    klass.hInstance = instance;
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    klass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    klass.lpszClassName = kClassName;
    klass.style = CS_DBLCLKS;
    if (!RegisterClassExW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;
    auto state = std::unique_ptr<WindowState>(new (std::nothrow) WindowState);
    if (!state) return nullptr;
    state->controller = controller;
    HWND window = CreateWindowExW(kWindowExStyle, kClassName, L"Motchi startup", kWindowStyle,
        CW_USEDEFAULT, CW_USEDEFAULT, 420, 450, owner, nullptr, instance, nullptr);
    if (!window) return nullptr;
    UINT dpi = GetDpiForWindow(window);
    if (dpi == 0) dpi = USER_DEFAULT_SCREEN_DPI;
    RECT bounds{0, 0, MulDiv(kClientWidth, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI),
        MulDiv(kClientHeight, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI)};
    if (!AdjustWindowRectExForDpi(&bounds, kWindowStyle, FALSE, kWindowExStyle, dpi) ||
        !SetWindowPos(window, nullptr, 0, 0, bounds.right - bounds.left, bounds.bottom - bounds.top,
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) ||
        !SetTimer(window, kDeadlineTimer, 100, nullptr)) {
        DestroyWindow(window);
        return nullptr;
    }
    layoutControls(window, dpi, *state);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state.release()));
    if (events && !events->attach(window)) {
        DestroyWindow(window);
        return nullptr;
    }
    auto* attached = reinterpret_cast<WindowState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    attached->events = std::move(events);
    controller->bindEventQueue(attached->events.get());
    if (controller->view() == View::Dormant) {
        (void)controller->armHostDeadline();
        // Only a preconfigured remembered request starts directly; interactive mode waits for the user.
        if (controller->hasAuthenticationRequest() &&
            controller->authenticationRequestMode() == AuthenticationRequestMode::Remembered)
            (void)controller->begin();
    }
    update(window);
    if (show) {
        ShowWindow(window, SW_SHOWNORMAL);
        UpdateWindow(window);
    }
    return window;
}

void refreshStartupWindow(HWND window) noexcept {
    if (IsWindow(window)) PostMessageW(window, kRefresh, 0, 0);
}

bool processStartupMessage(HWND window, MSG* message) noexcept {
    return IsWindow(window) && message && IsDialogMessageW(window, message) != FALSE;
}

}  // namespace motchi::startup
