// Copyright (c) 2026 The Motchi authors. MIT License.
#include <cwchar>
#include <optional>
#include <string>
#include <shlobj.h>

#include "motchi/core/scope_exit.h"
#include "motchi/core/utf8.h"
#include "motchi/host/desktop.h"
#include "motchi/platform/clock.h"
#include "motchi/platform/utf16.h"

namespace {
using motchi::host::Desktop;
constexpr wchar_t kWindowClass[] = L"MotchiStandaloneDev";


std::optional<std::string> configRoot() {
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &local))) return {};
    motchi::ScopeExit release([local] { CoTaskMemFree(local); });
    std::wstring root(local);
    root += L"\\MotchiStandaloneDev";
    return motchi::utf::fromWideStrict(root, root.size());
}
}  // namespace

int WINAPI wWinMain(HINSTANCE module, HINSTANCE, PWSTR, int show) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto root = configRoot();
    const auto* api = motchi_runtime_v1_get_api(1);
    if (!root || !api) return 1;
    Desktop desktop(*api);
    const HBRUSH background = CreateSolidBrush(RGB(26, 27, 33));
    if (!background) return 1;
    motchi::ScopeExit freeBrush([background] { DeleteObject(background); });
    WNDCLASSW wc{};
    wc.lpfnWndProc = Desktop::procedure;
    wc.hInstance = module;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = background;
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassW(&wc)) return 1;
    motchi::ScopeExit unregister([module] { UnregisterClassW(kWindowClass, module); });
    const HWND window = CreateWindowExW(0, kWindowClass, L"Motchi Standalone Dev — Starting",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1280, 800, nullptr, nullptr, module, &desktop);
    if (!window) return 1;
    (void)desktop.session.start(reinterpret_cast<uintptr_t>(window), *root, 5000);
    desktop.started = true;
    if (desktop.window) {
        ShowWindow(window, show);
        desktop.surface();
        desktop.tick();
    }
    // A WM_QUIT posted while the runtime is live is treated as a close intent.
    // Continue pumping through a stop timeout so the callback context and HWND stay alive.
    MSG message{};
    while (desktop.window) {
        const BOOL status = GetMessageW(&message, nullptr, 0, 0);
        if (status <= 0) {
            desktop.session.close();
            if (desktop.window) desktop.wakeDispatch();
        } else {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return desktop.session.result() == MOTCHI_RT_OK ? 0 : 1;
}
