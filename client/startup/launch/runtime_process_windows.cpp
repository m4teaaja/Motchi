// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/startup/launch/runtime_process.h"
#include "motchi/startup/launch/runtime_retirement.h"
#include "motchi/startup/launch/process_retirement.h"

#include <array>
#include <string>
#include <vector>

#include <shlobj.h>

namespace motchi::startup::launch {
namespace {

constexpr wchar_t kChildSwitch[] = L"--motchi-startup-child-v1";
constexpr uint32_t kLaunchCleanupMs = 2'000;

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

bool processImageMatches(HANDLE process, const VerifiedImagePin& image, uint32_t expectedPid) noexcept {
    std::array<wchar_t, 32768> path{};
    DWORD length = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &length) || length == 0 || length >= path.size())
        return false;
    std::wstring full;
    try {
        const std::wstring_view imagePath(path.data(), length);
        if (imagePath.starts_with(L"\\\\?\\")) full.assign(imagePath);
        else full.assign(L"\\\\?\\").append(path.data(), length);
    }
    catch (...) { return false; }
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
    } catch (...) {
        return false;
    }
}

bool directoryWithoutReparse(std::wstring_view path) noexcept {
    std::wstring full;
    try { full.assign(path); }
    catch (...) { return false; }
    HANDLE raw = CreateFileW(full.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return false;
    detail::Handle opened(raw);
    BY_HANDLE_FILE_INFORMATION info{};
    return GetFileInformationByHandle(raw, &info) &&
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ==
            FILE_ATTRIBUTE_DIRECTORY;
}

bool createDirectoryComponent(std::wstring_view path, bool requireNew) noexcept {
    std::wstring full;
    try { full.assign(path); }
    catch (...) { return false; }
    if (!CreateDirectoryW(full.c_str(), nullptr)) {
        if (requireNew || GetLastError() != ERROR_ALREADY_EXISTS) return false;
    }
    return directoryWithoutReparse(full);
}

bool pairedSettingsDirectory(uint64_t pairId, std::wstring& rootOutput, std::wstring& output) noexcept {
    if (pairId == 0) return false;
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &local))) return false;
    std::wstring root;
    std::wstring qa;
    std::wstring qaRuntime;
    std::wstring pair;
    try {
        root.assign(local);
        qa = root + L"\\MotchiStandaloneQA";
        qaRuntime = root + L"\\MotchiStandaloneQA\\runtime";
        pair = qaRuntime + L"\\";
        constexpr wchar_t hex[] = L"0123456789abcdef";
        for (size_t shift = 0; shift < 16; ++shift) {
            const size_t nibble = 15 - shift;
            pair.push_back(hex[(pairId >> (nibble * 4)) & 0x0f]);
        }
    } catch (...) {
        CoTaskMemFree(local);
        return false;
    }
    CoTaskMemFree(local);
    if (!directoryWithoutReparse(root) || !createDirectoryComponent(qa, false) ||
        !createDirectoryComponent(qaRuntime, false) || !createDirectoryComponent(pair, true)) return false;
    rootOutput = std::move(qaRuntime);
    output = std::move(pair);
    return true;
}

bool retireScopedResources(VerifiedImagePin& image, const std::wstring& settingsRoot,
                            const std::wstring& workingDirectory, uint64_t pairId) noexcept {
    const bool stageRemoved = image.retireStagedImage();
    image = VerifiedImagePin{};
    const bool settingsRemoved = retirePairedRuntimeSettings(settingsRoot, workingDirectory, pairId);
    return stageRemoved && settingsRemoved;
}

struct SettingsCleanupGuard final {
    const std::wstring& root;
    const std::wstring& path;
    uint64_t pairId;
    bool childStarted = false;
    bool childExited = false;
    bool released = false;

    ~SettingsCleanupGuard() {
        if (!released && (!childStarted || childExited))
            (void)retirePairedRuntimeSettings(root, path, pairId);
    }
};

bool createPipes(detail::Handle& childInput, detail::Handle& parentInput,
                 detail::Handle& parentOutput, detail::Handle& childOutput,
                 detail::Handle& childError) noexcept {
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
    HANDLE rawError = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (rawError == INVALID_HANDLE_VALUE) return false;
    childError = detail::Handle(rawError);
    return true;
}

bool readReady(HANDLE output, HANDLE process, uint64_t hostDeadline, uint32_t generation,
               uint64_t pairId, const VerifiedHandoff& handoff, const StartupLaunchContext& context,
               const Cancellation& cancellation, uint32_t processId,
               StartupReadyNotice& notice) noexcept {
    for (;;) {
        const uint64_t now = GetTickCount64();
        if (now >= hostDeadline || !cancellation.readinessAllowed(generation)) return false;
        DWORD available = 0;
        if (!PeekNamedPipe(output, nullptr, 0, nullptr, &available, nullptr)) return false;
        if (available >= sizeof(notice)) break;
        if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) return false;
        Sleep(5);
    }
    if (!transfer(output, &notice, static_cast<DWORD>(sizeof(notice)), false)) return false;
    return notice.magic == kStartupReadyMagic && notice.version == kStartupHandshakeVersion &&
        notice.size == sizeof(notice) && notice.hostEpochStartMs == context.hostEpochStartMs &&
        notice.hostDeadlineMs == context.hostDeadlineMs && notice.pairId == pairId &&
        notice.generation == generation && notice.profile == handoff.profile && notice.nonce == handoff.nonce &&
        notice.processId == processId && notice.runtimeGeneration != 0 && notice.status == 0 && notice.reserved == 0 &&
        GetTickCount64() < hostDeadline && cancellation.readinessAllowed(generation);
}

}  // namespace

bool RuntimeProcess::start(VerifiedImagePin&& image, const VerifiedHandoff& handoff,
                           uint32_t generation, uint64_t pairId, uint64_t expiresMs,
                           const Cancellation& cancellation, bool showWindow) noexcept {
    const uint64_t initialNow = GetTickCount64();
    if (running() || !image.imageHandle() || generation == 0 || pairId == 0 ||
        handoff.profile != MOTCHI_STARTUP_V2_PROFILE_STANDALONE_DEV || handoff.pipePairId != pairId ||
        handoff.nonce == HandoffNonce{} || handoff.size == 0 || expiresMs <= initialNow ||
        expiresMs - initialNow > 120'000 || !cancellation.launchAllowed(generation, expiresMs)) return false;

    const uint64_t epochStart = GetTickCount64();
    StartupLaunchContext context{};
    context.hostEpochStartMs = epochStart;
    context.hostDeadlineMs = cancellation.hostDeadlineMs();
    context.pairId = pairId;
    context.generation = generation;
    context.profile = handoff.profile;
    context.nonce = handoff.nonce;
    if (context.hostDeadlineMs <= context.hostEpochStartMs ||
        context.hostDeadlineMs - context.hostEpochStartMs > 120'000) return false;

    detail::Handle localJob(CreateJobObjectW(nullptr, nullptr));
    if (!localJob) return false;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jobLimits{};
    jobLimits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    jobLimits.BasicLimitInformation.ActiveProcessLimit = 1;
    if (!SetInformationJobObject(localJob.get(), JobObjectExtendedLimitInformation, &jobLimits, sizeof(jobLimits)))
        return false;

    detail::Handle childInput, parentInput, parentOutput, childOutput, childError;
    if (!createPipes(childInput, parentInput, parentOutput, childOutput, childError)) return false;

    SIZE_T attributeBytes = 0;
    (void)InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
    if (attributeBytes == 0) return false;
    std::vector<uint8_t> attributeStorage;
    try { attributeStorage.resize(attributeBytes); }
    catch (...) { return false; }
    auto* attributes = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attributeBytes)) return false;
    AttributeList attributeList{attributes};
    std::array<HANDLE, 3> inherited{childInput.get(), childOutput.get(), childError.get()};
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
                                   sizeof(inherited), nullptr, nullptr)) return false;
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = attributes;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = showWindow ? SW_SHOWNORMAL : SW_HIDE;
    startup.StartupInfo.hStdInput = childInput.get();
    startup.StartupInfo.hStdOutput = childOutput.get();
    startup.StartupInfo.hStdError = childError.get();
    PROCESS_INFORMATION processInfo{};
    detail::Handle processThread;
    std::wstring application;
    std::wstring workingDirectory;
    std::wstring settingsRoot;
    std::wstring environment;
    std::wstring commandLine;
    SettingsCleanupGuard settingsCleanup{settingsRoot, workingDirectory, pairId};
    try {
        application.assign(image.imagePath());
        const size_t slash = application.find_last_of(L'\\');
        if (slash == std::wstring::npos || application.find(L'"') != std::wstring::npos) return false;
        if (!pairedSettingsDirectory(pairId, settingsRoot, workingDirectory)) return false;
        commandLine = kChildSwitch;
    } catch (...) {
        return false;
    }
    if (!makeMinimalEnvironment(environment)) return false;
    const BOOL created = CreateProcessW(application.c_str(), commandLine.data(), nullptr, nullptr, TRUE,
        CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
        environment.data(), workingDirectory.c_str(), &startup.StartupInfo, &processInfo);
    if (!created) return false;
    settingsCleanup.childStarted = true;
    detail::Handle localProcess(processInfo.hProcess);
    processThread = detail::Handle(processInfo.hThread);
    childInput = detail::Handle{};
    childOutput = detail::Handle{};
    childError = detail::Handle{};
    bool childAssigned = false;
    const auto terminateOwnedChild = [&](DWORD reason) {
        if (childAssigned) (void)TerminateJobObject(localJob.get(), reason);
        else (void)TerminateProcess(localProcess.get(), reason);
        settingsCleanup.childExited = detail::waitThenRelease(
            [&] { return WaitForSingleObject(localProcess.get(), kLaunchCleanupMs) == WAIT_OBJECT_0; }, [] {});
        if (settingsCleanup.childExited) return true;
        process_ = std::move(localProcess);
        job_ = std::move(localJob);
        image_ = std::move(image);
        settingsRoot_ = std::move(settingsRoot);
        workingDirectory_ = std::move(workingDirectory);
        pairId_ = pairId;
        processId_ = processInfo.dwProcessId;
        runtimeGeneration_ = 0;
        scopedCleanupAuthorized_ = false;
        cleanupSucceeded_ = false;
        jobAssigned_ = childAssigned;
        settingsCleanup.released = true;
        return false;
    };
    childAssigned = AssignProcessToJobObject(localJob.get(), localProcess.get()) != FALSE;
    if (!childAssigned ||
        !processImageMatches(localProcess.get(), image, processInfo.dwProcessId) ||
        GetTickCount64() >= expiresMs || !cancellation.launchAllowed(generation, expiresMs)) {
        (void)terminateOwnedChild(ERROR_CANCELLED);
        return false;
    }
    if (!transfer(parentInput.get(), &context, static_cast<DWORD>(sizeof(context)), true)) {
        (void)terminateOwnedChild(ERROR_BROKEN_PIPE);
        return false;
    }
    parentInput = detail::Handle{};
    if (GetTickCount64() >= expiresMs || !cancellation.launchAllowed(generation, expiresMs) ||
        ResumeThread(processThread.get()) == static_cast<DWORD>(-1)) {
        (void)terminateOwnedChild(ERROR_CANCELLED);
        return false;
    }
    processThread = detail::Handle{};
    StartupReadyNotice notice{};
    if (!readReady(parentOutput.get(), localProcess.get(), context.hostDeadlineMs, generation, pairId, handoff, context,
                   cancellation, processInfo.dwProcessId, notice)) {
        (void)terminateOwnedChild(ERROR_TIMEOUT);
        return false;
    }
    parentOutput = detail::Handle{};
    job_ = std::move(localJob);
    process_ = std::move(localProcess);
    image_ = std::move(image);
    settingsRoot_ = std::move(settingsRoot);
    workingDirectory_ = std::move(workingDirectory);
    pairId_ = pairId;
    processId_ = processInfo.dwProcessId;
    runtimeGeneration_ = notice.runtimeGeneration;
    scopedCleanupAuthorized_ = false;
    cleanupSucceeded_ = true;
    jobAssigned_ = childAssigned;
    settingsCleanup.released = true;
    return true;
}

bool RuntimeProcess::waitForExit(uint32_t timeoutMs, uint32_t& exitCode) noexcept {
    if (!running()) return false;
    const DWORD result = WaitForSingleObject(process_.get(), timeoutMs);
    DWORD code = 0;
    if (result != WAIT_OBJECT_0 || !GetExitCodeProcess(process_.get(), &code)) return false;
    exitCode = code;
    process_ = detail::Handle{};
    job_ = detail::Handle{};
    jobAssigned_ = false;
    if (scopedCleanupAuthorized_) {
        cleanupSucceeded_ = retireScopedResources(image_, settingsRoot_, workingDirectory_, pairId_);
    } else {
        image_ = VerifiedImagePin{};
        cleanupSucceeded_ = retirePairedRuntimeSettings(settingsRoot_, workingDirectory_, pairId_);
    }
    settingsRoot_.clear();
    workingDirectory_.clear();
    pairId_ = 0;
    processId_ = 0;
    runtimeGeneration_ = 0;
    scopedCleanupAuthorized_ = false;
    return true;
}

bool RuntimeProcess::terminateStartup() noexcept {
    if (!running()) return true;
    if (jobAssigned_ && job_) (void)TerminateJobObject(job_.get(), ERROR_CANCELLED);
    else (void)TerminateProcess(process_.get(), ERROR_CANCELLED);
    const bool exited = detail::waitThenRelease(
        [this] { return WaitForSingleObject(process_.get(), kLaunchCleanupMs) == WAIT_OBJECT_0; }, [] {});
    if (!exited) return false;
    process_ = detail::Handle{};
    job_ = detail::Handle{};
    jobAssigned_ = false;
    if (scopedCleanupAuthorized_) {
        cleanupSucceeded_ = retireScopedResources(image_, settingsRoot_, workingDirectory_, pairId_);
    } else {
        image_ = VerifiedImagePin{};
        cleanupSucceeded_ = retirePairedRuntimeSettings(settingsRoot_, workingDirectory_, pairId_);
    }
    settingsRoot_.clear();
    workingDirectory_.clear();
    pairId_ = 0;
    processId_ = 0;
    runtimeGeneration_ = 0;
    scopedCleanupAuthorized_ = false;
    return true;
}

}  // namespace motchi::startup::launch
