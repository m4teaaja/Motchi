// Copyright (c) 2026 The Motchi authors. MIT License.
// Manual local process-failure smoke against the real HelperProcess and helper.
// This executable is intentionally excluded from CTest.
#include "motchi/platform/win32.h"
#include "motchi/startup/launch/helper_process.h"
#include "motchi/startup/launch/standalone_adapter.h"
#include "motchi_helper_identity.h"

#include <tlhelp32.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>
#include <wchar.h>

namespace motchi::startup::launch {
struct StandaloneAdapterTestAccess {
    static void requestCancel(Cancellation& cancellation, uint32_t generation,
                              uint32_t timeoutMs = 2'000) noexcept {
        const uint64_t now = GetTickCount64();
        const uint64_t hostDeadline = now + 30'000;
        cancellation.deadlineMs_.store(hostDeadline);
        cancellation.lifecycle_.store(Cancellation::Lifecycle(
            generation, Cancellation::Decision::Retiring,
            static_cast<uint32_t>(hostDeadline - (now + timeoutMs) + 1), true));
        cancellation.pipeV2StrictAck_.store(true);
    }

    static bool startFixtureHelper(StandaloneAdapter& adapter, StartupLaunchContext launch,
                                   std::shared_ptr<Cancellation> cancellation) {
        adapter.pairContext_ = launch;
        adapter.cancellation_ = std::move(cancellation);
        adapter.activeControllerGeneration_ = launch.generation;
        adapter.reader_ = std::make_unique<PipeV2Reader>(launch.pairId);
        adapter.helperCleanupProof_.begin(launch.generation);
        return adapter.helper_.start(launch, *adapter.reader_, *adapter.cancellation_);
    }

    static HelperProcess& helper(StandaloneAdapter& adapter) noexcept { return adapter.helper_; }
    static PipeV2Reader& reader(StandaloneAdapter& adapter) noexcept { return *adapter.reader_; }
    static bool finalBoundedStop(StandaloneAdapter& adapter, uint32_t generation,
                                 uint32_t& exitCode) noexcept {
        return adapter.stopHelperBounded(generation, exitCode);
    }
    static bool hasCleanupProof(const StandaloneAdapter& adapter) noexcept {
        return adapter.helperCleanupProof_.cleanupProven();
    }
    static bool hasRetirementProof(const StandaloneAdapter& adapter) noexcept {
        return adapter.pendingRetirement_.pending();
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
constexpr DWORD kInjectedExitCode = ERROR_CANCELLED;
uint64_t nextPair = 0x4d54535000001000ull;
unsigned emergencyCleanupFailures = 0;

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
        const DWORD state = WaitForSingleObject(value, 0);
        if (state != WAIT_OBJECT_0 && !terminateAndVerify(kInjectedExitCode))
            ++emergencyCleanupFailures;
        CloseHandle(value);
    }

    bool terminateAndVerify(DWORD expectedCode) noexcept {
        if (!value) return false;
        DWORD actualCode = 0;
        const DWORD before = WaitForSingleObject(value, 0);
        if (before == WAIT_TIMEOUT || before == WAIT_FAILED) {
            // A normal exit can race this call. In that case the retained handle
            // must still signal and report the injected code or the case fails.
            (void)TerminateProcess(value, expectedCode);
        } else if (before != WAIT_OBJECT_0) {
            return false;
        }
        if (WaitForSingleObject(value, kProcessExitBoundMs) != WAIT_OBJECT_0 ||
            !GetExitCodeProcess(value, &actualCode)) return false;
        return actualCode == expectedCode;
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
    value.profile = MOTCHI_STARTUP_V2_PROFILE_STANDALONE_DEV;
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

bool forbiddenSuccessFrame(uint16_t type) noexcept {
    return type == MOTCHI_SP_V2_DEVICE_ENTITLEMENTS || type == MOTCHI_SP_V2_ARTIFACT_READY ||
           type == MOTCHI_SP_V2_READY_CONSUMED;
}

bool observeDeathAndRetire(const char* label, HelperProcess& process, PipeV2Reader& reader,
                           ChildProcess& observed, DWORD expectedCode) {
    const uint64_t deadline = GetTickCount64() + kReadBoundMs;
    PipeV2Reader::Result result = PipeV2Reader::Result::Frame;
    do {
        result = reader.read(&HelperProcess::readCallback, &process);
        if (result == PipeV2Reader::Result::Frame) {
            if (forbiddenSuccessFrame(reader.type())) {
                std::printf("FAIL %s: forbidden success/publication frame before death\n", label);
                return false;
            }
            continue;
        }
        break;
    } while (GetTickCount64() < deadline);
    if (GetTickCount64() >= deadline) {
        std::printf("FAIL %s: consumer read exceeded %u ms\n", label, kReadBoundMs);
        return false;
    }
    // Invalid covers both EOF and malformed or truncated input; this smoke does not distinguish them.
    if (result != PipeV2Reader::Result::Invalid) {
        std::printf("FAIL %s: expected Invalid result, got %u\n", label,
                    static_cast<unsigned>(result));
        return false;
    }

    DWORD observedCode = 0;
    if (WaitForSingleObject(observed.value, kProcessExitBoundMs) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(observed.value, &observedCode) || observedCode != expectedCode) {
        std::printf("FAIL %s: retained process handle did not signal expected exit %lu (got %lu)\n",
                    label, static_cast<unsigned long>(expectedCode), static_cast<unsigned long>(observedCode));
        return false;
    }
    uint32_t retiredCode = 0;
    if (!process.waitForExit(kProcessExitBoundMs, retiredCode) || retiredCode != expectedCode ||
        process.running() || process.quarantined()) {
        std::printf("FAIL %s: HelperProcess did not retire the signaled child with exact exit code\n", label);
        return false;
    }
    if (!noChildren()) {
        std::printf("FAIL %s: helper child remains after consumer retirement\n", label);
        return false;
    }
    std::printf("PASS %s: Invalid result (EOF or malformed input, not distinguished), HelperProcess retirement, exit %lu\n",
                label, static_cast<unsigned long>(expectedCode));
    return true;
}

bool freezeChild(DWORD pid, std::vector<DWORD>& frozen);

bool killAt(const char* label, bool sendOperation, bool sendCancel) {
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
        (void)process.terminate();
        std::printf("FAIL %s: cannot retain helper process handle\n", label);
        return false;
    }
    // Freeze before any request: an unenrolled helper answers one request and
    // exits by itself, which would race the injected kill.
    std::vector<DWORD> frozen;
    if (!freezeChild(process.processId(), frozen)) {
        const bool killed = observed.terminateAndVerify(kInjectedExitCode);
        std::printf("NOT_RUN %s: could not freeze all observed helper threads%s\n", label,
                    killed ? "" : "; fixture cleanup failed");
        return false;
    }
    bool writeOk = !sendOperation || sendAuth(reader, process);
    if (writeOk && sendCancel) {
        StandaloneAdapterTestAccess::requestCancel(cancellation, kOperationGeneration);
        writeOk = reader.sendOperationFrame(MOTCHI_SP_V2_CANCEL, kOperationGeneration, cancellation,
                                            &HelperProcess::writeNonceCallback, &process);
    }
    if (!writeOk) {
        (void)process.terminate();
        std::printf("FAIL %s: operation/CANCEL write failed\n", label);
        return false;
    }

    const bool injectedExit = observed.terminateAndVerify(kInjectedExitCode);
    if (!injectedExit) {
        uint32_t ignoredExitCode = 0;
        const bool consumerRetired = process.waitForExit(kProcessExitBoundMs, ignoredExitCode);
        std::printf("FAIL %s: injected process kill did not produce bounded exit %lu\n", label,
                    static_cast<unsigned long>(kInjectedExitCode));
        if (!consumerRetired) std::printf("FAIL %s: HelperProcess cleanup after kill race failed\n", label);
        return false;
    }
    return observeDeathAndRetire(label, process, reader, observed, kInjectedExitCode);
}

// The unenrolled helper answers exactly one request with ERROR and exits by
// itself. The host must see that one terminal frame, then EOF, a normal exit
// and complete retirement.
bool settledErrorThenExit() {
    constexpr const char* label = "settled-error-then-exit";
    HelperProcess process;
    const auto launch = context();
    PipeV2Reader reader(launch.pairId);
    Cancellation cancellation;
    if (!process.start(launch, reader, cancellation)) {
        std::printf("FAIL %s: real helper could not be started\n", label);
        return false;
    }
    ChildProcess observed(OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                                      FALSE, process.processId()));
    if (!observed.value || !sendAuth(reader, process)) {
        (void)process.terminate();
        std::printf("FAIL %s: real helper operation could not be started\n", label);
        return false;
    }

    bool failed = false;
    const auto first = reader.read(&HelperProcess::readCallback, &process);
    if (first != PipeV2Reader::Result::Frame || reader.type() != MOTCHI_SP_V2_ERROR) {
        std::printf("FAIL %s: expected one ERROR frame, got result %u type %u\n", label,
                    static_cast<unsigned>(first), reader.type());
        failed = true;
    }
    if (!failed) {
        const auto next = reader.read(&HelperProcess::readCallback, &process);
        if (next != PipeV2Reader::Result::Invalid) {
            std::printf("FAIL %s: expected Invalid result after ERROR, got result %u type %u\n", label,
                        static_cast<unsigned>(next), reader.type());
            failed = true;
        }
    }
    uint32_t exitCode = 0;
    if (!failed && (!process.waitForExit(kProcessExitBoundMs, exitCode) || exitCode != 0)) {
        std::printf("FAIL %s: consumer retirement did not observe normal helper exit 0\n", label);
        failed = true;
    }
    if (!failed && !noChildren()) {
        std::printf("FAIL %s: helper child remains after its own exit\n", label);
        failed = true;
    }
    if (failed) {
        if (!observed.terminateAndVerify(kInjectedExitCode))
            std::printf("FAIL %s: bounded fixture cleanup failed\n", label);
        return false;
    }
    std::printf("PASS %s: one ERROR, Invalid result after it (EOF or malformed input, not distinguished), exit 0, HelperProcess retirement\n", label);
    return true;
}
// Freezes every thread of pid. A thread created after a snapshot is only
// possible from an unfrozen thread, so the freeze repeats snapshots until one
// shows no unfrozen thread. Returns false if a thread cannot be frozen.
bool freezeChild(DWORD pid, std::vector<DWORD>& frozen) {
    constexpr unsigned kMaxPasses = 64;
    constexpr DWORD kAccess = THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION;
    for (unsigned pass = 0; pass < kMaxPasses; ++pass) {
        Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
        if (!snapshot.value || snapshot.value == INVALID_HANDLE_VALUE) return false;
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        bool suspendedNew = false;
        for (BOOL more = Thread32First(snapshot.value, &entry); more;
             more = Thread32Next(snapshot.value, &entry)) {
            if (entry.th32OwnerProcessID != pid) continue;
            if (std::find(frozen.begin(), frozen.end(), entry.th32ThreadID) != frozen.end()) continue;
            Handle thread(OpenThread(kAccess, FALSE, entry.th32ThreadID));
            if (!thread.value) return false;
            // Thread IDs can be reused after the snapshot. Only the opened handle proves ownership.
            if (GetProcessIdOfThread(thread.value) != pid) continue;
            if (SuspendThread(thread.value) == static_cast<DWORD>(-1)) return false;
            // SuspendThread only requests suspension. GetThreadContext succeeds only once the thread is stopped.
            alignas(16) CONTEXT context{};
            context.ContextFlags = CONTEXT_CONTROL;
            if (!GetThreadContext(thread.value, &context)) return false;
            frozen.push_back(entry.th32ThreadID);
            suspendedNew = true;
        }
        if (GetLastError() != ERROR_NO_MORE_FILES && GetLastError() != ERROR_SUCCESS) return false;
        if (!suspendedNew && !frozen.empty()) return true;
    }
    return false;
}

bool hungChildDeadline() {
    constexpr const char* label = "hung-child-cancel-deadline";
    auto launch = context();
    auto cancellation = std::make_shared<Cancellation>();
    auto events = std::make_shared<StartupEventQueue>();
    StandaloneAdapter adapter(events, L".");
    if (!StandaloneAdapterTestAccess::startFixtureHelper(adapter, launch, cancellation)) {
        std::printf("FAIL %s: real helper start/HELLO failed\n", label);
        return false;
    }
    HelperProcess& process = StandaloneAdapterTestAccess::helper(adapter);
    PipeV2Reader& reader = StandaloneAdapterTestAccess::reader(adapter);
    ChildProcess observed(OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                                      FALSE, process.processId()));
    if (!observed.value) {
        (void)process.terminate();
        std::printf("FAIL %s: cannot retain helper process handle\n", label);
        return false;
    }
    std::vector<DWORD> frozen;
    if (!freezeChild(process.processId(), frozen)) {
        const bool killed = observed.terminateAndVerify(kInjectedExitCode);
        std::printf("NOT_RUN %s: could not freeze all observed helper threads%s\n", label,
                    killed ? "" : "; fixture cleanup failed");
        return false;
    }
    if (!sendAuth(reader, process)) {
        const bool killed = observed.terminateAndVerify(kInjectedExitCode);
        std::printf("FAIL %s: DEVICE_AUTH write failed%s\n", label,
                    killed ? "" : "; fixture cleanup failed");
        return false;
    }
    StandaloneAdapterTestAccess::requestCancel(*cancellation, launch.generation, kCancelAckBoundMs);
    if (!reader.sendOperationFrame(MOTCHI_SP_V2_CANCEL, launch.generation, *cancellation,
                                   &HelperProcess::writeNonceCallback, &process)) {
        const bool killed = observed.terminateAndVerify(kInjectedExitCode);
        std::printf("FAIL %s: CANCEL write failed%s\n", label,
                    killed ? "" : "; fixture cleanup failed");
        return false;
    }

    // One read only. The frozen child sends nothing, so the read must return
    // at the cancel deadline. An early return (even Invalid) is a failure.
    const uint64_t deadline = cancellation->retirementDeadline(launch.generation);
    if (deadline == 0) {
        const bool killed = observed.terminateAndVerify(kInjectedExitCode);
        adapter.stop();
        std::printf("FAIL %s: no cancel retirement deadline was recorded%s\n", label,
                    killed ? "" : "; fixture cleanup failed");
        return false;
    }
    // The read must begin with time remaining, so an immediate Invalid cannot
    // stand in for a read that waited out the deadline.
    const uint64_t startedAt = cancellation->monotonicNowMs();
    if (startedAt >= deadline) {
        const bool killed = observed.terminateAndVerify(kInjectedExitCode);
        adapter.stop();
        std::printf("FAIL %s: read began at or after the cancel deadline; the span cannot be checked%s\n", label,
                    killed ? "" : "; fixture cleanup failed");
        return false;
    }
    const PipeV2Reader::Result result = reader.read(&HelperProcess::readCallback, &process);
    const uint64_t returnedAt = cancellation->monotonicNowMs();
    if (result == PipeV2Reader::Result::Frame) {
        const bool killed = observed.terminateAndVerify(kInjectedExitCode);
        adapter.stop();
        std::printf("FAIL %s: unexpected frame %u from a frozen child%s\n", label, reader.type(),
                    killed ? "" : "; fixture cleanup failed");
        return false;
    }
    // The read must span the deadline: started before it, returned at or after it, and not long after.
    if (result != PipeV2Reader::Result::Invalid || returnedAt < deadline ||
        returnedAt > deadline + kCancelAckBoundMs) {
        const bool killed = observed.terminateAndVerify(kInjectedExitCode);
        adapter.stop();
        std::printf("FAIL %s: first read returned result %u at %lld ms relative to the cancel deadline%s\n",
                    label, static_cast<unsigned>(result),
                    static_cast<long long>(returnedAt) - static_cast<long long>(deadline),
                    killed ? "" : "; fixture cleanup failed");
        return false;
    }
    if (WaitForSingleObject(observed.value, 0) != WAIT_TIMEOUT) {
        DWORD code = 0;
        (void)GetExitCodeProcess(observed.value, &code);
        std::printf("FAIL %s: frozen child was not still alive at read deadline (exit %lu)\n", label,
                    static_cast<unsigned long>(code));
        return false;
    }
    if (StandaloneAdapterTestAccess::hasCleanupProof(adapter) ||
        StandaloneAdapterTestAccess::hasRetirementProof(adapter)) {
        std::printf("FAIL %s: ACK/publication/retirement proof exists for hung helper\n", label);
        (void)observed.terminateAndVerify(kInjectedExitCode);
        adapter.stop();
        return false;
    }

    uint32_t exitCode = 0;
    const bool helperExited = StandaloneAdapterTestAccess::finalBoundedStop(
        adapter, launch.generation, exitCode);
    const bool quarantined = process.quarantined() && process.running();
    const bool noProof = !StandaloneAdapterTestAccess::hasCleanupProof(adapter) &&
                         !StandaloneAdapterTestAccess::hasRetirementProof(adapter);
    adapter.stop();
    if (helperExited || !quarantined || !noProof ||
        WaitForSingleObject(observed.value, 0) != WAIT_TIMEOUT) {
        std::printf("FAIL %s: adapter bounded stop did not quarantine the live helper without proof\n", label);
        const bool killed = observed.terminateAndVerify(kInjectedExitCode);
        if (!killed) std::printf("FAIL %s: fixture termination/wait/exit verification failed\n", label);
        return false;
    }
    if (!observed.terminateAndVerify(kInjectedExitCode)) {
        std::printf("FAIL %s: fixture termination did not produce expected exit %lu\n", label,
                    static_cast<unsigned long>(kInjectedExitCode));
        return false;
    }
    if (!noChildren()) {
        std::printf("FAIL %s: helper child remains after quarantine fixture termination\n", label);
        return false;
    }
    std::printf("PASS %s: no ACK/publication/proof, live at deadline, quarantined then terminated\n", label);
    return true;
}
}  // namespace

int main() {
    if (!helperImageIsValid()) {
        std::printf("BLOCKED: copied helper could not be pinned at the smoke executable path (identity, filesystem, or path validation failed)\n");
        return 2;
    }
    if (!noChildren()) {
        std::printf("FAIL: pre-existing helper child or process enumeration failure\n");
        return 1;
    }

    bool ok = true;
    ok &= killAt("after-hello", false, false);
    ok &= killAt("after-device-auth-sent", true, false);
    ok &= killAt("during-cancel", true, true);
    ok &= settledErrorThenExit();
    ok &= hungChildDeadline();
    std::printf("NOT_RUN CANCELLED acknowledgement and SHUTDOWN with the real helper: the unenrolled helper exits after its first answer\n");
    std::printf("NOT_RUN SELECT_BUILD/runtime publication: contract requires successful authentication and an eligible offer; this smoke has no enrollment or network service\n");
    if (emergencyCleanupFailures != 0) {
        std::printf("FAIL: %u emergency child/thread cleanup operation(s) failed\n", emergencyCleanupFailures);
        ok = false;
    }
    if (!noChildren()) { std::printf("FAIL: helper process remains after smoke\n"); return 1; }
    std::printf("RESULT %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
