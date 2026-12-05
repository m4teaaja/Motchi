// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/startup/launch/helper_process.h"
#include "motchi/startup/launch/process_retirement.h"

#include "motchi_helper_identity.h"

#include <algorithm>
#include <array>
#include <bcrypt.h>
#include <cstring>
#include <string>
#include <vector>

namespace motchi::startup::launch {
namespace {

constexpr uint32_t kLaunchCleanupMs = 2'000;
constexpr wchar_t kHelperName[] = L"motchi_provisioner.exe";

template <typename T>
T littleEndian(const uint8_t* bytes) noexcept {
    T value = 0;
    for (size_t i = 0; i < sizeof(T); ++i) value |= static_cast<T>(bytes[i]) << (8 * i);
    return value;
}

struct AttributeList final {
    PPROC_THREAD_ATTRIBUTE_LIST value = nullptr;
    ~AttributeList() { if (value) DeleteProcThreadAttributeList(value); }
};

bool transfer(HANDLE handle, void* data, DWORD size, bool write) noexcept {
    auto* bytes = static_cast<std::byte*>(data);
    DWORD done = 0;
    while (done < size) {
        DWORD count = 0;
        const BOOL ok = write ? WriteFile(handle, bytes + done, size - done, &count, nullptr) :
                                ReadFile(handle, bytes + done, size - done, &count, nullptr);
        if (!ok || count == 0) return false;
        done += count;
    }
    return true;
}

bool imageIdentity(HANDLE a, HANDLE b) noexcept {
    BY_HANDLE_FILE_INFORMATION left{};
    BY_HANDLE_FILE_INFORMATION right{};
    return GetFileInformationByHandle(a, &left) && GetFileInformationByHandle(b, &right) &&
        left.dwVolumeSerialNumber == right.dwVolumeSerialNumber && left.nFileIndexHigh == right.nFileIndexHigh &&
        left.nFileIndexLow == right.nFileIndexLow && left.nFileSizeHigh == right.nFileSizeHigh &&
        left.nFileSizeLow == right.nFileSizeLow;
}

bool finalPathEquals(HANDLE handle, std::wstring_view expected) noexcept {
    std::array<wchar_t, 32768> buffer{};
    const DWORD length = GetFinalPathNameByHandleW(handle, buffer.data(), static_cast<DWORD>(buffer.size()),
                                                    FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    return length != 0 && length < buffer.size() &&
        CompareStringOrdinal(buffer.data(), static_cast<int>(length), expected.data(),
                             static_cast<int>(expected.size()), TRUE) == CSTR_EQUAL;
}

bool helperProcessMatches(HANDLE process, const VerifiedImagePin& image, uint32_t expectedPid) noexcept {
    std::array<wchar_t, 32768> path{};
    DWORD length = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &length) || length == 0 || length >= path.size())
        return false;
    std::wstring full;
    try {
        const std::wstring_view imagePath(path.data(), length);
        if (imagePath.starts_with(L"\\\\?\\")) full.assign(imagePath);
        else full.assign(L"\\\\?\\").append(path.data(), length);
    } catch (...) { return false; }
    HANDLE raw = CreateFileW(full.c_str(), GENERIC_READ | FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return false;
    detail::Handle opened(raw);
    return GetProcessId(process) == expectedPid && imageIdentity(image.imageHandle(), raw) &&
           finalPathEquals(raw, full) && finalPathEquals(image.imageHandle(), full);
}

bool makeMinimalEnvironment(std::wstring& environment) noexcept {
    std::array<wchar_t, MAX_PATH + 1> windows{};
    const UINT length = GetWindowsDirectoryW(windows.data(), static_cast<UINT>(windows.size()));
    if (length == 0 || length >= windows.size()) return false;
    try {
        environment = L"SystemRoot=";
        environment.append(windows.data(), length);
        environment.push_back(L'\0');
        environment.push_back(L'\0');
        return true;
    } catch (...) { return false; }
}

bool createPipes(detail::Handle& childInput, detail::Handle& parentInput,
                 detail::Handle& parentOutput, detail::Handle& childOutput,
                 detail::Handle& childError, HANDLE supervisorLease) noexcept {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    HANDLE rawRead = INVALID_HANDLE_VALUE;
    HANDLE rawWrite = INVALID_HANDLE_VALUE;
    if (!CreatePipe(&rawRead, &rawWrite, &inherit, 0)) return false;
    childInput = detail::Handle(rawRead);
    parentInput = detail::Handle(rawWrite);
    rawRead = rawWrite = INVALID_HANDLE_VALUE;
    if (!SetHandleInformation(parentInput.get(), HANDLE_FLAG_INHERIT, 0)) return false;
    if (!CreatePipe(&rawRead, &rawWrite, &inherit, 0)) return false;
    parentOutput = detail::Handle(rawRead);
    childOutput = detail::Handle(rawWrite);
    rawRead = rawWrite = INVALID_HANDLE_VALUE;
    if (!SetHandleInformation(parentOutput.get(), HANDLE_FLAG_INHERIT, 0)) return false;
    HANDLE rawError = INVALID_HANDLE_VALUE;
    if (supervisorLease) {
        if (!DuplicateHandle(GetCurrentProcess(), supervisorLease, GetCurrentProcess(), &rawError, 0, TRUE,
                             DUPLICATE_SAME_ACCESS)) return false;
    } else {
        rawError = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (rawError == INVALID_HANDLE_VALUE) return false;
    childError = detail::Handle(rawError);
    return true;
}

bool helperContextValid(const StartupLaunchContext& context, const Cancellation& cancellation) noexcept {
    const uint64_t now = GetTickCount64();
    return context.magic == kStartupContextMagic && context.version == kStartupHandshakeVersion &&
        context.size == sizeof(context) && context.hostEpochStartMs != 0 &&
        context.hostDeadlineMs > context.hostEpochStartMs &&
        context.hostDeadlineMs - context.hostEpochStartMs <= 120'000 &&
        context.pairId != 0 && context.generation != 0 && context.profile == 1 &&
        context.nonce != std::array<uint8_t, 16>{} && context.reserved == 0 &&
        now >= context.hostEpochStartMs && now < context.hostDeadlineMs &&
        cancellation.requestedGeneration() != context.generation;
}

}  // namespace

bool HelperProcess::start(const StartupLaunchContext& context, PipeV2Reader& reader,
                          Cancellation& cancellation, HANDLE supervisorLease) noexcept {
    if (running() || !helperContextValid(context, cancellation)) return false;
    stopRequested_.startAttempt();
    if (!stopRequested_.helloAllowed()) { reset(); return false; }
    std::array<wchar_t, 32768> modulePath{};
    const DWORD moduleLength = GetModuleFileNameW(nullptr, modulePath.data(), static_cast<DWORD>(modulePath.size()));
    if (moduleLength == 0 || moduleLength >= modulePath.size()) return false;
    std::wstring helperPath;
    try {
        helperPath.assign(modulePath.data(), moduleLength);
        const size_t slash = helperPath.find_last_of(L'\\');
        if (slash == std::wstring::npos) return false;
        helperPath.resize(slash + 1);
        helperPath += kHelperName;
    } catch (...) { return false; }
    if (!VerifiedImagePin::openFixedImage(helperPath, kMotchiHelperSHA256, kMotchiHelperLength, image_)) return false;

    detail::Handle localJob(CreateJobObjectW(nullptr, nullptr));
    if (!localJob) { reset(); return false; }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jobLimits{};
    jobLimits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    jobLimits.BasicLimitInformation.ActiveProcessLimit = 1;
    if (!SetInformationJobObject(localJob.get(), JobObjectExtendedLimitInformation, &jobLimits, sizeof(jobLimits))) {
        reset(); return false;
    }

    detail::Handle childInput, parentInput, parentOutput, childOutput, childError;
    if (!createPipes(childInput, parentInput, parentOutput, childOutput, childError, supervisorLease)) {
        reset(); return false;
    }
    SIZE_T attributeBytes = 0;
    (void)InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
    if (attributeBytes == 0) { reset(); return false; }
    std::vector<uint8_t> attributeStorage;
    try { attributeStorage.resize(attributeBytes); }
    catch (...) { reset(); return false; }
    auto* attributes = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attributeBytes)) { reset(); return false; }
    AttributeList attributeList{attributes};
    std::array<HANDLE, 3> inherited{childInput.get(), childOutput.get(), childError.get()};
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
                                   sizeof(inherited), nullptr, nullptr)) { reset(); return false; }
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = attributes;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = childInput.get();
    startup.StartupInfo.hStdOutput = childOutput.get();
    startup.StartupInfo.hStdError = childError.get();
    PROCESS_INFORMATION processInfo{};
    detail::Handle thread;
    std::wstring environment;
    if (!makeMinimalEnvironment(environment)) { reset(); return false; }
    const size_t slash = helperPath.find_last_of(L'\\');
    std::wstring workingDirectory;
    try { if (slash != std::wstring::npos) workingDirectory = helperPath.substr(0, slash); }
    catch (...) { reset(); return false; }
    StartupLaunchContext mutableContext = context;
    const BOOL created = CreateProcessW(helperPath.c_str(), nullptr, nullptr, nullptr, TRUE,
        CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
        environment.data(), workingDirectory.c_str(), &startup.StartupInfo, &processInfo);
    if (!created) { reset(); return false; }
    detail::Handle localProcess(processInfo.hProcess);
    thread = detail::Handle(processInfo.hThread);
    childInput = detail::Handle{};
    childOutput = detail::Handle{};
    childError = detail::Handle{};
    const auto terminateCreatedProcess = [&] {
        const bool exited = detail::waitThenRelease(
            [&] {
                if (jobAssigned_) (void)TerminateJobObject(localJob.get(), ERROR_CANCELLED);
                else (void)TerminateProcess(localProcess.get(), ERROR_CANCELLED);
                return WaitForSingleObject(localProcess.get(), kLaunchCleanupMs) == WAIT_OBJECT_0;
            }, [] {});
        if (exited) {
            reset();
            return;
        }
        // A timed-out startup child remains owned here for another bounded wait.
        process_ = std::move(localProcess);
        job_ = std::move(localJob);
        parentInput_ = std::move(parentInput);
        parentOutput_ = std::move(parentOutput);
        processId_ = processInfo.dwProcessId;
        generation_ = context.generation;
        deadline_ = context.hostDeadlineMs;
        cancellation_ = &cancellation;
        reader_ = &reader;
    };
    jobAssigned_ = AssignProcessToJobObject(localJob.get(), localProcess.get()) != FALSE;
    if (!jobAssigned_ ||
        !helperProcessMatches(localProcess.get(), image_, processInfo.dwProcessId) ||
        GetTickCount64() >= context.hostDeadlineMs ||
        cancellation.requestedGeneration() == context.generation ||
        !transfer(parentInput.get(), &mutableContext, sizeof(mutableContext), true) ||
        GetTickCount64() >= context.hostDeadlineMs || ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
        terminateCreatedProcess();
        return false;
    }
    thread = detail::Handle{};
    parentInput_ = std::move(parentInput);
    parentOutput_ = std::move(parentOutput);
    job_ = std::move(localJob);
    process_ = std::move(localProcess);
    processId_ = processInfo.dwProcessId;
    generation_ = context.generation;
    deadline_ = context.hostDeadlineMs;
    outputSequence_ = 0;
    cancellation_ = &cancellation;
    reader_ = &reader;
    std::array<uint8_t, 68> ack{};
    if (!readExactBefore(ack.data(), static_cast<size_t>(ack.size()), deadline_) ||
        std::memcmp(ack.data(), "MTHA", 4) != 0 || ack[4] != 1 || ack[5] != 0 ||
        ack[6] != ack.size() || ack[7] != 0 ||
        littleEndian<uint64_t>(ack.data() + 8) != context.hostEpochStartMs ||
        littleEndian<uint64_t>(ack.data() + 16) != context.hostDeadlineMs ||
        littleEndian<uint64_t>(ack.data() + 24) != context.pairId ||
        littleEndian<uint32_t>(ack.data() + 32) != context.generation ||
        littleEndian<uint32_t>(ack.data() + 36) != context.profile ||
        !std::equal(context.nonce.begin(), context.nonce.end(), ack.begin() + 40) ||
        littleEndian<uint32_t>(ack.data() + 56) != processId_ ||
        littleEndian<uint32_t>(ack.data() + 60) != 0 ||
        littleEndian<uint32_t>(ack.data() + 64) != 0) {
        (void)terminate();
        return false;
    }
    constexpr std::array<uint8_t, 4> helloPayload{};
    if (!writeFrame(MOTCHI_SP_V2_HELLO, 0, helloPayload) || reader.read(&HelperProcess::readCallback, this) !=
        PipeV2Reader::Result::Frame || reader.type() != MOTCHI_SP_V2_HELLO_ACK ||
        reader.receipt().id != context.pairId) {
        (void)terminate();
        return false;
    }
    return true;
}

bool HelperProcess::readExactBefore(uint8_t* bytes, size_t size, uint64_t deadline) noexcept {
    if (!parentOutput_ || !bytes || size == 0) return false;
    size_t done = 0;
    while (done < size) {
        if (stopRequested_.requested() || GetTickCount64() >= deadline || (cancellation_ && generation_ != 0 &&
            cancellation_->requestedGeneration() == generation_)) return false;
        DWORD available = 0;
        if (!PeekNamedPipe(parentOutput_.get(), nullptr, 0, nullptr, &available, nullptr)) return false;
        if (available == 0) {
            if (process_ && WaitForSingleObject(process_.get(), 0) == WAIT_OBJECT_0) {
                // Same exit race as readExact: drain a last frame written before exit.
                if (!PeekNamedPipe(parentOutput_.get(), nullptr, 0, nullptr, &available, nullptr) ||
                    available == 0) return false;
            } else {
                Sleep(4); continue;
            }
        }
        const DWORD wanted = static_cast<DWORD>(std::min<size_t>(size - done, available));
        DWORD count = 0;
        if (!ReadFile(parentOutput_.get(), bytes + done, wanted, &count, nullptr) || count == 0 || count > wanted)
            return false;
        done += count;
    }
    return GetTickCount64() < deadline;
}

bool HelperProcess::readExact(std::span<uint8_t> bytes) noexcept {
    if (bytes.empty()) return true;
    size_t done = 0;
    while (done < bytes.size()) {
        if (stopRequested_.requested()) return false;
        if (readPoll_ && !readPoll_(readPollContext_)) return false;
        // Cancellation must not interrupt a partially consumed frame. The
        // single read owner polls the pin gate here, sends CANCEL when allowed,
        // then keeps draining the exact frame and the helper's acknowledgement.
        if (generation_ != 0 && cancellation_ && !cancelSent_ &&
            cancellation_->requestedGeneration() == generation_ && reader_ && beforeCancelWrite_) {
            const auto gate = beforeCancelWrite_(beforeCancelWriteContext_);
            if (gate == CancelGate::Abort) return false;
            if (gate == CancelGate::Write &&
                !reader_->sendOperationFrame(MOTCHI_SP_V2_CANCEL, generation_, *cancellation_,
                                              &HelperProcess::writeNonceCallback, this)) return false;
        }
        uint64_t readDeadline = deadline_;
        if (cancelSent_ && cancellation_) {
            const uint64_t cleanupDeadline = cancellation_->retirementDeadline(generation_);
            if (cleanupDeadline == 0) return false;
            readDeadline = std::min(readDeadline, cleanupDeadline);
        }
        const uint64_t now = cancellation_ ? cancellation_->monotonicNowMs() : GetTickCount64();
        if (now >= readDeadline) return false;
        if (testRead_) {
            size_t count = 0;
            if (!testRead_(testIoContext_, bytes.subspan(done), count) || count > bytes.size() - done) return false;
            if (count == 0) { Sleep(static_cast<DWORD>(std::min<uint64_t>(1, readDeadline - now))); continue; }
            done += count;
            continue;
        }
        DWORD available = 0;
        if (!PeekNamedPipe(parentOutput_.get(), nullptr, 0, nullptr, &available, nullptr)) return false;
        if (available == 0) {
            if (testBeforeExitObserve_) testBeforeExitObserve_(testBeforeExitContext_);
            if (process_ && WaitForSingleObject(process_.get(), 0) == WAIT_OBJECT_0) {
                // The helper may write its last frame after the peek above and exit
                // before this observation. Peek again and drain it; an empty pipe
                // after exit is the only failure here.
                if (!PeekNamedPipe(parentOutput_.get(), nullptr, 0, nullptr, &available, nullptr) ||
                    available == 0) return false;
            } else {
                Sleep(static_cast<DWORD>(std::min<uint64_t>(4, readDeadline - now))); continue;
            }
        }
        const DWORD wanted = static_cast<DWORD>(std::min<size_t>(bytes.size() - done, available));
        DWORD count = 0;
        if (!ReadFile(parentOutput_.get(), bytes.data() + done, wanted, &count, nullptr) || count == 0 || count > wanted)
            return false;
        done += count;
    }
    uint64_t readDeadline = deadline_;
    if (cancelSent_ && cancellation_) {
        const uint64_t cleanupDeadline = cancellation_->retirementDeadline(generation_);
        if (cleanupDeadline == 0) return false;
        readDeadline = std::min(readDeadline, cleanupDeadline);
    }
    const uint64_t now = cancellation_ ? cancellation_->monotonicNowMs() : GetTickCount64();
    return now < readDeadline;
}

bool HelperProcess::writeAll(std::span<const uint8_t> bytes, uint64_t deadline) noexcept {
    if (testWrite_) {
        if (!testWrite_(testIoContext_, bytes)) return false;
        // A successful write callback can still report after the host cutoff.
        // Callers for cleanup-capable frames have already latched custody.
        return (cancellation_ ? cancellation_->monotonicNowMs() : GetTickCount64()) < deadline;
    }
    if (!parentInput_ || bytes.empty() || (cancellation_ ? cancellation_->monotonicNowMs() : GetTickCount64()) >= deadline)
        return false;
    size_t done = 0;
    while (done < bytes.size()) {
        DWORD count = 0;
        const DWORD wanted = static_cast<DWORD>(std::min<size_t>(bytes.size() - done, MAXDWORD));
        if (!WriteFile(parentInput_.get(), bytes.data() + done, wanted, &count, nullptr) || count == 0 || count > wanted)
            return false;
        done += count;
        if ((cancellation_ ? cancellation_->monotonicNowMs() : GetTickCount64()) >= deadline) return false;
    }
    return true;
}

bool HelperProcess::writeFrame(uint16_t type, uint32_t generation,
                               std::span<const uint8_t> payload) noexcept {
    uint64_t writeDeadline = deadline_;
    if (type == MOTCHI_SP_V2_CANCEL || type == MOTCHI_SP_V2_SHUTDOWN || cancelSent_) {
        if (!cancellation_) return false;
        // generation_ is the controller namespace. `generation` is the pipe
        // namespace (zero for SHUTDOWN), so it must never key cancellation.
        const uint64_t reportedDeadline = cancellation_->retirementDeadline(generation_);
        if (cleanupDeadline_ == 0 && reportedDeadline != 0) cleanupDeadline_ = reportedDeadline;
        if (type == MOTCHI_SP_V2_CANCEL && cleanupDeadline_ == 0) return false;
        if (cleanupDeadline_ != 0) writeDeadline = std::min(writeDeadline, cleanupDeadline_);
    }
    if (payload.size() > MOTCHI_SP_V2_MAX_PAYLOAD || outputSequence_ == UINT32_MAX ||
        (cancellation_ ? cancellation_->monotonicNowMs() : GetTickCount64()) >= writeDeadline)
        return false;
    std::array<uint8_t, MOTCHI_SP_V2_HEADER_SIZE + MOTCHI_SP_V2_MAX_PAYLOAD> frame{};
    frame[0] = 'M'; frame[1] = 'T'; frame[2] = 'S'; frame[3] = 'P';
    frame[4] = MOTCHI_SP_V2_MAJOR;
    frame[5] = MOTCHI_SP_V2_MINOR;
    frame[6] = static_cast<uint8_t>(type);
    frame[7] = static_cast<uint8_t>(type >> 8);
    const uint32_t seq = outputSequence_ + 1;
    for (size_t i = 0; i < 4; ++i) {
        frame[12 + i] = static_cast<uint8_t>(seq >> (i * 8));
        frame[16 + i] = static_cast<uint8_t>(generation >> (i * 8));
        frame[20 + i] = static_cast<uint8_t>(payload.size() >> (i * 8));
    }
    std::copy(payload.begin(), payload.end(), frame.begin() + MOTCHI_SP_V2_HEADER_SIZE);
    const bool result = writeAll(std::span<const uint8_t>(frame).first(MOTCHI_SP_V2_HEADER_SIZE + payload.size()),
                                 writeDeadline);
    if (result) outputSequence_ = seq;
    return result;
}

bool HelperProcess::writePayload(uint16_t type, uint32_t generation,
                                 std::span<const uint8_t> payload) noexcept {
    if (type == MOTCHI_SP_V2_CANCEL) cancelAttempted_ = true;
    if (type == MOTCHI_SP_V2_LAUNCH_OUTCOME && payload.size() == MOTCHI_SP_V2_PAYLOAD_LAUNCH_OUTCOME &&
        (payload[0] == MOTCHI_SP_V2_OUTCOME_FAILED || payload[0] == MOTCHI_SP_V2_OUTCOME_ABANDONED))
        outcomeMayClean_ = true;
    if (type == MOTCHI_SP_V2_DEVICE_AUTH || type == MOTCHI_SP_V2_SELECT_BUILD)
        wireGeneration_ = generation;
    if (type == MOTCHI_SP_V2_SHUTDOWN) shutdownAttempted_ = true;
    const bool result = writeFrame(type, generation, payload);
    // A failed cleanup-capable outcome write leaves the helper possibly cleaning.
    // Latch the host cutoff so no later wait starts a fresh window past it.
    if (!result && outcomeMayClean_ && cleanupDeadline_ == 0) cleanupDeadline_ = deadline_;
    if (!result && !cleanupMayBeActive()) (void)terminate();
    return result;
}

bool HelperProcess::writeNonce(uint16_t type, uint32_t generation, const HandoffNonce& nonce) noexcept {
    if (type == MOTCHI_SP_V2_CANCEL) {
        if (beforeCancelWrite_ && beforeCancelWrite_(beforeCancelWriteContext_) != CancelGate::Write) return false;
        const bool sent = writePayload(type, wireGeneration_, {});
        if (sent) cancelSent_ = true;
        return sent;
    }
    return writePayload(type, generation, nonce);
}

bool HelperProcess::waitForExit(uint32_t timeoutMs, uint32_t& exitCode) noexcept {
    if (!process_) return false;
    const DWORD result = WaitForSingleObject(process_.get(), timeoutMs);
    DWORD code = 0;
    if (result != WAIT_OBJECT_0 || !GetExitCodeProcess(process_.get(), &code)) return false;
    exitCode = code;
    reset();
    return true;
}

bool HelperProcess::terminate() noexcept {
    if (cleanupMayBeActive()) {
        quarantine();
        return false;
    }
    if (testTerminate_) {
        testTerminate_(testIoContext_);
        return false;
    }
    if (!process_) { reset(); return true; }
    return detail::waitThenRelease(
        [this] {
            if (jobAssigned_ && job_) (void)TerminateJobObject(job_.get(), ERROR_CANCELLED);
            else (void)TerminateProcess(process_.get(), ERROR_CANCELLED);
            return process_ && WaitForSingleObject(process_.get(), kLaunchCleanupMs) == WAIT_OBJECT_0;
        },
        [this] { reset(); });
}

void HelperProcess::quarantine() noexcept {
    // Closing a kill-on-job-close handle would terminate an owned helper whose
    // cleanup may still be active. Retain that job handle until parent exit.
    if (job_) (void)job_.release();
    parentInput_ = detail::Handle{};
    parentOutput_ = detail::Handle{};
    process_ = detail::Handle{};
    job_ = detail::Handle{};
    image_ = VerifiedImagePin{};
    processId_ = generation_ = wireGeneration_ = outputSequence_ = 0;
    deadline_ = 0;
    cleanupDeadline_ = 0;
    cancelAttempted_ = false;
    cancelSent_ = false;
    outcomeMayClean_ = false;
    shutdownAttempted_ = false;
    quarantined_ = true;
    jobAssigned_ = false;
    reader_ = nullptr;
    cancellation_ = nullptr;
    testRead_ = nullptr;
    testWrite_ = nullptr;
    testTerminate_ = nullptr;
    testIoContext_ = nullptr;
}

void HelperProcess::reset() noexcept {
    parentInput_ = detail::Handle{};
    parentOutput_ = detail::Handle{};
    process_ = detail::Handle{};
    job_ = detail::Handle{};
    image_ = VerifiedImagePin{};
    processId_ = generation_ = wireGeneration_ = outputSequence_ = 0;
    deadline_ = 0;
    cleanupDeadline_ = 0;
    cancelAttempted_ = false;
    cancelSent_ = false;
    outcomeMayClean_ = false;
    shutdownAttempted_ = false;
    quarantined_ = false;
    jobAssigned_ = false;
    reader_ = nullptr;
    cancellation_ = nullptr;
    readPoll_ = nullptr;
    readPollContext_ = nullptr;
    testRead_ = nullptr;
    testWrite_ = nullptr;
    testTerminate_ = nullptr;
    testIoContext_ = nullptr;
    testBeforeExitObserve_ = nullptr;
    testBeforeExitContext_ = nullptr;
}

bool HelperProcess::readCallback(void* context, std::span<uint8_t> bytes) noexcept {
    return context && static_cast<HelperProcess*>(context)->readExact(bytes);
}

bool HelperProcess::writePayloadCallback(void* context, uint16_t type, uint32_t generation,
                                        std::span<const uint8_t> payload) noexcept {
    return context && static_cast<HelperProcess*>(context)->writePayload(type, generation, payload);
}

bool HelperProcess::writeNonceCallback(void* context, uint16_t type, uint32_t generation,
                                       const HandoffNonce& nonce) noexcept {
    return context && static_cast<HelperProcess*>(context)->writeNonce(type, generation, nonce);
}

}  // namespace motchi::startup::launch
