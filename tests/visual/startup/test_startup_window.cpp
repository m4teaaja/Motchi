#include <array>
#include <cwchar>
#include <iterator>
#include <string>

#include "motchi/startup/window.h"
#include <commctrl.h>
#include "../../unit/model/motchi_test.h"

using namespace motchi::startup;

namespace {
uint64_t now = 0;
uint64_t fakeClock() noexcept { return now; }

struct FakeProvider final : Provider, VerifiedLaunchAdapter {
    uint8_t selected = 0;
    unsigned launches = 0;
    bool enqueueVerifiedLaunch(uint32_t, const VerifiedHandoff&, uint64_t) noexcept override {
        ++launches;
        return true;
    }
    bool beginAuthentication(uint32_t) noexcept override { return true; }
    bool selectBuild(uint32_t, uint8_t channel) noexcept override { selected = channel; return true; }
};

struct Controls final {
    int visibleButtons = 0;
    int visibleEdits = 0;
    bool retry = false;
    bool continueWithout = false;
    bool exit = false;
    bool countdown = false;
};

BOOL CALLBACK inspect(HWND child, LPARAM data) {
    auto& controls = *reinterpret_cast<Controls*>(data);
    wchar_t className[32]{};
    GetClassNameW(child, className, static_cast<int>(std::size(className)));
    const bool visible = (GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE) != 0;
    if (visible && wcscmp(className, L"Button") == 0) {
        ++controls.visibleButtons;
        wchar_t caption[64]{};
        GetWindowTextW(child, caption, static_cast<int>(std::size(caption)));
        controls.retry = controls.retry || wcscmp(caption, L"Retry") == 0;
        controls.continueWithout = controls.continueWithout || wcscmp(caption, L"Continue without Motchi") == 0;
        controls.exit = controls.exit || wcscmp(caption, L"Exit") == 0;
    }
    if (visible && wcscmp(className, L"Edit") == 0) ++controls.visibleEdits;
    if (visible && wcscmp(className, L"Static") == 0) {
        wchar_t caption[256]{};
        GetWindowTextW(child, caption, static_cast<int>(std::size(caption)));
        controls.countdown = controls.countdown || wcsstr(caption, L"seconds") != nullptr;
    }
    return TRUE;
}

struct ChildLookup final { const wchar_t* className; HWND found = nullptr; };
BOOL CALLBACK findChild(HWND child, LPARAM data) {
    auto& lookup = *reinterpret_cast<ChildLookup*>(data);
    wchar_t className[32]{};
    GetClassNameW(child, className, static_cast<int>(std::size(className)));
    if (wcscmp(className, lookup.className) == 0) { lookup.found = child; return FALSE; }
    return TRUE;
}

void pumpMessages(HWND window) {
    MSG message{};
    for (unsigned i = 0; i < 128 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
        if (!processStartupMessage(window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
}

void arbitrateHostAndRefresh(HWND window, StartupController& controller) {
    (void)controller.hostOutcome();
    refreshStartupWindow(window);
    pumpMessages(window);
}

HWND button(HWND window, const wchar_t* name) {
    for (HWND child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        wchar_t caption[64]{};
        GetWindowTextW(child, caption, static_cast<int>(std::size(caption)));
        if (wcscmp(caption, name) == 0) return child;
    }
    return nullptr;
}

void click(HWND window, const wchar_t* name) {
    const HWND control = button(window, name);
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(control), BN_CLICKED),
                 reinterpret_cast<LPARAM>(control));
}

HWND makeErrorWindow(StartupController& controller) {
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, nullptr, false);
    if (!window) return nullptr;
    if (controller.failed(controller.generation(),
        {MOTCHI_STARTUP_ERR_SERVICE_UNAVAILABLE, true, Stage::None}) != EventResult::Applied) {
        DestroyWindow(window);
        return nullptr;
    }
    refreshStartupWindow(window);
    pumpMessages(window);
    return window;
}
}  // namespace

TEST_CASE("startup UI: device session displays only provider-authorized channels") {
    FakeProvider provider;
    now = 0;
    StartupController controller(provider, fakeClock, &provider);
    auto events = std::make_shared<StartupEventQueue>();
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, events, false);
    CHECK(window != nullptr);
    ProviderEvent authenticated;
    authenticated.kind = EventKind::Authenticated;
    authenticated.generation = controller.generation();
    authenticated.channels[0] = MOTCHI_STARTUP_CHANNEL_STABLE;
    authenticated.channels[1] = MOTCHI_STARTUP_CHANNEL_DEV;
    authenticated.channelCount = 2;
    authenticated.deviceSession = true;
    CHECK(events->post(authenticated));
    pumpMessages(window);
    CHECK(controller.view() == View::SelectBuild);
    CHECK(controller.usedDeviceSession());
    ChildLookup lookup{L"ComboBox"};
    EnumChildWindows(window, findChild, reinterpret_cast<LPARAM>(&lookup));
    CHECK(lookup.found != nullptr);
    CHECK(SendMessageW(lookup.found, CB_GETCOUNT, 0, 0) == 2);
    CHECK(SendMessageW(lookup.found, CB_GETITEMDATA, 0, 0) == MOTCHI_STARTUP_CHANNEL_STABLE);
    CHECK(SendMessageW(lookup.found, CB_GETITEMDATA, 1, 0) == MOTCHI_STARTUP_CHANNEL_DEV);
    SendMessageW(window, WM_CLOSE, 0, 0);
    arbitrateHostAndRefresh(window, controller);
    CHECK(controller.outcome() == HostOutcome::AbortMinecraftStartup);
    CHECK(controller.cancellation()->acknowledge(controller.generation()));
    refreshStartupWindow(window);
    pumpMessages(window);
    CHECK(!IsWindow(window));
}

TEST_CASE("startup UI: error state exposes exactly the three named actions, no credential controls, and countdown") {
    FakeProvider provider;
    now = 0;
    StartupController controller(provider, fakeClock, &provider);
    HWND window = makeErrorWindow(controller);
    CHECK(window != nullptr);
    Controls controls;
    EnumChildWindows(window, inspect, reinterpret_cast<LPARAM>(&controls));
    CHECK(controls.visibleButtons == 3);
    CHECK(controls.retry);
    CHECK(controls.continueWithout);
    CHECK(controls.exit);
    CHECK(controls.visibleEdits == 0);
    CHECK(controls.countdown);
    SendMessageW(window, WM_CLOSE, 0, 0);
    arbitrateHostAndRefresh(window, controller);
    CHECK(controller.outcome() == HostOutcome::AbortMinecraftStartup);
}

TEST_CASE("startup UI: Continue without Motchi maps to normal-host continuation") {
    FakeProvider provider;
    now = 0;
    StartupController controller(provider, fakeClock, &provider);
    HWND window = makeErrorWindow(controller);
    CHECK(window != nullptr);
    click(window, L"Continue without Motchi");
    arbitrateHostAndRefresh(window, controller);
    CHECK(controller.outcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(!IsWindow(window));
}

TEST_CASE("startup UI: Escape maps to abort rather than leaving the host wait open") {
    FakeProvider provider;
    now = 0;
    StartupController controller(provider, fakeClock, &provider);
    HWND window = makeErrorWindow(controller);
    CHECK(window != nullptr);
    SendMessageW(window, WM_KEYDOWN, VK_ESCAPE, 0);
    arbitrateHostAndRefresh(window, controller);
    CHECK(controller.outcome() == HostOutcome::AbortMinecraftStartup);
    CHECK(!IsWindow(window));
}

TEST_CASE("startup UI: opening the combo preserves selection across refresh and Enter submits it") {
    now = 0;
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, {}, true);
    CHECK(window != nullptr);
    if (!window) return;
    constexpr std::array<uint8_t, 2> channels{MOTCHI_STARTUP_CHANNEL_STABLE, MOTCHI_STARTUP_CHANNEL_DEV};
    CHECK(controller.authenticated(controller.generation(), channels, true) == EventResult::Applied);
    refreshStartupWindow(window);
    pumpMessages(window);
    ChildLookup combo{L"ComboBox"};
    EnumChildWindows(window, findChild, reinterpret_cast<LPARAM>(&combo));
    CHECK(GetFocus() == combo.found);
    SendMessageW(combo.found, CB_SHOWDROPDOWN, TRUE, 0);
    CHECK(SendMessageW(combo.found, CB_GETDROPPEDSTATE, 0, 0) == TRUE);
    SendMessageW(combo.found, WM_KEYDOWN, VK_DOWN, 0);
    SendMessageW(combo.found, CB_SHOWDROPDOWN, FALSE, 0);
    CHECK(controller.view() == View::SelectBuild);
    CHECK(SendMessageW(combo.found, CB_GETCURSEL, 0, 0) == 1);
    refreshStartupWindow(window);
    pumpMessages(window);
    CHECK(SendMessageW(combo.found, CB_GETCURSEL, 0, 0) == 1);
    MSG enter{};
    enter.hwnd = combo.found;
    enter.message = WM_KEYDOWN;
    enter.wParam = VK_RETURN;
    enter.lParam = 1;
    CHECK(processStartupMessage(window, &enter));
    CHECK(provider.selected == MOTCHI_STARTUP_CHANNEL_DEV);
    DestroyWindow(window);
}

TEST_CASE("startup UI: a Continue click at the deadline aborts before a timer is dispatched") {
    now = 0;
    FakeProvider provider;
    StartupController controller(provider, fakeClock);
    HWND window = makeErrorWindow(controller);
    CHECK(window != nullptr);
    now = kOverallStartupDeadlineMs;
    click(window, L"Continue without Motchi");
    arbitrateHostAndRefresh(window, controller);
    CHECK(controller.outcome() == HostOutcome::AbortMinecraftStartup);
    CHECK(!IsWindow(window));
}

TEST_CASE("startup UI: destruction cancels and detaches while the adapter still owns cleanup") {
    for (const bool destroyOwner : {false, true}) {
        now = 0;
        FakeProvider provider;
        auto events = std::make_shared<StartupEventQueue>();
        std::shared_ptr<Cancellation> cancel;
        ProviderEvent event;
        HWND owner = destroyOwner ? CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr) : nullptr;
        {
            StartupController controller(provider, fakeClock);
            cancel = controller.cancellation();
            HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, owner, events, false);
            CHECK(window != nullptr);
            event.generation = controller.generation();
            CHECK(events->post(event));
            CHECK(DestroyWindow(destroyOwner ? owner : window));
            CHECK(!IsWindow(window));
            CHECK(controller.hostOutcome() == HostOutcome::AbortMinecraftStartup);
            CHECK(controller.awaitingCleanup());
            CHECK(cancel->requestedGeneration() == event.generation);
            CHECK(!events->post(event));
        }
        CHECK(cancel->acknowledge(event.generation));
    }
}

TEST_CASE("startup UI: close waits for matching cleanup or the bounded deadline") {
    for (const bool acknowledge : {false, true}) {
        now = 0;
        FakeProvider provider;
        StartupController controller(provider, fakeClock);
        HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, {}, false);
        CHECK(window != nullptr);
        SendMessageW(window, WM_CLOSE, 0, 0);
        CHECK(IsWindow(window));
        CHECK(controller.hostOutcome() == HostOutcome::AbortMinecraftStartup);
        if (acknowledge) {
            CHECK(!controller.cancellation()->acknowledge(controller.generation() + 1));
            CHECK(controller.cancellation()->acknowledge(controller.generation()));
        } else {
            now = kCleanupDeadlineMs - 1;
            refreshStartupWindow(window);
            pumpMessages(window);
            CHECK(IsWindow(window));
            ++now;
        }
        refreshStartupWindow(window);
        pumpMessages(window);
        CHECK(!IsWindow(window));
    }
}

TEST_CASE("startup UI: queued runtime readiness obeys the deadline and closes on timely success") {
    for (const bool expired : {false, true}) {
        now = 0;
        FakeProvider provider;
        StartupController controller(provider, fakeClock, &provider);
        auto events = std::make_shared<StartupEventQueue>();
        HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, events, false);
        CHECK(window != nullptr);
        constexpr std::array<uint8_t, 1> channels{MOTCHI_STARTUP_CHANNEL_STABLE};
        CHECK(controller.authenticated(controller.generation(), channels, true) == EventResult::Applied);
        CHECK(controller.selectBuild(channels[0]));
        const auto generation = controller.generation();
        events->setGenerationFloor(generation);
        CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
        CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
        CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
        VerifiedHandoff handoff{1, channels[0], 1, {1}, {1}, now, 60'000};
        CHECK(controller.artifactVerified(generation, handoff) == EventResult::Applied);
        CHECK(events->postRuntimeResult(generation, handoff.nonce, true));
        now = kOverallStartupDeadlineMs - (expired ? 0u : 1u);
        pumpMessages(window);
        arbitrateHostAndRefresh(window, controller);
        CHECK(controller.outcome() == (expired ? HostOutcome::AbortMinecraftStartup : HostOutcome::MotchiReady));
        CHECK(provider.launches == 1);
        CHECK(controller.cancellation()->requestedGeneration() == (expired ? generation : 0));
        if (expired) {
            CHECK(IsWindow(window));
            CHECK(controller.cancellation()->acknowledge(generation));
            refreshStartupWindow(window);
            pumpMessages(window);
        }
        CHECK(!IsWindow(window));
    }
}

TEST_CASE("startup UI: initial DPI client area fits actions and huge downloads report the right percent") {
    now = 0;
    FakeProvider provider;
    StartupController controller(provider, fakeClock);
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, {}, false);
    CHECK(window != nullptr);
    RECT client{};
    CHECK(GetClientRect(window, &client));
    const int dpi = static_cast<int>(GetDpiForWindow(window));
    CHECK(client.right == MulDiv(400, dpi, USER_DEFAULT_SCREEN_DPI));
    CHECK(client.bottom == MulDiv(420, dpi, USER_DEFAULT_SCREEN_DPI));
    RECT action{};
    CHECK(GetWindowRect(button(window, L"Continue without Motchi"), &action));
    MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&action), 2);
    CHECK(action.right <= client.right);
    CHECK(action.bottom <= client.bottom);
    constexpr std::array<uint8_t, 1> channels{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.authenticated(controller.generation(), channels, true) == EventResult::Applied);
    CHECK(controller.selectBuild(channels[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, UINT64_MAX / 2 + 1, UINT64_MAX}) == EventResult::Applied);
    refreshStartupWindow(window);
    pumpMessages(window);
    ChildLookup progress{PROGRESS_CLASSW};
    EnumChildWindows(window, findChild, reinterpret_cast<LPARAM>(&progress));
    CHECK(SendMessageW(progress.found, PBM_GETPOS, 0, 0) == 50);
    CHECK(controller.progress(generation, {Stage::Download, UINT64_MAX, UINT64_MAX}) == EventResult::Applied);
    refreshStartupWindow(window);
    pumpMessages(window);
    CHECK(SendMessageW(progress.found, PBM_GETPOS, 0, 0) == 100);
    DestroyWindow(window);
}

MOTCHI_TEST_MAIN()
