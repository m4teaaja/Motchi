// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/startup/launch/runtime_process.h"

#include <algorithm>
#include <array>
#include <cwchar>
#include <string>
#include <utility>
#include <vector>

#include <bcrypt.h>
#include <shlobj.h>

#ifndef MOTCHI_SIGNED_SMOKE_BYTES
#define MOTCHI_SIGNED_SMOKE_BYTES 3070976ull
#endif

namespace {

using namespace motchi::startup;
using namespace motchi::startup::launch;

constexpr std::array<uint8_t, 32> kRuntimeDigest{
    0x2d, 0x16, 0xc9, 0x0f, 0xd0, 0x35, 0x32, 0xee,
    0x91, 0xd5, 0xb3, 0x01, 0xe7, 0x7a, 0xf8, 0x04,
    0x16, 0xf6, 0x5f, 0x5b, 0x90, 0x4c, 0x1a, 0x88,
    0x53, 0x64, 0xed, 0x45, 0xcf, 0xb3, 0x68, 0x54};
constexpr uint64_t kRuntimeSize = MOTCHI_SIGNED_SMOKE_BYTES;

class TestProvider final : public Provider {
public:
    bool beginAuthentication(uint32_t) noexcept override { return true; }
    bool selectBuild(uint32_t, uint8_t) noexcept override { return true; }
};

class TestLaunchAdapter final : public VerifiedLaunchAdapter {
public:
    bool enqueueVerifiedLaunch(uint32_t generation, const VerifiedHandoff& handoff,
                               uint64_t expiresMs) noexcept override {
        generation_ = generation;
        handoff_ = handoff;
        expiresMs_ = expiresMs;
        return true;
    }
    bool enqueueConsumeReady(uint32_t, const VerifiedHandoff&, uint64_t) noexcept override { return false; }
    void retireTransportAfterOutcomeRejection(uint32_t) noexcept override {}
    bool enqueueLaunchOutcome(uint32_t, uint8_t) noexcept override { return true; }

    bool launch(RuntimeProcess& process, VerifiedImagePin&& pin, const Cancellation& cancellation) noexcept {
        return generation_ != 0 && cancellation.launchAllowed(generation_, expiresMs_) &&
            process.start(std::move(pin), handoff_, generation_, handoff_.pipePairId, expiresMs_,
                          cancellation, true);
    }

    uint32_t generation_ = 0;
    uint64_t expiresMs_ = 0;
    VerifiedHandoff handoff_{};
};

bool removeOwnedSettings(const std::wstring& qaRuntimeRoot, const std::wstring& settingsPath) noexcept;

struct StageCleanup final {
    std::wstring image;
    std::wstring stage;
    std::wstring session;
    std::wstring settingsRoot;
    std::wstring settings;
    bool settingsOwned = false;

    bool clean() noexcept {
        bool ok = true;
        if (!image.empty() && GetFileAttributesW(image.c_str()) != INVALID_FILE_ATTRIBUTES)
            ok = DeleteFileW(image.c_str()) != FALSE && ok;
        if (!stage.empty() && GetFileAttributesW(stage.c_str()) != INVALID_FILE_ATTRIBUTES)
            ok = RemoveDirectoryW(stage.c_str()) != FALSE && ok;
        if (!session.empty() && GetFileAttributesW(session.c_str()) != INVALID_FILE_ATTRIBUTES)
            ok = RemoveDirectoryW(session.c_str()) != FALSE && ok;
        if (settingsOwned && !settings.empty() && GetFileAttributesW(settings.c_str()) != INVALID_FILE_ATTRIBUTES)
            ok = removeOwnedSettings(settingsRoot, settings) && ok;
        return ok;
    }
    ~StageCleanup() { (void)clean(); }
};

bool removeQaTreeContents(const std::wstring& directory) noexcept {
    std::wstring pattern;
    try { pattern = directory + L"\\*"; }
    catch (...) { return false; }
    WIN32_FIND_DATAW entry{};
    HANDLE raw = FindFirstFileW(pattern.c_str(), &entry);
    if (raw == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    bool ok = true;
    do {
        if (std::wcscmp(entry.cFileName, L".") == 0 || std::wcscmp(entry.cFileName, L"..") == 0) continue;
        std::wstring child;
        try { child = directory + L"\\" + entry.cFileName; }
        catch (...) { ok = false; break; }
        if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if ((entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                ok = RemoveDirectoryW(child.c_str()) != FALSE && ok;
            } else {
                ok = removeQaTreeContents(child) && ok;
                ok = RemoveDirectoryW(child.c_str()) != FALSE && ok;
            }
        } else {
            ok = DeleteFileW(child.c_str()) != FALSE && ok;
        }
    } while (FindNextFileW(raw, &entry));
    const DWORD findError = GetLastError();
    FindClose(raw);
    return ok && findError == ERROR_NO_MORE_FILES;
}

bool removeOwnedSettings(const std::wstring& qaRuntimeRoot, const std::wstring& settingsPath) noexcept {
    if (qaRuntimeRoot.empty() || settingsPath.size() <= qaRuntimeRoot.size() + 1 ||
        CompareStringOrdinal(settingsPath.data(), static_cast<int>(qaRuntimeRoot.size()),
                             qaRuntimeRoot.data(), static_cast<int>(qaRuntimeRoot.size()), TRUE) != CSTR_EQUAL ||
        settingsPath[qaRuntimeRoot.size()] != L'\\') return false;
    const DWORD attributes = GetFileAttributesW(settingsPath.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
    if ((attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != FILE_ATTRIBUTE_DIRECTORY)
        return false;
    return removeQaTreeContents(settingsPath) && RemoveDirectoryW(settingsPath.c_str());
}

bool protectedReplacementRefused(const std::wstring& imagePath, const std::wstring& stageRoot,
                                 StageCleanup& cleanup) noexcept {
    std::wstring replacement = imagePath + L".replacement";
    if (MoveFileExW(imagePath.c_str(), replacement.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        cleanup.image = replacement;
        if (MoveFileExW(replacement.c_str(), imagePath.c_str(), MOVEFILE_REPLACE_EXISTING))
            cleanup.image = imagePath;
        return false;
    }
    const DWORD fileError = GetLastError();
    if (fileError != ERROR_SHARING_VIOLATION && fileError != ERROR_ACCESS_DENIED) return false;
    std::wstring movedRoot = stageRoot + L".replacement";
    if (MoveFileExW(stageRoot.c_str(), movedRoot.c_str(), 0)) {
        cleanup.stage = movedRoot;
        if (MoveFileExW(movedRoot.c_str(), stageRoot.c_str(), 0)) cleanup.stage = stageRoot;
        return false;
    }
    const DWORD directoryError = GetLastError();
    return directoryError == ERROR_SHARING_VIOLATION || directoryError == ERROR_ACCESS_DENIED;
}

std::wstring localAppData() {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &path))) return {};
    std::wstring result(path);
    CoTaskMemFree(path);
    return result;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 2 || !argv[1] || !*argv[1]) return 2;
    VerifiedImagePin sourcePin;
    if (!VerifiedImagePin::openFixedImage(argv[1], kRuntimeDigest, kRuntimeSize, sourcePin)) return 3;

    const std::wstring local = localAppData();
    if (local.empty()) return 4;
    const std::wstring qaRoot = local + L"\\MotchiStandaloneQA";
    if (!CreateDirectoryW(qaRoot.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return 5;
    std::wstring sessionRoot;
    std::wstring stageRoot;
    StageCleanup cleanup;
    for (uint32_t attempt = 0; attempt < 8; ++attempt) {
        sessionRoot = qaRoot + L"\\runtime-smoke-" + std::to_wstring(GetTickCount64() + attempt);
        if (CreateDirectoryW(sessionRoot.c_str(), nullptr)) break;
        sessionRoot.clear();
        if (GetLastError() != ERROR_ALREADY_EXISTS) return 6;
    }
    if (sessionRoot.empty()) return 7;
    cleanup.session = sessionRoot;
    stageRoot = sessionRoot + L"\\";
    constexpr wchar_t hex[] = L"0123456789abcdef";
    for (uint8_t byte : kRuntimeDigest) {
        stageRoot.push_back(hex[byte >> 4]);
        stageRoot.push_back(hex[byte & 15]);
    }
    if (!CreateDirectoryW(stageRoot.c_str(), nullptr)) {
        return 8;
    }
    cleanup.stage = stageRoot;
    const std::wstring stagedImagePath = stageRoot + L"\\runtime.part";
    cleanup.image = stagedImagePath;
    if (!CopyFileW(argv[1], stagedImagePath.c_str(), TRUE)) {
        return 9;
    }

    VerifiedImagePin image;
    if (!VerifiedImagePin::openFixedImage(stagedImagePath, kRuntimeDigest, kRuntimeSize, image) ||
        !protectedReplacementRefused(stagedImagePath, stageRoot, cleanup)) {
        return 10;
    }

    TestProvider provider;
    TestLaunchAdapter launch;
    StartupController controller(provider, startupMonotonicMs, &launch);
    if (!controller.begin()) return 11;
    constexpr std::array<uint8_t, 1> channels{MOTCHI_STARTUP_V2_CHANNEL_DEV};
    if (controller.authenticated(1, channels, false) != EventResult::Applied ||
        !controller.selectBuild(MOTCHI_STARTUP_V2_CHANNEL_DEV)) return 12;
    const uint32_t generation = controller.generation();
    if (controller.progress(generation, {Stage::VerifyMetadata, 0, 0}) != EventResult::Applied ||
        controller.progress(generation, {Stage::Download, 0, 0}) != EventResult::Applied ||
        controller.progress(generation, {Stage::VerifyArtifact, 0, 0}) != EventResult::Applied) return 13;

    VerifiedHandoff handoff{};
    handoff.profile = MOTCHI_STARTUP_V2_PROFILE_STANDALONE_DEV;
    handoff.channel = MOTCHI_STARTUP_V2_CHANNEL_DEV;
    handoff.size = kRuntimeSize;
    handoff.digest = kRuntimeDigest;
    if (BCryptGenRandom(nullptr, handoff.nonce.data(), static_cast<ULONG>(handoff.nonce.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return 14;
    if (handoff.nonce == HandoffNonce{}) handoff.nonce[0] = 1;
    handoff.receivedMs = startupMonotonicMs();
    handoff.validForMs = 60'000;
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&handoff.pipePairId), sizeof(handoff.pipePairId),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return 14;
    if (handoff.pipePairId == 0) handoff.pipePairId = 1;
    cleanup.settingsRoot = local + L"\\MotchiStandaloneQA\\runtime";
    cleanup.settings = cleanup.settingsRoot + L"\\";
    constexpr wchar_t pairHex[] = L"0123456789abcdef";
    for (size_t shift = 0; shift < 16; ++shift) {
        const size_t nibble = 15 - shift;
        cleanup.settings.push_back(pairHex[(handoff.pipePairId >> (nibble * 4)) & 0x0f]);
    }
    if (GetFileAttributesW(cleanup.settings.c_str()) != INVALID_FILE_ATTRIBUTES) return 14;
    cleanup.settingsOwned = true;
    if (controller.artifactVerified(generation, handoff) != EventResult::Applied) return 15;

    RuntimeProcess process;
    const auto cancellation = controller.cancellation();
    if (!cancellation || !launch.launch(process, std::move(image), *cancellation)) return 16;
    if (controller.runtimeResult(generation, handoff.nonce, true) != EventResult::Applied) {
        (void)process.terminateStartup();
        return 17;
    }
    const uint64_t hostWaitUntil = startupMonotonicMs() + 2'000;
    while (controller.hostOutcome() == HostOutcome::Pending && startupMonotonicMs() < hostWaitUntil) Sleep(5);
    if (controller.hostOutcome() != HostOutcome::MotchiReady) {
        (void)process.terminateStartup();
        return 18;
    }
    uint32_t exitCode = 0;
    const bool exited = process.waitForExit(60'000, exitCode);
    if (!exited) (void)process.terminateStartup();
    sourcePin = VerifiedImagePin{};
    image = VerifiedImagePin{};
    const bool removed = cleanup.clean();
    return exited && exitCode == 0 && removed ? 0 : 19;
}
