#include <algorithm>
#include <array>
#include <cwchar>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <optional>

#include <oleacc.h>
#include <oleauto.h>
#include <objbase.h>

#include "motchi/startup/window.h"
#include "motchi/startup_pipe_v2.h"
#include <commctrl.h>
#include "../../unit/model/motchi_test.h"
#include "../../unit/startup/pipe_v2_fixture.h"

using namespace motchi::startup;
using startup_test::deliverV2Cancelled;

namespace {
constexpr char kForegroundComboCase[] = "startup UI: opening the combo preserves selection across refresh and Enter submits it";
uint64_t now = 0;
uint64_t fakeClock() noexcept { return now; }

struct FakeProvider final : Provider, VerifiedLaunchAdapter {
    uint8_t selected = 0;
    unsigned launches = 0;
    unsigned authCalls = 0;
    bool pairReady = true;
    bool remember = false;
    AuthenticationRequestMode authMode = AuthenticationRequestMode::Interactive;
    bool enqueueVerifiedLaunch(uint32_t, const VerifiedHandoff&, uint64_t) noexcept override {
        ++launches;
        return true;
    }
    bool beginAuthentication(uint32_t) noexcept override { return true; }
    std::optional<AuthenticatedPipePair> authenticatedPair(uint64_t previous) noexcept override {
        if (!pairReady) return std::nullopt;
        return AuthenticatedPipePair{previous + 1, MOTCHI_SP_V2_MAJOR, 1, 1};
    }
    bool authenticateDevice(uint32_t, AuthenticatedPipePair, AuthenticationRequestMode mode,
                            bool rememberMe) noexcept override {
        authMode = mode;
        remember = rememberMe;
        ++authCalls;
        return true;
    }
    bool enqueueConsumeReady(uint32_t, const VerifiedHandoff&, uint64_t) noexcept override { return true; }
    bool executeVerifiedLaunch(uint32_t generation, const VerifiedHandoff& handoff, uint64_t expires,
                               const Cancellation&) noexcept override {
        return enqueueVerifiedLaunch(generation, handoff, expires);
    }
    void retireTransportAfterOutcomeRejection(uint32_t) noexcept override {}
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

void startInteractive(HWND window, bool remember = false) {
    const HWND checkbox = button(window, L"Remember Me on this device");
    if (checkbox && remember) SendMessageW(checkbox, BM_SETCHECK, BST_CHECKED, 0);
    click(window, L"Continue securely");
}

VerifiedHandoff validV2Handoff(const StartupController& controller, uint8_t channel, uint64_t published,
                               uint8_t nonce = 1) {
    VerifiedHandoff handoff{1, channel, 200};
    handoff.digest.fill(0x23);
    handoff.nonce.fill(0x45);
    handoff.nonce[0] = nonce;
    handoff.receivedMs = published;
    handoff.validForMs = 60'000;
    handoff.signedExpiryUnixMs = 1'796'070'000'000ULL;
    handoff.publishedMs = published;
    handoff.pipePairId = controller.pipePairId();
    handoff.signedDeadlineMs = published + handoff.validForMs;
    return handoff;
}

HWND makeErrorWindow(StartupController& controller, int code = MOTCHI_STARTUP_ERR_SERVICE_UNAVAILABLE,
                     bool retryable = true) {
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, nullptr, false);
    if (!window) return nullptr;
    startInteractive(window);
    if (controller.failed(controller.generation(),
        {static_cast<uint16_t>(code), retryable, Stage::None}) != EventResult::Applied) {
        DestroyWindow(window);
        return nullptr;
    }
    if (controller.awaitingCleanup()) {
        CHECK(deliverV2Cancelled(controller, fakeClock));
        (void)controller.poll();
        controller.cancellation()->recordHostRetirement(controller.generation());
    }
    refreshStartupWindow(window);
    pumpMessages(window);
    return window;
}

// Resolves the accessible name of a standard control through the Microsoft Active Accessibility
// (MSAA) provider, the same source a screen reader uses.
std::wstring accessibleName(HWND window) {
    IAccessible* accessible = nullptr;
    VARIANT child{};
    child.vt = VT_I4;
    child.lVal = CHILDID_SELF;
    if (FAILED(AccessibleObjectFromWindow(window, static_cast<DWORD>(OBJID_CLIENT), IID_IAccessible,
                                          reinterpret_cast<void**>(&accessible))) ||
        !accessible)
        return {};
    BSTR name = nullptr;
    accessible->get_accName(child, &name);
    std::wstring result = name ? name : L"";
    if (name) SysFreeString(name);
    accessible->Release();
    return result;
}

bool isDefaultButton(HWND window) {
    return (GetWindowLongPtrW(window, GWL_STYLE) & BS_DEFPUSHBUTTON) != 0;
}
}  // namespace

TEST_CASE("startup UI: device session displays only provider-authorized channels") {
    FakeProvider provider;
    now = 0;
    StartupController controller(provider, fakeClock, &provider);
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Remembered, false));
    auto events = std::make_shared<StartupEventQueue>();
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, events, false);
    CHECK(window != nullptr);
    ProviderEvent authenticated;
    authenticated.kind = EventKind::DeviceAuthenticated;
    authenticated.generation = controller.generation();
    authenticated.pipePairId = controller.pipePairId();
    authenticated.channels[0] = MOTCHI_STARTUP_CHANNEL_STABLE;
    authenticated.channels[1] = MOTCHI_STARTUP_CHANNEL_DEV;
    authenticated.channelCount = 2;
    authenticated.authenticationMode = AuthenticationResultMode::ExistingDeviceSession;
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
    CHECK(deliverV2Cancelled(controller, fakeClock));
    CHECK(controller.cancellation()->acknowledged(controller.generation()));
    controller.cancellation()->recordHostRetirement(controller.generation());
    (void)controller.poll();
    refreshStartupWindow(window);
    pumpMessages(window);
    CHECK(!IsWindow(window));
}

TEST_CASE("startup UI: a pending pair resumes remembered authorization without a click") {
    FakeProvider provider;
    provider.pairReady = false;
    now = 100;
    StartupController controller(provider, fakeClock, &provider);
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Remembered, false));
    auto events = std::make_shared<StartupEventQueue>();
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, events, false);
    CHECK(window != nullptr);
    if (!window) return;
    CHECK(controller.view() == View::AwaitingPair);
    CHECK(controller.generation() == 0);
    CHECK(provider.authCalls == 0);
    const HWND primary = button(window, L"Continue securely");
    CHECK(primary != nullptr);
    CHECK((GetWindowLongPtrW(primary, GWL_STYLE) & WS_VISIBLE) == 0);
    click(window, L"Continue securely");
    CHECK(controller.authenticationRequestMode() == AuthenticationRequestMode::Remembered);
    CHECK(provider.authCalls == 0);

    provider.pairReady = true;
    SendMessageW(window, WM_TIMER, 1, 0);
    CHECK(controller.view() == View::Authenticating);
    CHECK(controller.generation() == 1);
    CHECK(provider.authCalls == 1);
    CHECK(provider.authMode == AuthenticationRequestMode::Remembered);
    CHECK(!provider.remember);
    ProviderEvent grants;
    grants.kind = EventKind::DeviceAuthenticated;
    grants.generation = controller.generation();
    grants.pipePairId = controller.pipePairId();
    grants.authenticationMode = AuthenticationResultMode::ExistingDeviceSession;
    grants.channelCount = 1;
    grants.channels[0] = MOTCHI_STARTUP_CHANNEL_STABLE;
    CHECK(events->post(grants));
    pumpMessages(window);
    CHECK(controller.view() == View::SelectBuild);
    CHECK(controller.usedDeviceSession());
    CHECK(provider.authCalls == 1);
    DestroyWindow(window);
}

TEST_CASE("startup UI: Retry resets a previously selected Beta with identical fresh grants") {
    FakeProvider provider;
    now = 100;
    StartupController controller(provider, fakeClock, &provider);
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, {}, false);
    CHECK(window != nullptr);
    startInteractive(window);
    constexpr std::array<uint8_t, 2> grants{MOTCHI_STARTUP_CHANNEL_STABLE, MOTCHI_STARTUP_CHANNEL_BETA};
    CHECK(controller.deviceAuthenticated(controller.generation(), grants,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    refreshStartupWindow(window);
    pumpMessages(window);
    ChildLookup lookup{L"ComboBox"};
    EnumChildWindows(window, findChild, reinterpret_cast<LPARAM>(&lookup));
    CHECK(lookup.found != nullptr);
    CHECK(SendMessageW(lookup.found, CB_SETCURSEL, 1, 0) == 1);
    refreshStartupWindow(window);
    pumpMessages(window);
    CHECK(SendMessageW(lookup.found, CB_GETCURSEL, 0, 0) == 1);
    click(window, L"Start fresh build");
    CHECK(provider.selected == MOTCHI_STARTUP_CHANNEL_BETA);
    const auto generation = controller.generation();
    CHECK(controller.failed(generation, {MOTCHI_STARTUP_ERR_NETWORK_TIMEOUT, true, Stage::None}) ==
        EventResult::Applied);
    controller.cancellation()->recordHelperRetirement(generation);
    controller.cancellation()->recordHostRetirement(generation);
    refreshStartupWindow(window);
    pumpMessages(window);
    CHECK(IsWindowEnabled(button(window, L"Retry")));
    click(window, L"Retry");
    CHECK(controller.view() == View::Authenticating);
    CHECK(controller.deviceAuthenticated(controller.generation(), grants,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    refreshStartupWindow(window);
    pumpMessages(window);
    CHECK(SendMessageW(lookup.found, CB_GETCURSEL, 0, 0) == 0);
    click(window, L"Start fresh build");
    CHECK(provider.selected == MOTCHI_STARTUP_CHANNEL_STABLE);
    DestroyWindow(window);
}

TEST_CASE("startup UI: Remember Me defaults off and an explicit choice is sent as typed auth data") {
    FakeProvider provider;
    now = 0;
    StartupController controller(provider, fakeClock, &provider);
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, {}, false);
    CHECK(window != nullptr);
    CHECK(controller.view() == View::Dormant);
    CHECK(!controller.rememberRequested());
    startInteractive(window, true);
    CHECK(controller.view() == View::Authenticating);
    CHECK(controller.authenticationRequestMode() == AuthenticationRequestMode::Interactive);
    CHECK(controller.rememberRequested());
    CHECK(provider.authMode == AuthenticationRequestMode::Interactive);
    CHECK(provider.remember);
    SendMessageW(window, WM_CLOSE, 0, 0);
    arbitrateHostAndRefresh(window, controller);
    CHECK(deliverV2Cancelled(controller, fakeClock));
    CHECK(controller.cancellation()->acknowledged(controller.generation()));
    controller.cancellation()->recordHostRetirement(controller.generation());
    (void)controller.poll();
    refreshStartupWindow(window);
    pumpMessages(window);
    CHECK(!IsWindow(window));
}

TEST_CASE("startup UI: remembered sign-in requests Remembered without remember and ignores the checkbox") {
    FakeProvider provider;
    now = 100;
    StartupController controller(provider, fakeClock, &provider);
    // The standalone shell presets Interactive, so the remembered action is available in the dormant view.
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, {}, false);
    CHECK(window != nullptr);
    if (!window) return;
    CHECK(controller.view() == View::Dormant);
    const HWND rememberedButton = button(window, L"Use remembered sign-in");
    CHECK(rememberedButton != nullptr);
    CHECK(rememberedButton && (GetWindowLongPtrW(rememberedButton, GWL_STYLE) & WS_VISIBLE) != 0);
    CHECK(rememberedButton && IsWindowEnabled(rememberedButton));
    const HWND checkbox = button(window, L"Remember Me on this device");
    CHECK(checkbox != nullptr);
    if (checkbox) SendMessageW(checkbox, BM_SETCHECK, BST_CHECKED, 0);
    click(window, L"Use remembered sign-in");
    CHECK(controller.view() == View::Authenticating);
    CHECK(controller.authenticationRequestMode() == AuthenticationRequestMode::Remembered);
    CHECK(!controller.rememberRequested());
    CHECK(provider.authCalls == 1);
    CHECK(provider.authMode == AuthenticationRequestMode::Remembered);
    CHECK(!provider.remember);
    CHECK(rememberedButton && (GetWindowLongPtrW(rememberedButton, GWL_STYLE) & WS_VISIBLE) == 0);
    SendMessageW(window, WM_CLOSE, 0, 0);
    arbitrateHostAndRefresh(window, controller);
    CHECK(deliverV2Cancelled(controller, fakeClock));
    CHECK(controller.cancellation()->acknowledged(controller.generation()));
    controller.cancellation()->recordHostRetirement(controller.generation());
    (void)controller.poll();
    refreshStartupWindow(window);
    pumpMessages(window);
    CHECK(!IsWindow(window));
}

TEST_CASE("startup UI: remembered sign-in is keyboard reachable in tab order and activates on Space") {
    FakeProvider provider;
    now = 100;
    StartupController controller(provider, fakeClock, &provider);
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, {}, false);
    CHECK(window != nullptr);
    if (!window) return;
    const HWND checkbox = button(window, L"Remember Me on this device");
    const HWND rememberedButton = button(window, L"Use remembered sign-in");
    const HWND primary = button(window, L"Continue securely");
    CHECK(checkbox && rememberedButton && primary);
    if (!checkbox || !rememberedButton || !primary) {
        DestroyWindow(window);
        return;
    }
    // The dormant view's tab stops are the checkbox, the remembered action, then the primary action.
    const std::vector<int> expectedOrder{GetDlgCtrlID(checkbox), GetDlgCtrlID(rememberedButton), GetDlgCtrlID(primary)};
    std::vector<int> tabOrder;
    const HWND first = GetNextDlgTabItem(window, nullptr, FALSE);
    HWND item = first;
    while (item && tabOrder.size() < 16) {
        if (item == checkbox || item == rememberedButton || item == primary) tabOrder.push_back(GetDlgCtrlID(item));
        item = GetNextDlgTabItem(window, item, FALSE);
        if (item == first) break;
    }
    CHECK(tabOrder == expectedOrder);
    SetFocus(rememberedButton);
    CHECK(GetFocus() == rememberedButton);
    // Space is the standard push-button activation key: it presses the focused control, not the default one.
    MSG space{};
    space.hwnd = rememberedButton;
    space.message = WM_KEYDOWN;
    space.wParam = VK_SPACE;
    space.lParam = 1;
    CHECK(processStartupMessage(window, &space));
    MSG spaceUp{};
    spaceUp.hwnd = rememberedButton;
    spaceUp.message = WM_KEYUP;
    spaceUp.wParam = VK_SPACE;
    spaceUp.lParam = 1;
    CHECK(processStartupMessage(window, &spaceUp));
    CHECK(controller.view() == View::Authenticating);
    CHECK(controller.authenticationRequestMode() == AuthenticationRequestMode::Remembered);
    CHECK(provider.authMode == AuthenticationRequestMode::Remembered);
    CHECK(!provider.remember);
    SendMessageW(window, WM_CLOSE, 0, 0);
    arbitrateHostAndRefresh(window, controller);
    CHECK(deliverV2Cancelled(controller, fakeClock));
    CHECK(controller.cancellation()->acknowledged(controller.generation()));
    controller.cancellation()->recordHostRetirement(controller.generation());
    (void)controller.poll();
    refreshStartupWindow(window);
    pumpMessages(window);
    CHECK(!IsWindow(window));
}

TEST_CASE("startup UI: Enter on the focused remembered button never starts interactive sign-in") {
    FakeProvider provider;
    now = 100;
    StartupController controller(provider, fakeClock, &provider);
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, {}, false);
    CHECK(window != nullptr);
    if (!window) return;
    const HWND rememberedButton = button(window, L"Use remembered sign-in");
    CHECK(rememberedButton != nullptr);
    if (!rememberedButton) { DestroyWindow(window); return; }
    SetFocus(rememberedButton);
    MSG enter{};
    enter.hwnd = rememberedButton;
    enter.message = WM_KEYDOWN;
    enter.wParam = VK_RETURN;
    enter.lParam = 1;
    CHECK(processStartupMessage(window, &enter));
    CHECK(controller.authenticationRequestMode() == AuthenticationRequestMode::Remembered);
    CHECK(provider.authMode == AuthenticationRequestMode::Remembered);
    CHECK(!provider.remember);
    DestroyWindow(window);
}

TEST_CASE("startup UI: remembered sign-in is hidden outside the Interactive dormant view") {
    FakeProvider provider;
    provider.pairReady = false;
    now = 100;
    StartupController controller(provider, fakeClock, &provider);
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Remembered, false));
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, {}, false);
    CHECK(window != nullptr);
    if (!window) return;
    CHECK(controller.view() == View::AwaitingPair);
    const HWND rememberedButton = button(window, L"Use remembered sign-in");
    CHECK(rememberedButton != nullptr);
    CHECK(rememberedButton && (GetWindowLongPtrW(rememberedButton, GWL_STYLE) & WS_VISIBLE) == 0);
    DestroyWindow(window);
    // The error view after a failed interactive attempt must not offer the remembered action either.
    FakeProvider errorProvider;
    now = 0;
    StartupController errorController(errorProvider, fakeClock, &errorProvider);
    HWND errorWindow = makeErrorWindow(errorController);
    CHECK(errorWindow != nullptr);
    if (!errorWindow) return;
    const HWND hidden = button(errorWindow, L"Use remembered sign-in");
    CHECK(hidden != nullptr);
    CHECK(hidden && (GetWindowLongPtrW(hidden, GWL_STYLE) & WS_VISIBLE) == 0);
    SendMessageW(errorWindow, WM_CLOSE, 0, 0);
    arbitrateHostAndRefresh(errorWindow, errorController);
}

TEST_CASE("startup UI: a failed remembered attempt returns through Retry to an Interactive request") {
    FakeProvider provider;
    now = 100;
    StartupController controller(provider, fakeClock, &provider);
    CHECK(controller.setAuthenticationRequest(AuthenticationRequestMode::Interactive, false));
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, {}, false);
    CHECK(window != nullptr);
    if (!window) return;
    click(window, L"Use remembered sign-in");
    if (controller.view() != View::Authenticating) {
        DestroyWindow(window);
        return;
    }
    CHECK(provider.authMode == AuthenticationRequestMode::Remembered);
    const auto generation = controller.generation();
    CHECK(controller.failed(generation, {MOTCHI_STARTUP_ERR_AUTHENTICATION_FAILED, true, Stage::None}) ==
        EventResult::Applied);
    controller.cancellation()->recordHelperRetirement(generation);
    controller.cancellation()->recordHostRetirement(generation);
    refreshStartupWindow(window);
    pumpMessages(window);
    CHECK(controller.view() == View::Error);
    CHECK(controller.authenticationRequestMode() == AuthenticationRequestMode::Interactive);
    CHECK(IsWindowEnabled(button(window, L"Retry")));
    click(window, L"Retry");
    CHECK(controller.view() == View::Authenticating);
    CHECK(controller.authenticationRequestMode() == AuthenticationRequestMode::Interactive);
    CHECK(provider.authMode == AuthenticationRequestMode::Interactive);
    CHECK(!provider.remember);
    CHECK(provider.authCalls == 2);
    DestroyWindow(window);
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

TEST_CASE("startup UI: every V2 error class exposes only the three actions and sanitized text") {
    constexpr std::array<std::pair<int, bool>, 28> errors{{
        {101, false}, {102, false}, {201, false}, {301, true}, {302, true}, {401, false}, {402, false},
        {501, true}, {502, false}, {503, true}, {504, false}, {505, false}, {506, true}, {601, true},
        {602, true}, {603, false}, {701, false}, {702, false}, {703, false}, {704, false}, {801, true},
        {802, true}, {803, true}, {901, true}, {902, false}, {903, true}, {904, true}, {1001, false},
    }};
    for (const auto [code, retryable] : errors) {
        FakeProvider provider;
        now = 1;
        StartupController controller(provider, fakeClock, &provider);
        HWND window = makeErrorWindow(controller, code, retryable);
        CHECK(window != nullptr);
        if (!window) continue;
        Controls controls;
        EnumChildWindows(window, inspect, reinterpret_cast<LPARAM>(&controls));
        CHECK(controls.visibleButtons == 3);
        CHECK(controls.retry && controls.continueWithout && controls.exit);
        CHECK(controls.visibleEdits == 0);
        CHECK((IsWindowEnabled(button(window, L"Retry")) != FALSE) == retryable);
        std::optional<std::wstring_view> expected;
        switch (code) {
            case 301: expected = L"Discord sign-in or device authorization failed."; break;
            case 302: expected = L"Discord authorization expired. Startup will clean up before fresh sign-in."; break;
            case 601:
            case 602: expected = L"Motchi could not connect. Check your connection and retry."; break;
        }
        bool expectedMessageRendered = false;
        for (HWND child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
            wchar_t caption[256]{};
            GetWindowTextW(child, caption, static_cast<int>(std::size(caption)));
            const std::wstring text(caption);
            if (const auto newline = text.find(L'\n'); expected && newline != std::wstring::npos)
                expectedMessageRendered = std::wstring_view(text).substr(0, newline) == *expected;
            CHECK(text.find(L"token") == std::wstring::npos);
            CHECK(text.find(L"oauth") == std::wstring::npos);
            CHECK(text.find(L"nonce") == std::wstring::npos);
            CHECK(text.find(L"proof") == std::wstring::npos);
            CHECK(text.find(L"code=") == std::wstring::npos);
        }
        if (expected) CHECK(expectedMessageRendered);
        SendMessageW(window, WM_CLOSE, 0, 0);
        arbitrateHostAndRefresh(window, controller);
    }
}

TEST_CASE(kForegroundComboCase) {
    now = 0;
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, {}, true);
    CHECK(window != nullptr);
    startInteractive(window);
    if (!window) return;
    constexpr std::array<uint8_t, 2> channels{MOTCHI_STARTUP_CHANNEL_STABLE, MOTCHI_STARTUP_CHANNEL_DEV};
    CHECK(controller.deviceAuthenticated(controller.generation(), channels,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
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

TEST_CASE("startup UI: a Continue click at the deadline still resumes vanilla Minecraft") {
    now = 0;
    FakeProvider provider;
    StartupController controller(provider, fakeClock);
    HWND window = makeErrorWindow(controller);
    CHECK(window != nullptr);
    now = kOverallStartupDeadlineMs;
    click(window, L"Continue without Motchi");
    arbitrateHostAndRefresh(window, controller);
    CHECK(controller.outcome() == HostOutcome::ContinueWithoutMotchi);
    CHECK(!IsWindow(window));
}

TEST_CASE("startup UI: destruction cancels and detaches while the adapter still owns cleanup") {
    for (const bool destroyOwner : {false, true}) {
        now = 1;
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
            startInteractive(window);
            event.generation = controller.generation();
            CHECK(events->post(event));
            CHECK(DestroyWindow(destroyOwner ? owner : window));
            CHECK(!IsWindow(window));
            CHECK(controller.hostOutcome() == HostOutcome::AbortMinecraftStartup);
            (void)controller.poll();
            CHECK(controller.awaitingCleanup());
            CHECK(cancel->requestedGeneration() == event.generation);
            CHECK(!events->post(event));
        }
        CHECK(!cancel->acknowledge(event.generation));
    }
}

TEST_CASE("startup UI: close waits for matching cleanup or the bounded deadline") {
    for (const bool acknowledge : {false, true}) {
        now = 0;
        FakeProvider provider;
        StartupController controller(provider, fakeClock);
        HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, {}, false);
        CHECK(window != nullptr);
        startInteractive(window);
        SendMessageW(window, WM_CLOSE, 0, 0);
        CHECK(IsWindow(window));
        CHECK(controller.hostOutcome() == HostOutcome::AbortMinecraftStartup);
        (void)controller.poll();
        if (acknowledge) {
            CHECK(controller.cancelled(controller.generation() + 1) == EventResult::Invalid);
            CHECK(deliverV2Cancelled(controller, fakeClock));
            CHECK(controller.cancellation()->acknowledged(controller.generation()));
            controller.cancellation()->recordHostRetirement(controller.generation());
            (void)controller.poll();
            CHECK(!controller.awaitingCleanup());
        } else {
            now = kCleanupDeadlineMs - 1;
            refreshStartupWindow(window);
            pumpMessages(window);
            CHECK(IsWindow(window));
            ++now;
            (void)controller.poll();
            CHECK(!controller.awaitingCleanup());
        }
        (void)controller.poll();
        refreshStartupWindow(window);
        pumpMessages(window);
        CHECK(controller.outcome() == HostOutcome::AbortMinecraftStartup);
        CHECK(!controller.awaitingCleanup());
        CHECK(controller.view() == View::Terminal);
        CHECK(!IsWindow(window));
    }
}

TEST_CASE("startup UI: queued runtime readiness obeys the deadline and closes on timely success") {
    for (const bool expired : {false, true}) {
        now = 1;
        FakeProvider provider;
        StartupController controller(provider, fakeClock, &provider);
        auto events = std::make_shared<StartupEventQueue>();
        HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, events, false);
        CHECK(window != nullptr);
        startInteractive(window);
        constexpr std::array<uint8_t, 1> channels{MOTCHI_STARTUP_CHANNEL_STABLE};
        CHECK(controller.deviceAuthenticated(controller.generation(), channels,
            AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
        CHECK(controller.selectBuild(channels[0]));
        const auto generation = controller.generation();
        events->setGenerationFloor(generation);
        CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
        CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
        CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
        now = 60'001;
        VerifiedHandoff handoff = validV2Handoff(controller, channels[0], now, 41);
        CHECK(controller.artifactVerified(generation, handoff) == EventResult::Applied);
        CHECK(provider.dispatchConsumeReady(*events));
        ProviderEvent consumed;
        consumed.kind = EventKind::ReadyConsumed;
        consumed.generation = generation;
        consumed.pipePairId = controller.pipePairId();
        consumed.nonce = handoff.nonce;
        consumed.custody = {generation, handoff.nonce, handoff.pipePairId, 43};
        CHECK(events->post(consumed));
        if (!expired) {
            pumpMessages(window);
            CHECK(provider.dispatchVerifiedLaunch());
        }
        CHECK(events->postRuntimeResult(generation, handoff.nonce, true));
        now = 1 + kOverallStartupDeadlineMs - (expired ? 0u : 1u);
        pumpMessages(window);
        arbitrateHostAndRefresh(window, controller);
        CHECK(controller.outcome() == (expired ? HostOutcome::ContinueWithoutMotchi : HostOutcome::MotchiReady));
        CHECK(provider.launches == (expired ? 0u : 1u));
        CHECK(controller.cancellation()->requestedGeneration() == (expired ? generation : 0));
        if (expired) {
            // At deadline equality the cleanup window is already exhausted, so the HWND closes
            // before the late ACK can be observed. Assert closure, late-ACK rejection and no launch.
            CHECK(!IsWindow(window));
            CHECK(controller.cancelled(generation) == EventResult::Late);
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
    startInteractive(window);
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
    CHECK(controller.deviceAuthenticated(controller.generation(), channels,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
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

TEST_CASE("startup UI: the dialog default action follows the enabled Retry state") {
    // Non-retryable error: Retry is disabled and Continue is the default action.
    {
        FakeProvider provider;
        now = 0;
        StartupController controller(provider, fakeClock, &provider);
        HWND window = makeErrorWindow(controller, MOTCHI_STARTUP_ERR_PROTOCOL_VIOLATION, false);
        CHECK(window != nullptr);
        CHECK(!IsWindowEnabled(button(window, L"Retry")));
        const LRESULT defid = SendMessageW(window, DM_GETDEFID, 0, 0);
        CHECK(HIWORD(defid) == DC_HASDEFID);
        wchar_t caption[64]{};
        GetWindowTextW(GetDlgItem(window, static_cast<int>(LOWORD(defid))), caption,
                       static_cast<int>(std::size(caption)));
        CHECK(wcscmp(caption, L"Continue without Motchi") == 0);
        DestroyWindow(window);
    }
    // Retryable error: Retry is the default action.
    {
        FakeProvider provider;
        now = 0;
        StartupController controller(provider, fakeClock, &provider);
        HWND window = makeErrorWindow(controller);
        CHECK(window != nullptr);
        CHECK(IsWindowEnabled(button(window, L"Retry")));
        const LRESULT defid = SendMessageW(window, DM_GETDEFID, 0, 0);
        wchar_t caption[64]{};
        GetWindowTextW(GetDlgItem(window, static_cast<int>(LOWORD(defid))), caption,
                       static_cast<int>(std::size(caption)));
        CHECK(wcscmp(caption, L"Retry") == 0);
        DestroyWindow(window);
    }
}

TEST_CASE("startup UI: injected handoff secrets never appear in window text") {
    now = 0;
    FakeProvider provider;
    StartupController controller(provider, fakeClock, &provider);
    HWND window = createStartupWindow(GetModuleHandleW(nullptr), &controller, nullptr, {}, false);
    CHECK(window != nullptr);
    startInteractive(window);
    constexpr std::array<uint8_t, 1> channels{MOTCHI_STARTUP_CHANNEL_STABLE};
    CHECK(controller.deviceAuthenticated(controller.generation(), channels,
        AuthenticationResultMode::BrowserFlowCompleted) == EventResult::Applied);
    CHECK(controller.selectBuild(channels[0]));
    const auto generation = controller.generation();
    CHECK(controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::Download, 1, 1}) == EventResult::Applied);
    CHECK(controller.progress(generation, {Stage::VerifyArtifact, 1, 1}) == EventResult::Applied);
    now = 1;
    auto handoff = validV2Handoff(controller, channels[0], now, 99);
    handoff.digest.fill(0x5A);
    handoff.nonce.fill(0x3C);
    CHECK(controller.artifactOffered(generation, handoff) == EventResult::Applied);
    refreshStartupWindow(window);
    pumpMessages(window);
    // The provider-injected digest/nonce bytes must never leak into any control caption; the
    // only provider data rendered is the sanitized channel name and static status text.
    for (HWND child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        wchar_t caption[256]{};
        GetWindowTextW(child, caption, static_cast<int>(std::size(caption)));
        const std::wstring text(caption);
        CHECK(text.find(L"5A5A") == std::wstring::npos);
        CHECK(text.find(L"3C3C") == std::wstring::npos);
        CHECK(text.find(L"5a5a") == std::wstring::npos);
        CHECK(text.find(L"3c3c") == std::wstring::npos);
    }
    DestroyWindow(window);
}

TEST_CASE("startup UI: accessible names, tab order, and default styling agree through MSAA") {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    // Non-retryable error: Retry is disabled and Continue is the default action.
    {
        FakeProvider provider;
        now = 0;
        StartupController controller(provider, fakeClock, &provider);
        HWND window = makeErrorWindow(controller, MOTCHI_STARTUP_ERR_PROTOCOL_VIOLATION, false);
        CHECK(window != nullptr);
        const HWND retry = button(window, L"Retry");
        const HWND cont = button(window, L"Continue without Motchi");
        const HWND exit = button(window, L"Exit");
        CHECK(retry && cont && exit);
        CHECK(accessibleName(retry) == L"Retry");
        CHECK(accessibleName(cont) == L"Continue without Motchi");
        CHECK(accessibleName(exit) == L"Exit");
        CHECK(!IsWindowEnabled(retry));
        CHECK(isDefaultButton(cont));
        CHECK(!isDefaultButton(retry));
        const LRESULT defid = SendMessageW(window, DM_GETDEFID, 0, 0);
        CHECK(HIWORD(defid) == DC_HASDEFID);
        CHECK(LOWORD(defid) == GetDlgCtrlID(cont));
        const std::vector<int> expectedOrder{GetDlgCtrlID(cont), GetDlgCtrlID(exit)};
        const auto tabCycle = [&] {
            std::vector<int> order;
            HWND first = GetNextDlgTabItem(window, nullptr, FALSE);
            HWND item = first;
            if (!first) return order;
            do {
                order.push_back(GetDlgCtrlID(item));
                item = GetNextDlgTabItem(window, item, FALSE);
            } while (item && item != first && order.size() <= 16);
            return order;
        };
        for (const UINT dpi : {96u, 144u}) {
            RECT suggested{0, 0, MulDiv(600, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI),
                           MulDiv(630, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI)};
            SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&suggested));
            pumpMessages(window);
            const auto order = tabCycle();
            CHECK(order == expectedOrder);
            CHECK(std::find(order.begin(), order.end(), GetDlgCtrlID(retry)) == order.end());
            CHECK(!IsWindowEnabled(retry));
        }
        DestroyWindow(window);
    }
    // Retryable error: Retry is the default action, and a DPI change keeps names and styling.
    {
        FakeProvider provider;
        now = 0;
        StartupController controller(provider, fakeClock, &provider);
        HWND window = makeErrorWindow(controller);
        CHECK(window != nullptr);
        const HWND retry = button(window, L"Retry");
        const HWND cont = button(window, L"Continue without Motchi");
        CHECK(retry && cont);
        CHECK(IsWindowEnabled(retry));
        CHECK(isDefaultButton(retry));
        CHECK(!isDefaultButton(cont));
        const LRESULT defid = SendMessageW(window, DM_GETDEFID, 0, 0);
        CHECK(LOWORD(defid) == GetDlgCtrlID(retry));
        const auto tabCycle = [&] {
            std::vector<int> order;
            HWND first = GetNextDlgTabItem(window, nullptr, FALSE);
            HWND item = first;
            if (!first) return order;
            do {
                order.push_back(GetDlgCtrlID(item));
                item = GetNextDlgTabItem(window, item, FALSE);
            } while (item && item != first && order.size() <= 16);
            return order;
        };
        const std::vector<int> expectedOrder{GetDlgCtrlID(retry), GetDlgCtrlID(cont), GetDlgCtrlID(button(window, L"Exit"))};
        for (const UINT dpi : {96u, 144u}) {
            RECT suggested{0, 0, MulDiv(600, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI),
                           MulDiv(630, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI)};
            SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&suggested));
            pumpMessages(window);
            CHECK(accessibleName(retry) == L"Retry");
            CHECK(accessibleName(cont) == L"Continue without Motchi");
            CHECK(isDefaultButton(retry));
            CHECK(tabCycle() == expectedOrder);
            RECT retryRect{};
            GetWindowRect(retry, &retryRect);
            CHECK((retryRect.right - retryRect.left) == MulDiv(104, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI));
        }
        DestroyWindow(window);
    }
    if (SUCCEEDED(com)) CoUninitialize();
}

int main(int argc, char** argv) {
    if (argc == 2) {
        const std::string_view option(argv[1]);
        if (option != "--headless" && option != "--foreground-only") return 2;
        const bool foregroundOnly = option == "--foreground-only";
        std::erase_if(motchi::test::cases(), [foregroundOnly](const motchi::test::Case& test) {
            const bool foregroundCase = std::string_view(test.name) == kForegroundComboCase;
            return foregroundCase != foregroundOnly;
        });
    } else if (argc != 1) {
        return 2;
    }
    return motchi::test::runAll();
}
