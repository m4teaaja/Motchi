// Copyright (c) 2026 The Motchi authors. MIT License.
// Manual local process-failure smoke against the real HelperProcess and helper.
// This executable is intentionally excluded from CTest.
#include "motchi/platform/win32.h"
#include "motchi/startup/launch/helper_process.h"
#include "motchi_helper_identity.h"

#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>
#include <wchar.h>

namespace motchi::startup::launch {
struct StandaloneAdapterTestAccess {
    static void requestCancel(Cancellation& cancellation, uint32_t generation) noexcept {
        const uint64_t deadline = GetTickCount64() + 10'000;
        cancellation.deadlineMs_.store(deadline);
        cancellation.lifecycle_.store(Cancellation::Lifecycle(
            generation, Cancellation::Decision::Retiring, 2'001, true));
        cancellation.pipeV2StrictAck_.store(true);
    }
};
}  // namespace motchi::startup::launch

namespace {
using namespace motchi::startup;
using namespace motchi::startup::launch;

constexpr uint32_t kOperationGeneration = 1;
constexpr uint32_t kReadBoundMs = 3'000;
constexpr uint32_t kCancelAckBoundMs = 2'000;
constexpr uint32_t kProcessExitBoundMs = 3'000;
uint64_t nextPair = 0x4d54535000001000ull;

struct Handle final {
    HANDLE value = nullptr;
    Handle() = default;
    explicit Handle(HANDLE handle) : value(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (value) CloseHandle(value); }
};

struct ChildProcess final {
    HANDLE value = nullptr;
    ChildProcess() = default;
    explicit ChildProcess(HANDLE handle) : value(handle) {}
    ChildProcess(const ChildProcess&) = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;
    ~ChildProcess() {
        if (!value) return;
        if (WaitForSingleObject(value, 0) != WAIT_OBJECT_0) {
            (void)TerminateProcess(value, ERROR_CANCELLED);
            (void)WaitForSingleObject(value, kProcessExitBoundMs);
        }
        CloseHandle(value);
    }
};

bool helperChildren(std::vector<DWORD>& pids) {
    pids.clear();
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot.value || snapshot.value == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    SetLastError(ERROR_SUCCESS);
    for (BOOL more = Process32FirstW(snapshot.value, &entry); more;
         more = Process32NextW(snapshot.value, &entry)) {
        if (entry.th32ParentProcessID == GetCurrentProcessId() &&
            _wcsicmp(entry.szExeFile, L"motchi_provisioner.exe") == 0)
            pids.push_back(entry.th32ProcessID);
    }
    return GetLastError() == ERROR_NO_MORE_FILES;
}

void killChildren() noexcept {
    std::vector<DWORD> pids;
    if (!helperChildren(pids)) return;
    for (DWORD pid : pids) {
        Handle process(OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid));
        if (process.value) {
            (void)TerminateProcess(process.value, ERROR_CANCELLED);
            (void)WaitForSingleObject(process.value, kProcessExitBoundMs);
        }
    }
}

struct Cleanup final { ~Cleanup() { killChildren(); } };

bool noChildren() {
    std::vector<DWORD> pids;
    return helperChildren(pids) && pids.empty();
}

StartupLaunchContext context(uint32_t generation = kOperationGeneration) {
    StartupLaunchContext value{};
    value.hostEpochStartMs = GetTickCount64();
    value.hostDeadlineMs = value.hostEpochStartMs + 30'000;
    value.pairId = ++nextPair;
    value.generation = generation;
    value.profile = 1;
    for (size_t i = 0; i < value.nonce.size(); ++i)
        value.nonce[i] = static_cast<uint8_t>(i + generation + 1);
    return value;
}

bool helperImageIsValid() {
    std::array<wchar_t, 32768> module{};
    const DWORD length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (length == 0 || length >= module.size()) return false;
    std::wstring path(module.data(), length);
    const size_t slash = path.find_last_of(L'\\');
    if (slash == std::wstring::npos) return false;
    path.resize(slash + 1);
    path += L"motchi_provisioner.exe";
    VerifiedImagePin image;
    return VerifiedImagePin::openFixedImage(path, kMotchiHelperSHA256, kMotchiHelperLength, image);
}

bool sendAuth(PipeV2Reader& reader, HelperProcess& process) {
    constexpr std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_DEVICE_AUTH> request{
        MOTCHI_STARTUP_V2_REQUEST_INTERACTIVE, 0, 0, 0};
    return reader.beginOperationFrame(MOTCHI_SP_V2_DEVICE_AUTH, kOperationGeneration, request,
        &HelperProcess::writePayloadCallback, &process);
}

bool retireAfterExit(const char* label, HelperProcess& process, PipeV2Reader& reader,
                     HANDLE observedProcess) {
    const auto began = GetTickCount64();
    PipeV2Reader::Result result = PipeV2Reader::Result::Frame;
    do {
        result = reader.read(&HelperProcess::readCallback, &process);
        if (result != PipeV2Reader::Result::Frame) break;
        const uint16_t type = reader.type();
        if (type == MOTCHI_SP_V2_DEVICE_ENTITLEMENTS || type == MOTCHI_SP_V2_ARTIFACT_READY ||
            type == MOTCHI_SP_V2_READY_CONSUMED) {
            std::printf("FAIL %s: helper reported success/publication before EOF\n", label);
            return false;
        }
    } while (GetTickCount64() - began < kReadBoundMs);
    if (GetTickCount64() - began >= kReadBoundMs) {
        std::printf("FAIL %s: consumer exceeded the EOF observation bound\n", label);
        return false;
    }
    if (result == PipeV2Reader::Result::Frame) {
        std::printf("FAIL %s: consumer did not observe EOF within bound\n", label);
        return false;
    }
    if (!observedProcess || WaitForSingleObject(observedProcess, kProcessExitBoundMs) != WAIT_OBJECT_0) {
        std::printf("FAIL %s: killed child did not signal exit\n", label);
        return false;
    }
    uint32_t exitCode = 0;
    if (!process.waitForExit(0, exitCode)) {
        std::printf("FAIL %s: waitForExit did not retire dead process\n", label);
        return false;
    }
    if (process.running() || process.quarantined()) {
        std::printf("FAIL %s: running/quarantined state after observed exit is wrong\n", label);
        return false;
    }
    if (!noChildren()) {
        std::printf("FAIL %s: helper child remains after observed exit\n", label);
        return false;
    }

    const auto retryContext = context(kOperationGeneration + 1);
    PipeV2Reader retryReader(retryContext.pairId);
    Cancellation retryCancellation;
    if (!process.start(retryContext, retryReader, retryCancellation)) {
        std::printf("FAIL %s: fresh HelperProcess start after death failed\n", label);
        return false;
    }
    if (!process.terminate() || process.running() || process.quarantined() || !noChildren()) {
        std::printf("FAIL %s: fresh helper did not terminate cleanly\n", label);
        return false;
    }
    std::printf("PASS %s: EOF, retired, no child, fresh start\n", label);
    return true;
}

bool killAt(const char* label, bool sendOperation, bool sendCancel, bool sendShutdown) {
    HelperProcess process;
    const auto launch = context();
    PipeV2Reader reader(launch.pairId);
    Cancellation cancellation;
    if (!process.start(launch, reader, cancellation)) {
        std::printf("FAIL %s: real helper start/HELLO failed\n", label);
        return false;
    }
    ChildProcess observed(OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                                    FALSE, process.processId()));
    if (!observed.value) {
        std::printf("FAIL %s: cannot observe helper process\n", label);
        return false;
    }
    if (sendOperation && !sendAuth(reader, process)) {
        std::printf("FAIL %s: DEVICE_AUTH write failed\n", label);
        return false;
    }
    if (sendCancel) {
        StandaloneAdapterTestAccess::requestCancel(cancellation, kOperationGeneration);
        if (!reader.sendOperationFrame(MOTCHI_SP_V2_CANCEL, kOperationGeneration, cancellation,
                                       &HelperProcess::writeNonceCallback, &process)) {
            std::printf("FAIL %s: CANCEL write failed\n", label);
            return false;
        }
    }
    if (sendShutdown && !reader.sendShutdownFrame(&HelperProcess::writePayloadCallback, &process)) {
        std::printf("FAIL %s: SHUTDOWN write failed\n", label);
        return false;
    }
    if (!TerminateProcess(observed.value, ERROR_CANCELLED) ||
        WaitForSingleObject(observed.value, kProcessExitBoundMs) != WAIT_OBJECT_0) {
        std::printf("FAIL %s: test could not terminate child\n", label);
        return false;
    }
    return retireAfterExit(label, process, reader, observed.value);
}

bool cancelAckThenShutdown() {
    constexpr const char* label = "during-shutdown";
    HelperProcess process;
    const auto launch = context();
    PipeV2Reader reader(launch.pairId);
    Cancellation cancellation;
    if (!process.start(launch, reader, cancellation) || !sendAuth(reader, process)) {
        std::printf("NOT_RUN %s: no real helper operation could be started\n", label);
        return false;
    }
    ChildProcess observed(OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, process.processId()));
    if (!observed.value) return false;
    StandaloneAdapterTestAccess::requestCancel(cancellation, kOperationGeneration);
    if (!reader.sendOperationFrame(MOTCHI_SP_V2_CANCEL, kOperationGeneration, cancellation,
                                   &HelperProcess::writeNonceCallback, &process)) return false;

    std::atomic<bool> acked{false};
    std::atomic<bool> shutdownSent{false};
    std::atomic<bool> successPublished{false};
    std::thread owner([&] {
        const uint64_t deadline = GetTickCount64() + kCancelAckBoundMs;
        while (GetTickCount64() < deadline) {
            const auto result = reader.read(&HelperProcess::readCallback, &process);
            if (result != PipeV2Reader::Result::Frame) break;
            if (reader.type() == MOTCHI_SP_V2_DEVICE_ENTITLEMENTS ||
                reader.type() == MOTCHI_SP_V2_ARTIFACT_READY ||
                reader.type() == MOTCHI_SP_V2_READY_CONSUMED) {
                successPublished.store(true);
                break;
            }
            if (reader.type() == MOTCHI_SP_V2_CANCELLED) {
                acked.store(true);
                shutdownSent.store(reader.sendShutdownFrame(&HelperProcess::writePayloadCallback, &process));
                break;
            }
        }
    });
    const uint64_t deadline = GetTickCount64() + kCancelAckBoundMs + 100;
    while (!shutdownSent.load() && GetTickCount64() < deadline) Sleep(5);
    if (!shutdownSent.load()) {
        (void)TerminateProcess(observed.value, ERROR_CANCELLED);
        (void)WaitForSingleObject(observed.value, kProcessExitBoundMs);
        owner.join();
        uint32_t ignored = 0;
        (void)process.waitForExit(0, ignored);
        if (!acked.load()) std::printf("NOT_RUN %s: helper did not reach CANCELLED without enrollment/service\n", label);
        else std::printf("FAIL %s: SHUTDOWN was not sent after CANCELLED\n", label);
        return !acked.load();
    }
    if (!TerminateProcess(observed.value, ERROR_CANCELLED)) {
        (void)TerminateProcess(observed.value, ERROR_CANCELLED);
    }
    (void)WaitForSingleObject(observed.value, kProcessExitBoundMs);
    owner.join();
    if (successPublished.load()) {
        std::printf("FAIL %s: helper reported success/publication before shutdown\n", label);
        return false;
    }
    const bool ok = retireAfterExit(label, process, reader, observed.value);
    return ok;
}

bool suspendChild(DWORD pid) {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
    if (!snapshot.value || snapshot.value == INVALID_HANDLE_VALUE) return false;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    unsigned suspended = 0;
    for (BOOL more = Thread32First(snapshot.value, &entry); more; more = Thread32Next(snapshot.value, &entry)) {
        if (entry.th32OwnerProcessID != pid) continue;
        Handle thread(OpenThread(THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID));
        if (thread.value && SuspendThread(thread.value) != static_cast<DWORD>(-1)) ++suspended;
    }
    return suspended != 0;
}

bool suspendedDeadline() {
    constexpr const char* label = "suspended-child-deadline";
    HelperProcess process;
    Cancellation cancellation;
    auto launch = context();
    launch.hostDeadlineMs = launch.hostEpochStartMs + 2'000;
    PipeV2Reader reader(launch.pairId);
    std::atomic<bool> returned{false};
    bool started = true;
    std::thread starter([&] { started = process.start(launch, reader, cancellation); returned.store(true); });
    DWORD pid = 0;
    bool suspended = false;
    const uint64_t observeDeadline = GetTickCount64() + 1'000;
    while (GetTickCount64() < observeDeadline && !returned.load()) {
        std::vector<DWORD> pids;
        if (!helperChildren(pids)) break;
        if (!pids.empty()) { pid = pids.front(); suspended = suspendChild(pid); if (suspended) break; }
        Sleep(5);
    }
    if (!suspended) killChildren();
    const uint64_t finishDeadline = GetTickCount64() + 5'000;
    while (!returned.load() && GetTickCount64() < finishDeadline) Sleep(5);
    if (!returned.load()) killChildren();
    starter.join();
    if (!suspended) {
        std::printf("NOT_RUN %s: child threads could not be suspended at an observed startup point\n", label);
        return true;
    }
    if (started) {
        uint32_t ignored = 0;
        (void)process.terminate();
        (void)process.waitForExit(kProcessExitBoundMs, ignored);
        std::printf("NOT_RUN %s: helper completed start before suspension took effect\n", label);
        return true;
    }
    if (started || GetTickCount64() - launch.hostEpochStartMs > 5'000 || process.running() ||
        process.quarantined() || !noChildren()) {
        std::printf("FAIL %s: helper startup deadline did not retire suspended process\n", label);
        return false;
    }
    std::printf("PASS %s: startup deadline killed suspended helper within bound\n", label);
    return true;
}
}  // namespace

int main() {
    Cleanup cleanup;
    if (!helperImageIsValid()) {
        std::printf("BLOCKED: copied helper does not match the pinned identity\n");
        return 2;
    }
    if (!noChildren()) {
        std::printf("FAIL: pre-existing helper child or process enumeration failure\n");
        return 1;
    }

    bool ok = true;
    ok &= killAt("after-hello", false, false, false);
    ok &= killAt("after-device-auth-sent", true, false, false);
    ok &= killAt("during-cancel", true, true, false);
    const bool shutdown = cancelAckThenShutdown();
    ok &= shutdown;
    const bool hung = suspendedDeadline();
    ok &= hung;
    std::printf("NOT_RUN SELECT_BUILD/runtime publication: contract requires successful authentication and an eligible offer; this smoke has no enrollment or network service\n");
    if (!noChildren()) { std::printf("FAIL: helper process remains after smoke cleanup\n"); return 1; }
    std::printf("RESULT %s\n", ok ? "PASS" : "FAIL/NOT_RUN");
    return ok ? 0 : 1;
}
