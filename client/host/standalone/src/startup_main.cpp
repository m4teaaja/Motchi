// Copyright (c) 2026 The Motchi authors. MIT License.
#include <memory>
#include <optional>
#include <string>

#include <shlobj.h>

#include "motchi/startup/launch/standalone_adapter.h"
#include "motchi/startup/window.h"

namespace {

std::optional<std::wstring> stagingRoot() {
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &local))) return {};
    std::wstring root(local);
    CoTaskMemFree(local);
    root += L"\\MotchiStandaloneDev\\staging";
    return root;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE module, HINSTANCE, PWSTR, int) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto root = stagingRoot();
    if (!root) return 1;

    std::shared_ptr<motchi::startup::StartupEventQueue> events;
    try { events = std::make_shared<motchi::startup::StartupEventQueue>(); }
    catch (...) { return 1; }
    motchi::startup::launch::StandaloneAdapter adapter(events, *root);
    motchi::startup::StartupController controller(adapter, motchi::startup::startupMonotonicMs, &adapter);
    if (!controller.setAuthenticationRequest(motchi::startup::AuthenticationRequestMode::Interactive, false)) return 1;
    const uint64_t deadline = controller.armHostDeadline();
    if (deadline == 0 || deadline <= motchi::startup::kOverallStartupDeadlineMs) return 1;
    motchi::startup::launch::StartupLaunchContext context{};
    context.hostEpochStartMs = deadline - motchi::startup::kOverallStartupDeadlineMs;
    context.hostDeadlineMs = deadline;
    context.profile = MOTCHI_STARTUP_V2_PROFILE_STANDALONE_DEV;
    if (!adapter.configure(context, controller.cancellation()) || !adapter.start()) {
        (void)controller.exit();
        adapter.stop();
        return 1;
    }

    const HWND window = motchi::startup::createStartupWindow(module, &controller, nullptr, events, true);
    if (!window) {
        (void)controller.exit();
        adapter.stop();
        return 1;
    }
    MSG message{};
    while (IsWindow(window)) {
        const BOOL status = GetMessageW(&message, nullptr, 0, 0);
        if (status <= 0) {
            (void)controller.exit();
            break;
        }
        if (!motchi::startup::processStartupMessage(window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    const auto outcome = controller.hostOutcome();
    int result = outcome == motchi::startup::HostOutcome::MotchiReady ? 0 : 1;
    if (outcome == motchi::startup::HostOutcome::MotchiReady) {
        uint32_t runtimeExit = 1;
        if (!adapter.waitForRuntimeExit(INFINITE, runtimeExit)) result = 1;
        else result = static_cast<int>(runtimeExit);
    }
    adapter.stop();
    return result;
}
