// Copyright (c) 2026 The Motchi authors. MIT License.
#include <array>
#include <filesystem>
#include <string>
#include <vector>

#include "motchi/startup/launch/image_pin.h"
#include "../model/motchi_test.h"

#include <bcrypt.h>
#include <sddl.h>
#include <shlobj.h>

using namespace motchi::startup;

namespace {

template<class Callback>
struct ScopeExit final {
    explicit ScopeExit(Callback callback) : callback(std::move(callback)) {}
    ~ScopeExit() { callback(); }
    Callback callback;
};

std::wstring currentUserSid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    ScopeExit closeToken([token] { CloseHandle(token); });
    DWORD required = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &required);
    if (required == 0) return {};
    std::vector<uint8_t> buffer(required);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), required, &required)) return {};
    LPWSTR text = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text)) return {};
    ScopeExit freeText([text] { LocalFree(text); });
    return text;
}

bool protectedDirectory(const std::wstring& path) {
    const std::wstring sid = currentUserSid();
    if (sid.empty()) return false;
    const std::wstring sddl = L"O:" + sid + L"D:P(A;OICI;FA;;;" + sid + L")(A;OICI;FA;;;SY)";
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

}  // namespace

TEST_CASE("startup launch: protected image and ancestor handles deny replacement") {
    PWSTR local = nullptr;
    CHECK(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &local)));
    if (!local) return;
    ScopeExit freeLocal([local] { CoTaskMemFree(local); });
    std::filesystem::path base(local);
    base /= L"MotchiStandaloneDev";
    std::error_code ec;
    std::filesystem::create_directories(base, ec);
    CHECK(!ec);
    if (ec) return;
    const std::wstring root = (base / (L"launch-pin-" + std::to_wstring(GetTickCount64()))).native();
    const bool madeRoot = protectedDirectory(root);
    CHECK(madeRoot);
    if (!madeRoot) return;
    ScopeExit removeRoot([&root] { std::error_code ignored; std::filesystem::remove_all(root, ignored); });

    constexpr char payloadText[] = "Motchi owned launch fixture";
    const std::span<const uint8_t> payload(reinterpret_cast<const uint8_t*>(payloadText), sizeof(payloadText) - 1);
    VerifiedHandoff handoff{};
    handoff.profile = MOTCHI_STARTUP_V2_PROFILE_STANDALONE_DEV;
    handoff.channel = MOTCHI_STARTUP_V2_CHANNEL_DEV;
    handoff.size = payload.size();
    handoff.digest = sha256(payload);
    handoff.nonce[0] = 0x7d;

    constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring digestName;
    for (const uint8_t byte : handoff.digest) {
        digestName.push_back(hex[byte >> 4]);
        digestName.push_back(hex[byte & 15]);
    }
    const std::filesystem::path imageDir = std::filesystem::path(root) / digestName;
    CHECK(CreateDirectoryW(imageDir.c_str(), nullptr));
    const std::filesystem::path imagePath = imageDir / L"runtime.part";
    HANDLE file = CreateFileW(imagePath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(file != INVALID_HANDLE_VALUE);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    const bool wrote = WriteFile(file, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) &&
                       written == payload.size();
    CloseHandle(file);
    CHECK(wrote);
    if (!wrote) return;

    launch::VerifiedImagePin helperPin;
    CHECK(launch::VerifiedImagePin::open(root, handoff, helperPin));
    launch::VerifiedImagePin shellPin;
    CHECK(launch::VerifiedImagePin::open(root, handoff, shellPin));
    CHECK(helperPin.imageHandle() != INVALID_HANDLE_VALUE);
    CHECK(shellPin.imagePath() == imagePath.native());

    CHECK(!MoveFileExW(imagePath.c_str(), (imagePath.native() + L".moved").c_str(), MOVEFILE_REPLACE_EXISTING));
    CHECK(!DeleteFileW(imagePath.c_str()));
    HANDLE write = CreateFileW(imagePath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(write == INVALID_HANDLE_VALUE);
    if (write != INVALID_HANDLE_VALUE) CloseHandle(write);
    CHECK(!MoveFileExW(imageDir.c_str(), (imageDir.native() + L".moved").c_str(), MOVEFILE_REPLACE_EXISTING));
}
