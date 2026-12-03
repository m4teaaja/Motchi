// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/platform/win32.h"
#include <dwmapi.h>
#include <winioctl.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include "motchi/core/scope_exit.h"
#include "motchi/config/config_store.h"
#include "motchi/host/session.h"
#include "motchi/model/demo_modules.h"
#include "motchi/platform/clock.h"
#include "motchi/platform/utf16.h"
#include "motchi/platform/unique_handle.h"
#include "motchi/runtime_v1_reference.h"
#include "pixel_parity.h"

namespace {
using motchi::core::Clock;
using namespace motchi::host::visual;
constexpr int kWidth = 960;
constexpr int kHeight = 640;
constexpr uint32_t kBackground = 0x1a1b21;
constexpr wchar_t kClass[] = L"MotchiHostVisualTest";
enum class Scenario { InitClose, Hidden, Pixels };

// Read the composed physical client area, including the renderer's DComp layer.
std::optional<Capture> capture(HWND window, uint64_t sampleIndex, bool& lostForeground,
                               uint64_t& displayedFrame, HRESULT& timingStatus) {
    POINT origin{};
    lostForeground = GetForegroundWindow() != window;
    if (lostForeground || !ClientToScreen(window, &origin)) return {};
    DWM_TIMING_INFO timing{};
    timing.cbSize = sizeof(timing);
    timingStatus = DwmGetCompositionTimingInfo(nullptr, &timing);
    displayedFrame = SUCCEEDED(timingStatus) ? timing.cFrameDisplayed : 0;
    HDC screen = GetDC(nullptr);
    if (!screen) return {};
    motchi::ScopeExit release([screen] { ReleaseDC(nullptr, screen); });
    HDC memory = CreateCompatibleDC(screen);
    if (!memory) return {};
    motchi::ScopeExit deleteDc([memory] { DeleteDC(memory); });
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = kWidth;
    info.bmiHeader.biHeight = -kHeight;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap) return {};
    motchi::ScopeExit deleteBitmap([bitmap] { DeleteObject(bitmap); });
    const auto old = SelectObject(memory, bitmap);
    motchi::ScopeExit deselect([memory, old] { SelectObject(memory, old); });
    if (!BitBlt(memory, 0, 0, kWidth, kHeight, screen, origin.x, origin.y, SRCCOPY | CAPTUREBLT) ||
        !GdiFlush()) return {};
    const auto* pixels = static_cast<const uint32_t*>(bits);
    Image image(pixels, pixels + kWidth * kHeight);
    for (auto& pixel : image) pixel &= 0x00ffffffu;
    lostForeground = GetForegroundWindow() != window;
    if (lostForeground) return {};
    return Capture{std::move(image), displayedFrame, sampleIndex, Scene::OpenWithHud, Clock::nanoseconds()};
}

bool writeImage(const std::filesystem::path& path, const Image& image) {
    std::ofstream output(path, std::ios::binary);
    output << "P6\n" << kWidth << ' ' << kHeight << "\n255\n";
    for (const uint32_t pixel : image) {
        const char rgb[] = {static_cast<char>(pixel >> 16), static_cast<char>(pixel >> 8), static_cast<char>(pixel)};
        output.write(rgb, sizeof(rgb));
    }
    output.flush();
    return output.good();
}

bool cleanupScratchRoot(const std::filesystem::path& root) {
    std::error_code error;
    std::filesystem::remove_all(root, error);
    if (error) {
        std::printf("FAIL scratch data-root cleanup: %s\n", error.message().c_str());
        return false;
    }
    const bool remains = std::filesystem::exists(root, error);
    if (error || remains) {
        std::printf("FAIL scratch data-root remains after cleanup (query_error=%d)\n",
                    error ? error.value() : 0);
        return false;
    }
    return true;
}

struct Window final : motchi::host::WindowPort {
    HWND handle = nullptr;
    int closes = 0;
    int acquires = 0;
    int restores = 0;
    bool acquireCapture() noexcept override {
        if (GetForegroundWindow() != handle || GetCapture()) return false;
        SetCapture(handle);
        if (GetCapture() != handle) return false;
        ++acquires;
        return true;
    }
    void restoreCapture() noexcept override {
        ++restores;
        if (GetCapture() == handle) ReleaseCapture();
    }
    void closeWindow() noexcept override {
        ++closes;
        DestroyWindow(handle);
        handle = nullptr;
    }
};

bool until(uint64_t deadline, const auto& tick) {
    while (Clock::nanoseconds() < deadline) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        if (tick()) return true;
        MsgWaitForMultipleObjectsEx(0, nullptr, 16, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    return false;
}

struct OverlaySearch {
    HWND target;
    HWND found = nullptr;
};

BOOL CALLBACK findPresentedOverlay(HWND window, LPARAM context) {
    auto& search = *reinterpret_cast<OverlaySearch*>(context);
    wchar_t name[64]{};
    if (GetWindow(window, GW_OWNER) == search.target && IsWindowVisible(window) &&
        GetClassNameW(window, name, static_cast<int>(std::size(name))) &&
        std::wstring_view(name) == L"MotchiOverlayWindow") {
        search.found = window;
        return FALSE;
    }
    return TRUE;
}

// S02 shows the owned overlay only after Renderer::endFrame succeeds.
HWND presented(HWND window) {
    OverlaySearch search{window};
    EnumWindows(findPresentedOverlay, reinterpret_cast<LPARAM>(&search));
    return search.found;
}

bool coversClient(HWND overlay, HWND target, RECT& overlayBounds, RECT& targetBounds) {
    overlayBounds = {};
    targetBounds = {};
    POINT origin{};
    RECT client{};
    if (!ClientToScreen(target, &origin) || !GetClientRect(target, &client)) return false;
    targetBounds = {origin.x, origin.y, origin.x + client.right, origin.y + client.bottom};
    return overlay && GetWindowRect(overlay, &overlayBounds) && EqualRect(&overlayBounds, &targetBounds);
}

void printDifference(const char* label, const std::optional<Difference>& diff) {
    if (diff && diff->count) {
        std::printf("%s differing_pixels=%zu bbox=(%zu,%zu)-(%zu,%zu)\n",
                    label, diff->count, diff->left, diff->top, diff->right, diff->bottom);
    } else {
        std::printf("%s differing_pixels=%s bbox=none\n", label, diff ? "0" : "unavailable");
    }
}

bool seedCaptureSettings(const std::filesystem::path& path) {
    auto root = motchi::config::ScopedRoot::make(path);
    if (!root) return false;
    motchi::app::ModuleRegistry registry;
    motchi::app::registerModules(registry, {});
    using namespace motchi::app::client_ids;
    auto* speed = static_cast<motchi::app::NumberSetting*>(registry.findSetting(kClickGui, kAnimSpeed));
    speed->set(kCaptureAnimationSpeed);
    motchi::app::ConfigStore store(std::move(*root));
    return store.writeNow(motchi::app::ConfigStore::snapshot(registry, {}));
}

struct StopEvidence {
    const motchi_rt_api_v1& api;
    motchi_rt_instance* instance = nullptr;
    std::atomic<unsigned> callbacks{0};
    std::atomic<bool> destroyed{false};
    std::atomic<bool> late{false};
    HANDLE diagnosticEntered = nullptr;
    HANDLE concurrentStop = nullptr;
    std::atomic<bool> stopUnblocked{false};

    void countCallback() noexcept {
        ++callbacks;
        if (destroyed.load()) late.store(true);
    }

    static void MOTCHI_RT_CALL ready(void* context, uint64_t, motchi_rt_status) {
        static_cast<StopEvidence*>(context)->countCallback();
    }

    static void MOTCHI_RT_CALL diagnostic(void* context, const motchi_rt_diagnostic* record) {
        auto& state = *static_cast<StopEvidence*>(context);
        state.countCallback();
        if (state.diagnosticEntered && record->stage == MOTCHI_RT_STAGE_STOP &&
            !state.stopUnblocked.load()) {
            SetEvent(state.diagnosticEntered);
            state.stopUnblocked.store(WaitForSingleObject(state.concurrentStop, 1000) == WAIT_OBJECT_0);
        }
    }
};

int verifyOplockStop(HWND window, const std::filesystem::path& root, const std::string& encoded,
                     bool& cancelledEarly) {
    cancelledEarly = false;
    std::filesystem::create_directories(root);
    const auto config = root / L"config.json";
    std::ofstream(config) << "{\"version\":1}";
    motchi::UniqueHandle file(CreateFileW(config.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
    motchi::UniqueHandle broken(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!file || !broken) {
        std::puts("BLOCKED scratch file or oplock event unavailable");
        return 3;
    }
    OVERLAPPED oplock{};
    oplock.hEvent = broken.get();
    if (DeviceIoControl(file.get(), FSCTL_REQUEST_OPLOCK_LEVEL_1, nullptr, 0, nullptr, 0, nullptr, &oplock) ||
        GetLastError() != ERROR_IO_PENDING) {
        std::printf("BLOCKED filesystem did not grant a Level 1 oplock (%lu)\n", GetLastError());
        return 3;
    }
    const auto cancelLock = [&] {
        if (file) {
            CancelIoEx(file.get(), &oplock);
            DWORD transferred = 0;
            GetOverlappedResult(file.get(), &oplock, &transferred, TRUE);
            file.reset();
        }
    };
    motchi::ScopeExit releaseLock(cancelLock);

    StopEvidence observed{*motchi_runtime_v1_get_api(1)};
    const motchi_rt_host_v1 callbacks{{sizeof(callbacks), 1, 0,
        MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0 | MOTCHI_RT_HOST_CAP_DIAGNOSTIC_SINK, 0, 0},
        &observed, StopEvidence::diagnostic, StopEvidence::ready, nullptr, nullptr};
    const motchi_rt_create_info create{sizeof(create), MOTCHI_RT_PROFILE_STANDALONE_DEV,
        MOTCHI_RT_PLATFORM_WINDOWS_X64, 0, &callbacks, reinterpret_cast<uintptr_t>(window),
        {encoded.data(), static_cast<uint32_t>(encoded.size()), 0}, {}};
    auto& api = observed.api;
    if (api.create(&create, &observed.instance) != MOTCHI_RT_OK) return 1;
    const motchi_rt_init_info init{sizeof(init), 5000, 1};
    const auto initialized = api.initialize(observed.instance, &init);
    const bool readEntered = WaitForSingleObject(broken.get(), 4000) == WAIT_OBJECT_0;
    const auto requested = api.request_stop(observed.instance, MOTCHI_RT_STOP_SURFACE_CLOSING);
    motchi_rt_stop_status status{};
    const auto poll = [&] {
        status.struct_size = sizeof(status);
        return api.poll_stop(observed.instance, &status);
    };
    motchi_rt_status terminal = MOTCHI_RT_PENDING;
    const bool reachedTerminal = readEntered && until(Clock::nanoseconds() + 6'000'000'000ull, [&] {
        terminal = poll();
        return terminal == MOTCHI_RT_OK || terminal == MOTCHI_RT_E_QUIESCENCE_TIMEOUT;
    });
    const bool stoppedEarly = reachedTerminal && terminal == MOTCHI_RT_OK &&
                              status.state == MOTCHI_RT_STATE_STOPPED;
    const bool timedOut = reachedTerminal && terminal == MOTCHI_RT_E_QUIESCENCE_TIMEOUT &&
                          status.state == MOTCHI_RT_STATE_QUARANTINED;
    motchi_rt_instance* competing = nullptr;
    bool competingBusy = false;
    const bool ownedWhileLive = (stoppedEarly || timedOut) && IsWindow(window) &&
                                !motchi_rt_unload_permitted(1, 1);
    if (ownedWhileLive) {
        const auto competingStatus = api.create(&create, &competing);
        if (competingStatus == MOTCHI_RT_OK) {
            std::fputs("FAIL competing runtime created while the stopped instance remained owned\n", stderr);
            std::abort();
        }
        competingBusy = competingStatus == MOTCHI_RT_E_BUSY;
    }
    if (timedOut) {
        const auto destroyWhileQuarantined = api.destroy(observed.instance);
        if (destroyWhileQuarantined != MOTCHI_RT_E_WRONG_STATE) {
            std::fputs("FAIL destroy was not rejected for the quarantined instance\n", stderr);
            std::abort();
        }
    }
    const bool retained = ownedWhileLive && competingBusy;
    if (readEntered) file.reset();  // Closing the oplock handle acknowledges the break and releases the read.
    else cancelLock();
    const bool recovered = stoppedEarly || until(Clock::nanoseconds() + 7'000'000'000ull, [&] {
        terminal = poll();
        return terminal == MOTCHI_RT_OK;
    });
    if (!recovered || status.state != MOTCHI_RT_STATE_STOPPED ||
        api.destroy(observed.instance) != MOTCHI_RT_OK) {
        std::puts("FAIL concrete runtime did not reach STOPPED before destroying callback backing");
        std::abort();
    }
    observed.destroyed.store(true);
    const auto callbackCount = observed.callbacks.load();
    if (initialized != MOTCHI_RT_PENDING || requested != MOTCHI_RT_OK || !readEntered || !reachedTerminal ||
        (!stoppedEarly && !timedOut) || !retained ||
        !IsWindow(window) || observed.late.load() || callbackCount == 0) {
        std::printf("FAIL oplock stop initialized=%d requested=%d read=%d early_stop=%d quarantine=%d "
                    "ownership=%d recovered=%d callbacks=%u\n",
            initialized, requested, readEntered, stoppedEarly, timedOut, retained, recovered, callbackCount);
        return 1;
    }
    auto restart = create;
    const motchi_rt_host_v1 quiet{{sizeof(quiet), 1, 0, MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0, 0, 0},
        &observed, nullptr, StopEvidence::ready, nullptr, nullptr};
    restart.host = &quiet;
    motchi_rt_instance* next = nullptr;
    if (api.create(&restart, &next) != MOTCHI_RT_OK ||
        api.request_stop(next, MOTCHI_RT_STOP_SURFACE_CLOSING) != MOTCHI_RT_OK) return 1;
    status.struct_size = sizeof(status);
    if (api.poll_stop(next, &status) != MOTCHI_RT_OK || api.destroy(next) != MOTCHI_RT_OK) std::abort();
    if (observed.late.load() || observed.callbacks.load() != callbackCount) return 1;
    cancelledEarly = stoppedEarly;
    return 0;
}

struct BlockedReadiness {
    HANDLE entered = nullptr;
    HANDLE release = nullptr;
    std::atomic<unsigned> callbacks{0};
    std::atomic<bool> releaseObserved{false};
    std::atomic<bool> completed{false};
    std::atomic<bool> destroyed{false};
    std::atomic<bool> late{false};

    static void MOTCHI_RT_CALL ready(void* context, uint64_t, motchi_rt_status) {
        auto& self = *static_cast<BlockedReadiness*>(context);
        ++self.callbacks;
        if (self.destroyed.load()) self.late.store(true);
        SetEvent(self.entered);
        self.releaseObserved.store(WaitForSingleObject(self.release, INFINITE) == WAIT_OBJECT_0);
        self.completed.store(true);
        if (self.destroyed.load()) self.late.store(true);
    }
};

int verifyCallbackQuarantine(HWND window, const std::string& encoded) {
    motchi::UniqueHandle entered(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    motchi::UniqueHandle release(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!entered || !release) {
        std::puts("BLOCKED readiness callback gate unavailable");
        return 3;
    }
    BlockedReadiness observed;
    observed.entered = entered.get();
    observed.release = release.get();
    const motchi_rt_host_v1 callbacks{{sizeof(callbacks), 1, 0, MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0,
        0, 0}, &observed, nullptr, BlockedReadiness::ready, nullptr, nullptr};
    const motchi_rt_create_info create{sizeof(create), MOTCHI_RT_PROFILE_STANDALONE_DEV,
        MOTCHI_RT_PLATFORM_WINDOWS_X64, 0, &callbacks, reinterpret_cast<uintptr_t>(window),
        {encoded.data(), static_cast<uint32_t>(encoded.size()), 0}, {}};
    const auto& api = *motchi_runtime_v1_get_api(1);
    motchi_rt_instance* instance = nullptr;
    if (api.create(&create, &instance) != MOTCHI_RT_OK || !instance) return 1;
    const motchi_rt_init_info init{sizeof(init), 10000, 1};
    const auto initialized = api.initialize(instance, &init);
    const bool callbackEntered = initialized == MOTCHI_RT_PENDING &&
        WaitForSingleObject(entered.get(), 11000) == WAIT_OBJECT_0;
    const auto requested = api.request_stop(instance, MOTCHI_RT_STOP_SURFACE_CLOSING);
    motchi_rt_stop_status status{};
    const auto poll = [&] {
        status.struct_size = sizeof(status);
        return api.poll_stop(instance, &status);
    };
    motchi_rt_status terminal = MOTCHI_RT_PENDING;
    const bool gotPollResult = callbackEntered && requested == MOTCHI_RT_OK &&
        until(Clock::nanoseconds() + 6'000'000'000ull, [&] {
            terminal = poll();
            return terminal != MOTCHI_RT_PENDING || status.state != MOTCHI_RT_STATE_STOPPING;
        });
    if (gotPollResult && terminal == MOTCHI_RT_OK) {
        std::fputs("FAIL Runtime reported STOPPED while readiness callback was still blocked\n", stderr);
        std::abort();
    }
    const motchi_rt_status preReleaseStatus = terminal;
    const bool quarantined = gotPollResult && terminal == MOTCHI_RT_E_QUIESCENCE_TIMEOUT &&
        status.state == MOTCHI_RT_STATE_QUARANTINED && !observed.completed.load();
    motchi_rt_instance* competing = nullptr;
    bool retained = false;
    if (quarantined && IsWindow(window) && !motchi_rt_unload_permitted(1, 1)) {
        const auto competingStatus = api.create(&create, &competing);
        if (competingStatus == MOTCHI_RT_OK) {
            std::fputs("FAIL competing runtime created while callback remained quarantined\n", stderr);
            std::abort();
        }
        const auto destroyWhileQuarantined = api.destroy(instance);
        if (destroyWhileQuarantined != MOTCHI_RT_E_WRONG_STATE) {
            std::fputs("FAIL destroy was not rejected while readiness callback was in flight\n", stderr);
            std::abort();
        }
        retained = competingStatus == MOTCHI_RT_E_BUSY;
    }

    SetEvent(release.get());
    bool sawQuarantine = quarantined;
    bool invalidRecoveryPair = false;
    const bool stopped = until(Clock::nanoseconds() + 7'000'000'000ull, [&] {
        terminal = poll();
        if (terminal == MOTCHI_RT_OK && status.state == MOTCHI_RT_STATE_STOPPED) return true;
        if (terminal == MOTCHI_RT_E_QUIESCENCE_TIMEOUT && status.state == MOTCHI_RT_STATE_QUARANTINED) {
            sawQuarantine = true;
            return false;
        }
        if (!sawQuarantine && terminal == MOTCHI_RT_PENDING && status.state == MOTCHI_RT_STATE_STOPPING)
            return false;
        invalidRecoveryPair = true;
        return false;
    });
    const bool callbackCompleted = observed.completed.load() ||
                                   (!callbackEntered && observed.callbacks.load() == 0);
    if (!stopped || !callbackCompleted) {
        std::puts("FAIL callback did not complete before Runtime reported STOPPED");
        std::abort();
    }
    if (api.destroy(instance) != MOTCHI_RT_OK) {
        std::puts("FAIL callback quarantine did not quiesce before destroying callback backing");
        std::abort();
    }
    observed.destroyed.store(true);
    if (!callbackEntered || !retained || !observed.releaseObserved.load() || invalidRecoveryPair ||
        !observed.completed.load() || observed.late.load() ||
        observed.callbacks.load() != 1) {
        std::printf("FAIL callback quarantine entered=%d pre_release_status=%d quarantined=%d retained=%d "
                    "released=%d completed=%d callbacks=%u\n",
            callbackEntered, preReleaseStatus, quarantined, retained, observed.releaseObserved.load(),
            observed.completed.load(), observed.callbacks.load());
        return 1;
    }
    return 0;
}

void MOTCHI_RT_CALL unexpectedReady(void*, uint64_t, motchi_rt_status) {
    std::fputs("FAIL readiness callback on a never-initialized instance\n", stderr);
    std::abort();
}

bool verifyContract(HWND window, const std::string& root) {
    const auto* api = motchi_runtime_v1_get_api(1);
    if (!api || motchi_runtime_v1_get_api(2)) return false;
    const motchi_rt_host_v1 minimal{{sizeof(minimal), 1, 0, MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0, 0, 0},
        nullptr, nullptr, unexpectedReady, nullptr, nullptr};
    const motchi_rt_query_info query{sizeof(query), MOTCHI_RT_PROFILE_STANDALONE_DEV,
        MOTCHI_RT_PLATFORM_WINDOWS_X64, 0, &minimal};
    motchi_rt_query_result negotiated{};
    negotiated.struct_size = sizeof(negotiated);
    if (api->query(&query, &negotiated) != MOTCHI_RT_OK ||
        negotiated.host_capabilities != MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0) return false;
    const auto handle = reinterpret_cast<uintptr_t>(window);
    const motchi_rt_create_info create{sizeof(create), query.profile_id, query.platform_id, 0,
        &minimal, handle, {root.data(), static_cast<uint32_t>(root.size()), 0}, {}};
    motchi_rt_instance* instance = nullptr;
    if (api->create(&create, &instance) != MOTCHI_RT_OK || !instance) return false;
    const motchi_rt_capture_info captureInfo{sizeof(captureInfo), 1, MOTCHI_RT_CAPTURE_RUNTIME, 0};
    const motchi_rt_surface_info mismatch{sizeof(mismatch), 0, 0, 1, kWidth, kHeight, 0, 0, 96, 96};
    const auto capture = api->capture_changed(instance, &captureInfo);
    const auto surface = api->surface_changed(instance, &mismatch);
    motchi_rt_stop_status stop{};
    stop.struct_size = sizeof(stop);
    if (api->request_stop(instance, MOTCHI_RT_STOP_SURFACE_CLOSING) != MOTCHI_RT_OK ||
        api->poll_stop(instance, &stop) != MOTCHI_RT_OK || api->destroy(instance) != MOTCHI_RT_OK) {
        std::fputs("FAIL could not destroy the never-initialized contract fixture\n", stderr);
        std::abort();
    }
    return capture == MOTCHI_RT_E_MISSING_CAPABILITY && surface == MOTCHI_RT_E_SURFACE_MISMATCH;
}

bool verifyStopWithoutSupervisor(HWND window, const std::string& root) {
    const motchi_rt_host_v1 host{{sizeof(host), 1, 0, MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0, 0, 0},
        nullptr, nullptr, unexpectedReady, nullptr, nullptr};
    const motchi_rt_create_info create{sizeof(create), MOTCHI_RT_PROFILE_STANDALONE_DEV,
        MOTCHI_RT_PLATFORM_WINDOWS_X64, 0, &host, reinterpret_cast<uintptr_t>(window),
        {root.data(), static_cast<uint32_t>(root.size()), 0}, {}};
    const auto* api = motchi_runtime_v1_get_api(1);
    motchi_rt_instance* instance = nullptr;
    if (!api || api->create(&create, &instance) != MOTCHI_RT_OK || !instance) return false;
    motchi_rt_stop_status status{};
    status.struct_size = sizeof(status);
    const bool stopped = api->request_stop(instance, MOTCHI_RT_STOP_SURFACE_CLOSING) == MOTCHI_RT_OK &&
        until(Clock::nanoseconds() + 5'000'000'000ull, [&] {
            status.struct_size = sizeof(status);
            return api->poll_stop(instance, &status) == MOTCHI_RT_OK &&
                   status.state == MOTCHI_RT_STATE_STOPPED;
        });
    if (!stopped || api->destroy(instance) != MOTCHI_RT_OK) {
        std::fputs("FAIL stop without a supervisor did not reach STOPPED\n", stderr);
        std::abort();
    }
    return true;
}

bool verifyStopDiagnostics(HWND window, const std::string& root) {
    motchi::UniqueHandle entered(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    motchi::UniqueHandle completed(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!entered || !completed) return false;
    StopEvidence observed{*motchi_runtime_v1_get_api(1)};
    observed.diagnosticEntered = entered.get();
    observed.concurrentStop = completed.get();
    const motchi_rt_host_v1 callbacks{{sizeof(callbacks), 1, 0,
        MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0 | MOTCHI_RT_HOST_CAP_DIAGNOSTIC_SINK, 0, 0},
        &observed, StopEvidence::diagnostic, unexpectedReady, nullptr, nullptr};
    const motchi_rt_create_info create{sizeof(create), MOTCHI_RT_PROFILE_STANDALONE_DEV,
        MOTCHI_RT_PLATFORM_WINDOWS_X64, 0, &callbacks, reinterpret_cast<uintptr_t>(window),
        {root.data(), static_cast<uint32_t>(root.size()), 0}, {}};
    auto& api = observed.api;
    if (api.create(&create, &observed.instance) != MOTCHI_RT_OK) return false;
    const motchi_rt_init_info invalid{sizeof(invalid), 0, 1};
    const auto rejected = api.initialize(observed.instance, &invalid);
    motchi_rt_stop_status before{};
    before.struct_size = sizeof(before);
    const bool remainedNew = api.poll_stop(observed.instance, &before) == MOTCHI_RT_E_WRONG_STATE &&
                             before.state == MOTCHI_RT_STATE_NEW && observed.callbacks.load() == 0;
    motchi_rt_status concurrent = MOTCHI_RT_E_INTERNAL;
    std::jthread other([&] {
        if (WaitForSingleObject(entered.get(), 2000) == WAIT_OBJECT_0) {
            concurrent = api.request_stop(observed.instance, MOTCHI_RT_STOP_SURFACE_CLOSING);
            SetEvent(completed.get());
        }
    });
    const auto stopped = api.request_stop(observed.instance, MOTCHI_RT_STOP_SURFACE_CLOSING);
    other.join();
    motchi_rt_stop_status status{};
    status.struct_size = sizeof(status);
    if (api.poll_stop(observed.instance, &status) != MOTCHI_RT_OK ||
        api.destroy(observed.instance) != MOTCHI_RT_OK) std::abort();
    return rejected == MOTCHI_RT_E_INVALID_ARGUMENT && remainedNew && stopped == MOTCHI_RT_OK &&
        concurrent == MOTCHI_RT_OK && observed.stopUnblocked.load();
}

int exercise(HINSTANCE module, const std::string& root, Capture& image, Scenario scenario) {
    Window window;
    window.handle = CreateWindowExW(0, kClass, L"Motchi Standalone QA", WS_POPUP, 32, 48,
        kWidth, kHeight, nullptr, nullptr, module, nullptr);
    if (!window.handle) return 3;
    if (scenario == Scenario::Pixels) {
        ShowWindow(window.handle, SW_SHOW);
        SetForegroundWindow(window.handle);
        UpdateWindow(window.handle);
    }
    RECT client{};
    GetClientRect(window.handle, &client);
    if (client.right != kWidth || client.bottom != kHeight) {
        DestroyWindow(window.handle);
        std::printf("BLOCKED physical client extents %ldx%ld\n", client.right, client.bottom);
        return 3;
    }
    if (scenario == Scenario::Pixels && !until(Clock::nanoseconds() + 1'000'000'000ull,
        [&] { return GetForegroundWindow() == window.handle; })) {
        DestroyWindow(window.handle);
        std::puts("BLOCKED foreground activation unavailable");
        return 3;
    }
    if (scenario == Scenario::InitClose &&
        (!verifyContract(window.handle, root) || !verifyStopDiagnostics(window.handle, root))) {
        DestroyWindow(window.handle);
        std::puts("FAIL concrete ABI negotiation, surface identity or optional capture check");
        return 1;
    }
    // Session is intentionally retained if quiescence fails. The CTest child
    // process is isolated and times it out rather than destructing live owners.
    auto session = std::make_unique<motchi::host::Session>(*motchi_runtime_v1_get_api(1), window);
    const HWND handle = window.handle;
    const auto started = session->start(reinterpret_cast<uintptr_t>(handle), root, 5000);
    const auto finish = [&] {
        session->close();
        if (!until(Clock::nanoseconds() + 7'000'000'000ull, [&] {
                session->pump();
                return window.closes == 1;
            })) {
            std::fprintf(stderr, "FAIL runtime never quiesced (state %u)\n", session->state());
            std::fflush(stderr);
            // Keep live resources in this process for the harness timeout.
            for (;;) {
                session->pump();
                if (window.closes) break;
                MsgWaitForMultipleObjectsEx(0, nullptr, 250, 0, 0);
            }
            return false;
        }
        return window.closes == 1 && GetCapture() != handle;
    };
    if (started != MOTCHI_RT_PENDING) {
        std::printf("FAIL start status %d\n", started);
        (void)finish();
        return 1;
    }
    if (scenario == Scenario::InitClose) return finish() ? 0 : 1;
    const UINT actualDpi = GetDpiForWindow(handle);
    const uint32_t flags = MOTCHI_RT_SURFACE_FOCUSED | MOTCHI_RT_SURFACE_VISIBLE;
    const motchi_rt_surface_info facts{sizeof(facts), flags,
        reinterpret_cast<uintptr_t>(handle), 0, kWidth, kHeight, 0, 0, actualDpi, actualDpi};
    if (session->surface(facts) != MOTCHI_RT_OK) {
        std::puts("FAIL initial surface publication");
        (void)finish();
        return 1;
    }
    (void)until(Clock::nanoseconds() + 6'000'000'000ull, [&] {
        session->pump();
        return session->state() == MOTCHI_RT_STATE_READY || !window.handle;
    });
    if (session->state() != MOTCHI_RT_STATE_READY) {
        const auto status = session->result();
        std::printf("runtime readiness status %d\n", status);
        (void)finish();
        return status == MOTCHI_RT_E_DEVICE_UNAVAILABLE ? 3 : 1;
    }
    if (scenario == Scenario::Hidden) {
        bool sampled = true;
        const auto now = Clock::nanoseconds();
        for (uint64_t i = 0; i < 15; ++i)
            sampled &= session->sample(now + i * 16'666'667, 16'666'667) == MOTCHI_RT_OK;
        const auto framed = session->frame(Clock::nanoseconds());
        const bool painted = until(Clock::nanoseconds() + 4'000'000'000ull, [&] { return presented(handle) != nullptr; });
        const bool stopped = finish();
        if (!sampled || framed != MOTCHI_RT_OK || !painted || !stopped) {
            std::printf("FAIL hidden runtime samples=%d frame=%d presented=%d stop=%d\n", sampled, framed, painted, stopped);
            return 1;
        }
        return 0;
    }
    // Prime the real FPS sampler and observe a HUD-only frame before opening.
    // The chosen intervals produce the same reading on both restarts.
    uint64_t sampleIndex = 0;
    uint64_t sampledAt = 0;
    const auto refreshHud = [&] {
        constexpr uint64_t interval = 16'666'667;
        const auto now = Clock::nanoseconds();
        if (sampledAt && now - sampledAt < 500'000'000ull) return true;
        sampledAt = now;
        for (unsigned i = 0; i < 15; ++i) {
            if (session->sample(Clock::nanoseconds(), interval) != MOTCHI_RT_OK) return false;
            ++sampleIndex;
        }
        return true;
    };
    bool samplingOk = true;
    bool lostForeground = false;
    const bool hudReady = until(Clock::nanoseconds() + 4'000'000'000ull, [&] {
        lostForeground = GetForegroundWindow() != handle;
        if (lostForeground) return true;
        samplingOk = refreshHud();
        return !samplingOk || presented(handle) != nullptr;
    });
    lostForeground |= GetForegroundWindow() != handle;
    if (!hudReady || !samplingOk || lostForeground) {
        const bool stopped = finish();
        std::printf("%s before HUD presentation ended_by=%s samples=%llu\n",
                    lostForeground && stopped ? "BLOCKED foreground lost" : "FAIL capture preparation",
                    !hudReady ? "timeout" : !samplingOk ? "sample submission failed" : "foreground lost",
                    static_cast<unsigned long long>(sampleIndex));
        return lostForeground && stopped ? 3 : 1;
    }
    motchi_rt_input_event toggle{};
    toggle.kind = MOTCHI_RT_INPUT_KEY;
    toggle.code = 0x36;
    toggle.value = 1;
    toggle.timestamp_ns = Clock::nanoseconds();
    const bool passedOpen = session->input(toggle) == MOTCHI_RT_DISPOSITION_PASS;
    toggle.value = 0;
    const bool passedBreak = session->input(toggle) == MOTCHI_RT_DISPOSITION_PASS;

    SettledCapture settled(kWidth);
    unsigned attempts = 0, readFailures = 0, backdropMisses = 0;
    uint64_t displayedFrame = 0;
    HRESULT timingStatus = S_FALSE;
    RECT overlayBounds{}, targetBounds{};
    const char* lastWait = "first observation";
    const char* endCondition = "unknown";
    const bool ended = until(Clock::nanoseconds() + 5'000'000'000ull, [&] {
        session->pump();
        if (!window.handle) {
            endCondition = "runtime closed";
            return true;
        }
        lostForeground = GetForegroundWindow() != handle;
        if (lostForeground) {
            endCondition = "foreground lost";
            return true;
        }
        samplingOk = refreshHud();
        if (!samplingOk) {
            endCondition = "sample submission failed";
            return true;
        }
        if (window.acquires != 1) {
            lastWait = "capture lease";
            return false;
        }
        const HWND overlay = presented(handle);
        // The stock speed-zero profile snaps on open. S02 moves the visible
        // HUD overlay to the full client only after a successful open present.
        if (!coversClient(overlay, handle, overlayBounds, targetBounds)) {
            lastWait = overlay ? "overlay does not cover client" : "no visible owned overlay";
            settled.interrupt();
            return false;
        }
        if (!settled.due(Clock::nanoseconds())) return false;
        ++attempts;
        auto frame = capture(handle, sampleIndex, lostForeground, displayedFrame, timingStatus);
        if (lostForeground) {
            endCondition = "foreground lost";
            return true;
        }
        if (!frame) {
            ++readFailures;
            lastWait = "screen read failed";
            settled.interrupt();
            return false;
        }
        // Confirm desktop composition caught up to the full-client present.
        if (frame->pixels[static_cast<size_t>(kHeight - 4) * kWidth + kWidth / 2] == kBackground) {
            ++backdropMisses;
            lastWait = "open backdrop absent from screen read";
            settled.interrupt();
            return false;
        }
        auto accepted = settled.offer(std::move(*frame));
        lastWait = "need three identical spaced observations";
        if (!accepted) return false;
        endCondition = "settled";
        image = std::move(*accepted);
        return true;
    });
    const auto runtimeState = session->state();
    const bool stopped = finish();
    if (lostForeground || image.pixels.empty() || !stopped || !passedOpen || !passedBreak || window.restores != 1) {
        std::printf("%s settled composed capture ended_by=%s last_wait=%s attempts=%u observations=%u "
                    "consecutive_identical=%u read_failures=%u backdrop_misses=%u\n",
                    lostForeground && stopped ? "BLOCKED" : "FAIL", ended ? endCondition : "timeout", lastWait,
                    attempts, settled.observations(), settled.identical(), readFailures, backdropMisses);
        printDifference("last consecutive pair", settled.lastPair());
        printDifference("last mismatch", settled.lastMismatch());
        std::printf("runtime_state=%u host_samples=%llu DWM_displayed=%llu DWM_timing=0x%08lx "
                    "overlay_rect=(%ld,%ld)-(%ld,%ld) client_rect=(%ld,%ld)-(%ld,%ld) "
                    "acquired=%d restored=%d close=%d open_make_pass=%d open_break_pass=%d\n",
                    runtimeState, static_cast<unsigned long long>(sampleIndex),
                    static_cast<unsigned long long>(displayedFrame), static_cast<unsigned long>(timingStatus),
                    overlayBounds.left, overlayBounds.top, overlayBounds.right, overlayBounds.bottom,
                    targetBounds.left, targetBounds.top, targetBounds.right, targetBounds.bottom,
                    window.acquires, window.restores, window.closes, passedOpen, passedBreak);
        return lostForeground && stopped ? 3 : 1;
    }
    return 0;
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
    const bool smoke = argc == 4 && std::wstring_view(argv[3]) == L"--smoke";
    const bool oplock = argc == 4 && std::wstring_view(argv[3]) == L"--oplock";
    const bool noSupervisorStop = argc == 4 && std::wstring_view(argv[3]) == L"--no-supervisor-stop";
    const bool callbackQuarantine = argc == 4 && std::wstring_view(argv[3]) == L"--callback-quarantine";
    if (argc != 3 && !smoke && !oplock && !noSupervisorStop && !callbackQuarantine) {
        std::puts("FAIL expected evidence and scratch directories");
        return 2;
    }
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    BOOL composition = FALSE;
    if (FAILED(DwmIsCompositionEnabled(&composition)) || !composition) {
        std::puts("BLOCKED DWM desktop composition unavailable");
        return 3;
    }
    const auto module = GetModuleHandleW(nullptr);
    HBRUSH brush = CreateSolidBrush(RGB(26, 27, 33));
    motchi::ScopeExit freeBrush([brush] { DeleteObject(brush); });
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = module;
    wc.hbrBackground = brush;
    wc.lpszClassName = kClass;
    if (!brush || !RegisterClassW(&wc)) return 3;
    motchi::ScopeExit unregister([module] { UnregisterClassW(kClass, module); });
    const auto root = std::filesystem::path(argv[2]) / (L"hqa-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(Clock::ticks()));
    const auto encoded = motchi::utf::fromWideStrict(root.native(), root.native().size());
    if (!encoded) return 3;
    Capture baseline;
    Capture repeated;
    if (noSupervisorStop) {
        const HWND target = CreateWindowExW(0, kClass, L"Motchi runtime stop fixture", WS_POPUP,
            0, 0, kWidth, kHeight, nullptr, nullptr, module, nullptr);
        if (!target) return 3;
        const bool passed = verifyStopWithoutSupervisor(target, *encoded);
        DestroyWindow(target);
        const bool cleaned = cleanupScratchRoot(root);
        if (!cleaned) return 1;
        if (passed) std::puts("PASS Runtime V1 create-stop-poll-destroy without initialize");
        return passed ? 0 : 1;
    }
    if (callbackQuarantine) {
        const HWND target = CreateWindowExW(0, kClass, L"Motchi runtime callback fixture", WS_POPUP,
            0, 0, kWidth, kHeight, nullptr, nullptr, module, nullptr);
        if (!target) return 3;
        const int result = verifyCallbackQuarantine(target, *encoded);
        DestroyWindow(target);
        const bool cleaned = cleanupScratchRoot(root);
        if (!cleaned) return 1;
        if (!result) std::puts("PASS blocked readiness callback quarantined, then completed before destroy");
        return result;
    }
    if (oplock) {
        const HWND target = CreateWindowExW(0, kClass, L"Motchi runtime stop fixture", WS_POPUP,
            0, 0, kWidth, kHeight, nullptr, nullptr, module, nullptr);
        if (!target) return 3;
        bool cancelledEarly = false;
        const int result = verifyOplockStop(target, root, *encoded, cancelledEarly);
        DestroyWindow(target);
        const bool cleaned = cleanupScratchRoot(root);
        if (!cleaned) return 1;
        if (!result) {
            std::printf("PASS oplock stop outcome=%s; ownership retained through STOPPED and destroy\n",
                        cancelledEarly ? "cancelled-early" : "quarantined-then-recovered");
        }
        return result;
    }
    if (!smoke && !seedCaptureSettings(root)) {
        std::puts("FAIL could not seed reduced-motion capture settings");
        (void)cleanupScratchRoot(root);
        return 1;
    }
    int result = exercise(module, *encoded, baseline, Scenario::InitClose);
    if (!result) result = exercise(module, *encoded, baseline, smoke ? Scenario::Hidden : Scenario::Pixels);
    if (!result) result = exercise(module, *encoded, repeated, smoke ? Scenario::Hidden : Scenario::Pixels);
    const bool cleaned = cleanupScratchRoot(root);
    if (!cleaned) return 1;
    if (result) return result;
    if (smoke) {
        std::puts("PASS actual ABI init-close, two hidden presented-frame/stop cycles and exact window close");
        return 0;
    }
    const std::filesystem::path output(argv[1]);
    std::filesystem::create_directories(output);
    if (!writeImage(output / "standalone-baseline.ppm", baseline.pixels) ||
        !writeImage(output / "standalone-repeat.ppm", repeated.pixels)) return 1;
    const auto diff = compare(baseline.pixels, repeated.pixels, kWidth);
    if (diff.count) {
        std::printf("FAIL full composed images differ across restart: pixels=%zu bbox=(%zu,%zu)-(%zu,%zu) "
                    "first=(%zu,%zu) rgb=%06x/%06x\n",
                    diff.count, diff.left, diff.top, diff.right, diff.bottom,
                    diff.first % kWidth, diff.first / kWidth, baseline.pixels[diff.first], repeated.pixels[diff.first]);
        std::printf("baseline DWM displayed frame=%llu host sample=%llu, "
                    "repeat DWM displayed frame=%llu host sample=%llu, "
                    "both animation profiles=snapped-open (speed=0), synthetic HUD primed\n",
                    static_cast<unsigned long long>(baseline.compositionFrame),
                    static_cast<unsigned long long>(baseline.sampleIndex),
                    static_cast<unsigned long long>(repeated.compositionFrame),
                    static_cast<unsigned long long>(repeated.sampleIndex));
        return 1;
    }
    std::printf("PASS two full %dx%d composed client images match across restart\n", kWidth, kHeight);
    return 0;
}
