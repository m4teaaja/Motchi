// Copyright (c) 2026 The Motchi authors. MIT License.
#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "motchi/startup/launch/image_pin.h"
#include "motchi/startup/launch/runtime_retirement.h"
#include "../model/motchi_test.h"

#include <bcrypt.h>
#include <sddl.h>
#include <shlobj.h>

using namespace motchi::startup;
using namespace motchi::startup::launch;

namespace {

template<class Callback>
struct ScopeExit final {
    explicit ScopeExit(Callback callback) : callback(std::move(callback)) {}
    ~ScopeExit() { callback(); }
    Callback callback;
};

bool protectedDirectory(const std::wstring& path) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    ScopeExit closeToken([token] { CloseHandle(token); });
    DWORD required = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &required);
    if (required == 0) return false;
    std::vector<uint8_t> bytes(required);
    if (!GetTokenInformation(token, TokenUser, bytes.data(), required, &required)) return false;
    LPWSTR sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(bytes.data())->User.Sid, &sid)) return false;
    ScopeExit freeSid([sid] { LocalFree(sid); });
    const std::wstring sddl = L"O:" + std::wstring(sid) + L"D:P(A;OICI;FA;;;" + sid + L")(A;OICI;FA;;;SY)";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                               &descriptor, nullptr)) return false;
    ScopeExit freeDescriptor([descriptor] { LocalFree(descriptor); });
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    return CreateDirectoryW(path.c_str(), &security) != FALSE;
}

std::array<uint8_t, 32> sha256(std::span<const uint8_t> data) {
    std::array<uint8_t, 32> digest{};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    ScopeExit closeAlgorithm([algorithm] { BCryptCloseAlgorithmProvider(algorithm, 0); });
    DWORD objectLength = 0;
    DWORD returned = 0;
    if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objectLength),
                          sizeof(objectLength), &returned, 0) < 0 || objectLength == 0) return {};
    std::vector<uint8_t> object(objectLength);
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(algorithm, &hash, object.data(), objectLength, nullptr, 0, 0) < 0) return {};
    ScopeExit closeHash([hash] { BCryptDestroyHash(hash); });
    if (BCryptHashData(hash, const_cast<PUCHAR>(data.data()), static_cast<ULONG>(data.size()), 0) < 0 ||
        BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) return {};
    return digest;
}

std::wstring digestName(const std::array<uint8_t, 32>& digest) {
    constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring result;
    for (uint8_t byte : digest) {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 15]);
    }
    return result;
}

}  // namespace

TEST_CASE("startup custody transfers stage cleanup after Started and retires only owned paths") {
    PWSTR local = nullptr;
    CHECK(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &local)));
    if (!local) return;
    ScopeExit freeLocal([local] { CoTaskMemFree(local); });

    const std::wstring suffix = std::to_wstring(GetTickCount64());
    const std::filesystem::path base(local);
    const std::wstring stagingRoot = (base / (L"MotchiStandaloneQA-stage-retirement-" + suffix)).native();
    const std::wstring settingsRoot = (base / L"MotchiStandaloneQA" / L"runtime").native();
    CHECK(protectedDirectory(stagingRoot));
    if (GetFileAttributesW(stagingRoot.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    ScopeExit removeStaging([&] { std::error_code ignored; std::filesystem::remove_all(stagingRoot, ignored); });
    std::error_code createSettingsError;
    std::filesystem::create_directories(settingsRoot, createSettingsError);
    CHECK(!createSettingsError);
    if (createSettingsError) return;

    constexpr char payloadText[] = "runtime retained under supervisor custody";
    const std::span<const uint8_t> payload(reinterpret_cast<const uint8_t*>(payloadText), sizeof(payloadText) - 1);
    VerifiedHandoff handoff{};
    handoff.profile = MOTCHI_STARTUP_V2_PROFILE_STANDALONE_DEV;
    handoff.channel = MOTCHI_STARTUP_V2_CHANNEL_DEV;
    handoff.size = payload.size();
    handoff.digest = sha256(payload);
    handoff.nonce[0] = 0x31;

    const std::wstring digest = digestName(handoff.digest);
    const std::filesystem::path stageDirectory = std::filesystem::path(stagingRoot) / digest;
    CHECK(CreateDirectoryW(stageDirectory.c_str(), nullptr));
    const std::filesystem::path imagePath = stageDirectory / L"runtime.part";
    HANDLE image = CreateFileW(imagePath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(image != INVALID_HANDLE_VALUE);
    if (image == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    const bool wrote = WriteFile(image, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) &&
                       written == payload.size();
    CloseHandle(image);
    CHECK(wrote);
    if (!wrote) return;

    VerifiedImagePin pin;
    CHECK(VerifiedImagePin::open(stagingRoot, handoff, pin));
    if (!pin.imageHandle()) return;
    CHECK(pin.retireStagedImage());
    CHECK(GetFileAttributesW(imagePath.c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(stageDirectory.c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(stagingRoot.c_str()) != INVALID_FILE_ATTRIBUTES);
    pin = VerifiedImagePin{};

    // A failed removal stays retryable although the image pin is already gone.
    CHECK(CreateDirectoryW(stageDirectory.c_str(), nullptr));
    HANDLE again = CreateFileW(imagePath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(again != INVALID_HANDLE_VALUE);
    if (again == INVALID_HANDLE_VALUE) return;
    CHECK(WriteFile(again, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr));
    CloseHandle(again);
    CHECK(SetFileAttributesW(imagePath.c_str(), FILE_ATTRIBUTE_READONLY));
    CHECK(VerifiedImagePin::open(stagingRoot, handoff, pin));
    if (!pin.imageHandle()) return;
    CHECK(!pin.retireStagedImage());
    CHECK(GetFileAttributesW(imagePath.c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(SetFileAttributesW(imagePath.c_str(), FILE_ATTRIBUTE_NORMAL));
    CHECK(pin.retireStagedImage());
    CHECK(GetFileAttributesW(stageDirectory.c_str()) == INVALID_FILE_ATTRIBUTES);
    pin = VerifiedImagePin{};

    const uint64_t pairId = (GetTickCount64() << 32) | GetCurrentProcessId();
    constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring pairDirectory = settingsRoot + L"\\";
    for (size_t shift = 0; shift < 16; ++shift) {
        const size_t nibble = 15 - shift;
        pairDirectory.push_back(hex[(pairId >> (nibble * 4)) & 0x0f]);
    }
    const std::wstring neighbor = settingsRoot + L"\\neighbor-owned-by-test-" + suffix;
    ScopeExit removePair([&] { std::error_code ignored; std::filesystem::remove_all(pairDirectory, ignored); });
    ScopeExit removeNeighbor([&] { std::error_code ignored; std::filesystem::remove_all(neighbor, ignored); });
    CHECK(CreateDirectoryW(pairDirectory.c_str(), nullptr));
    const std::wstring cache = pairDirectory + L"\\NVIDIA Corporation";
    CHECK(CreateDirectoryW(cache.c_str(), nullptr));
    const std::wstring cacheFile = cache + L"\\cache.bin";
    HANDLE cached = CreateFileW(cacheFile.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(cached != INVALID_HANDLE_VALUE);
    if (cached != INVALID_HANDLE_VALUE) CloseHandle(cached);
    CHECK(CreateDirectoryW(neighbor.c_str(), nullptr));

    CHECK(retirePairedRuntimeSettings(settingsRoot, pairDirectory, pairId));
    CHECK(GetFileAttributesW(pairDirectory.c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(settingsRoot.c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(neighbor.c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(!retirePairedRuntimeSettings(settingsRoot, neighbor, pairId));
}

MOTCHI_TEST_MAIN();
