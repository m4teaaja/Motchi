// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/startup/launch/image_pin.h"

#include <algorithm>
#include <array>
#include <bcrypt.h>
#include <string_view>

namespace motchi::startup::launch {
namespace {

constexpr uint64_t kMaxRuntimeBytes = 128ull * 1024 * 1024;
constexpr size_t kMaxPathParts = 64;

std::wstring extendedPath(std::wstring_view path) {
    std::wstring result = L"\\\\?\\";
    result.append(path);
    return result;
}

bool finalPathEquals(HANDLE handle, std::wstring_view expected) noexcept {
    std::array<wchar_t, 32768> buffer{};
    const DWORD length = GetFinalPathNameByHandleW(handle, buffer.data(), static_cast<DWORD>(buffer.size()),
                                                    FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    return length != 0 && length < buffer.size() &&
        CompareStringOrdinal(buffer.data(), static_cast<int>(length), expected.data(),
                             static_cast<int>(expected.size()), TRUE) == CSTR_EQUAL;
}

bool pinDirectory(std::wstring_view path, detail::Handle& out) noexcept {
    std::wstring full;
    try { full = extendedPath(path); }
    catch (...) { return false; }
    HANDLE raw = CreateFileW(full.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return false;
    detail::Handle candidate(raw);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(raw, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) !=
            FILE_ATTRIBUTE_DIRECTORY || !finalPathEquals(raw, full)) return false;
    out = std::move(candidate);
    return true;
}

bool validRoot(std::wstring_view root) noexcept {
    if (root.size() < 3 || root.size() >= 32700 || root[1] != L':' || root[2] != L'\\' ||
        root.back() == L'\\' || root.find(L'/') != std::wstring_view::npos ||
        root.find(L':', 2) != std::wstring_view::npos || root.find(L"\\\\") != std::wstring_view::npos ||
        root.starts_with(L"\\\\?\\")) return false;
    size_t start = 3;
    while (start < root.size()) {
        const size_t end = root.find(L'\\', start);
        const auto part = root.substr(start, end == std::wstring_view::npos ? root.size() - start : end - start);
        if (part.empty() || part == L"." || part == L".." || part.back() == L'.' || part.back() == L' ')
            return false;
        if (end == std::wstring_view::npos) break;
        start = end + 1;
    }
    wchar_t drive[4]{root[0], L':', L'\\', L'\0'};
    const UINT type = GetDriveTypeW(drive);
    if (type != DRIVE_FIXED) return false;
    std::array<wchar_t, 32> filesystem{};
    if (!GetVolumeInformationW(drive, nullptr, 0, nullptr, nullptr, nullptr,
                               filesystem.data(), static_cast<DWORD>(filesystem.size()))) return false;
    return CompareStringOrdinal(filesystem.data(), -1, L"NTFS", -1, TRUE) == CSTR_EQUAL;
}

bool pinPathAncestors(std::wstring_view root, std::wstring_view leaf,
                      std::vector<detail::Handle>& pins) noexcept {
    if (!validRoot(root)) return false;
    try {
        std::wstring current(root.substr(0, 3));
        size_t count = 0;
        auto add = [&](std::wstring_view part) -> bool {
            if (++count > kMaxPathParts || part.empty() || part == L"." || part == L".." ||
                part.back() == L'.' || part.back() == L' ') return false;
            current.append(part);
            detail::Handle pin;
            if (!pinDirectory(current, pin)) return false;
            pins.push_back(std::move(pin));
            return true;
        };
        auto addPath = [&](std::wstring_view path) -> bool {
            size_t start = 3;
            while (start < path.size()) {
                const size_t end = path.find(L'\\', start);
                const auto part = path.substr(start, end == std::wstring_view::npos ? path.size() - start : end - start);
                if (!add(part)) return false;
                if (end == std::wstring_view::npos) break;
                current.push_back(L'\\');
                start = end + 1;
            }
            return true;
        };
        if (!addPath(root)) return false;
        if (!leaf.empty()) {
            if (!current.empty() && current.back() != L'\\') current.push_back(L'\\');
            if (!add(leaf)) return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool hashFile(HANDLE file, uint64_t size, std::array<uint8_t, 32>& digest) noexcept {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD objectLength = 0;
    DWORD returned = 0;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return false;
    std::vector<uint8_t> object;
    bool ok = BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objectLength),
                                sizeof(objectLength), &returned, 0) >= 0 && objectLength > 0;
    try { if (ok) object.resize(objectLength); }
    catch (...) { ok = false; }
    if (ok) ok = BCryptCreateHash(algorithm, &hash, object.data(), objectLength, nullptr, 0, 0) >= 0;
    std::array<uint8_t, 64 * 1024> buffer{};
    uint64_t total = 0;
    while (ok && total < size) {
        DWORD read = 0;
        const DWORD wanted = static_cast<DWORD>(std::min<uint64_t>(buffer.size(), size - total));
        if (!ReadFile(file, buffer.data(), wanted, &read, nullptr) || read == 0 || read > wanted ||
            BCryptHashData(hash, buffer.data(), read, 0) < 0) {
            ok = false;
            break;
        }
        total += read;
    }
    if (ok && total == size) {
        uint8_t extra = 0;
        DWORD read = 0;
        ok = ReadFile(file, &extra, 1, &read, nullptr) && read == 0;
    }
    if (ok) ok = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0;
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok;
}

}  // namespace

bool VerifiedImagePin::open(std::wstring_view stagingRoot, const VerifiedHandoff& handoff,
                            VerifiedImagePin& out) noexcept {
    if (handoff.profile != MOTCHI_STARTUP_V2_PROFILE_STANDALONE_DEV || handoff.size == 0 ||
        handoff.size > kMaxRuntimeBytes || handoff.digest == decltype(handoff.digest){} ||
        handoff.channel < MOTCHI_STARTUP_CHANNEL_STABLE || handoff.channel > MOTCHI_STARTUP_CHANNEL_DEV ||
        handoff.nonce == HandoffNonce{}) return false;
    VerifiedImagePin candidate;
    std::array<wchar_t, 65> digestName{};
    constexpr wchar_t hex[] = L"0123456789abcdef";
    for (size_t i = 0; i < handoff.digest.size(); ++i) {
        digestName[i * 2] = hex[handoff.digest[i] >> 4];
        digestName[i * 2 + 1] = hex[handoff.digest[i] & 15];
    }
    std::wstring imagePath;
    try {
        imagePath.assign(stagingRoot);
        if (!imagePath.empty() && imagePath.back() != L'\\') imagePath.push_back(L'\\');
        imagePath.append(digestName.data(), 64);
        imagePath += L"\\runtime.part";
    } catch (...) { return false; }
    if (!pinPathAncestors(stagingRoot, digestName.data(), candidate.ancestors_)) return false;
    std::wstring extended;
    try { extended = extendedPath(imagePath); }
    catch (...) { return false; }
    HANDLE raw = CreateFileW(extended.c_str(), GENERIC_READ | FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return false;
    candidate.image_ = detail::Handle(raw);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(raw, &info)) return false;
    const uint64_t size = static_cast<uint64_t>(info.nFileSizeHigh) << 32 | info.nFileSizeLow;
    if (
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
        info.nNumberOfLinks != 1 || size != handoff.size ||
        !finalPathEquals(raw, extended)) return false;
    LARGE_INTEGER start{};
    if (!SetFilePointerEx(raw, start, nullptr, FILE_BEGIN)) return false;
    std::array<uint8_t, 32> actual{};
    if (!hashFile(raw, handoff.size, actual) || actual != handoff.digest) return false;
    try { candidate.imagePath_ = std::move(imagePath); }
    catch (...) { return false; }
    try { candidate.stagingRoot_.assign(stagingRoot); }
    catch (...) { return false; }
    out = std::move(candidate);
    return true;
}

bool VerifiedImagePin::openFixedImage(std::wstring_view imagePath,
                                      const std::array<uint8_t, 32>& digest,
                                      uint64_t size, VerifiedImagePin& out) noexcept {
    if (size == 0 || size > kMaxRuntimeBytes || digest == std::array<uint8_t, 32>{} ||
        imagePath.empty() || imagePath.starts_with(L"\\\\?\\") || imagePath.find(L'/') != std::wstring_view::npos ||
        imagePath.find(L'"') != std::wstring_view::npos) return false;
    const size_t slash = imagePath.find_last_of(L'\\');
    if (slash == std::wstring_view::npos || slash < 3 || slash + 1 >= imagePath.size()) return false;
    const std::wstring_view directory = imagePath.substr(0, slash);
    const std::wstring_view leaf = imagePath.substr(slash + 1);
    if (leaf == L"." || leaf == L".." || leaf.find(L':') != std::wstring_view::npos ||
        leaf.back() == L'.' || leaf.back() == L' ' || !validRoot(directory)) return false;

    VerifiedImagePin candidate;
    if (!pinPathAncestors(directory, L"", candidate.ancestors_)) return false;
    std::wstring extended;
    try { extended = extendedPath(imagePath); }
    catch (...) { return false; }
    HANDLE raw = CreateFileW(extended.c_str(), GENERIC_READ | FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return false;
    candidate.image_ = detail::Handle(raw);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(raw, &info)) return false;
    const uint64_t actualSize = static_cast<uint64_t>(info.nFileSizeHigh) << 32 | info.nFileSizeLow;
    if ((info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
        info.nNumberOfLinks != 1 || actualSize != size || !finalPathEquals(raw, extended)) return false;
    LARGE_INTEGER start{};
    if (!SetFilePointerEx(raw, start, nullptr, FILE_BEGIN)) return false;
    std::array<uint8_t, 32> actualDigest{};
    if (!hashFile(raw, size, actualDigest) || actualDigest != digest) return false;
    try { candidate.imagePath_.assign(imagePath); }
    catch (...) { return false; }
    out = std::move(candidate);
    return true;
}

bool VerifiedImagePin::retireStagedImage() noexcept {
    if (!image_ || stagingRoot_.empty() || imagePath_.empty() || ancestors_.empty()) return false;
    std::wstring prefix;
    std::wstring digestDirectory;
    std::wstring extendedImage;
    std::wstring extendedDirectory;
    try {
        prefix = stagingRoot_;
        if (prefix.back() != L'\\') prefix.push_back(L'\\');
        if (imagePath_.size() != prefix.size() + 64 + 13 ||
            CompareStringOrdinal(imagePath_.data(), static_cast<int>(prefix.size()), prefix.data(),
                                 static_cast<int>(prefix.size()), TRUE) != CSTR_EQUAL ||
            imagePath_.compare(prefix.size() + 64, 13, L"\\runtime.part") != 0) return false;
        const std::wstring_view digest(imagePath_.data() + prefix.size(), 64);
        for (wchar_t c : digest) {
            if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'))) return false;
        }
        digestDirectory = prefix + std::wstring(digest);
        extendedImage = extendedPath(imagePath_);
        extendedDirectory = extendedPath(digestDirectory);
    } catch (...) { return false; }
    if (!finalPathEquals(image_.get(), extendedImage) || !finalPathEquals(ancestors_.back().get(), extendedDirectory))
        return false;
    BY_HANDLE_FILE_INFORMATION expectedImage{};
    BY_HANDLE_FILE_INFORMATION expectedDirectory{};
    if (!GetFileInformationByHandle(image_.get(), &expectedImage) ||
        !GetFileInformationByHandle(ancestors_.back().get(), &expectedDirectory) ||
        (expectedImage.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
        expectedImage.nNumberOfLinks != 1 ||
        (expectedDirectory.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) !=
            FILE_ATTRIBUTE_DIRECTORY) return false;

    // Reopen each name with DELETE access while its relevant ancestor remains
    // pinned. Compare the file ID and final path before marking that exact
    // handle for deletion; a replacement in the close/reopen gap is refused.
    image_ = detail::Handle{};
    HANDLE rawFile = CreateFileW(extendedImage.c_str(), DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (rawFile == INVALID_HANDLE_VALUE) {
        // Keep this cleanup retryable after a transient DELETE-open failure.
        // Reacquire the read pin only if the name still resolves to the same
        // file identity that was validated above.
        HANDLE rawRestore = CreateFileW(extendedImage.c_str(), GENERIC_READ | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (rawRestore != INVALID_HANDLE_VALUE) {
            BY_HANDLE_FILE_INFORMATION restored{};
            if (GetFileInformationByHandle(rawRestore, &restored) &&
                restored.dwVolumeSerialNumber == expectedImage.dwVolumeSerialNumber &&
                restored.nFileIndexHigh == expectedImage.nFileIndexHigh &&
                restored.nFileIndexLow == expectedImage.nFileIndexLow &&
                restored.nFileSizeHigh == expectedImage.nFileSizeHigh &&
                restored.nFileSizeLow == expectedImage.nFileSizeLow && finalPathEquals(rawRestore, extendedImage))
                image_ = detail::Handle(rawRestore);
            else
                CloseHandle(rawRestore);
        }
        return false;
    }
    detail::Handle deleteFile(rawFile);
    BY_HANDLE_FILE_INFORMATION actualImage{};
    if (!GetFileInformationByHandle(rawFile, &actualImage) ||
        actualImage.dwVolumeSerialNumber != expectedImage.dwVolumeSerialNumber ||
        actualImage.nFileIndexHigh != expectedImage.nFileIndexHigh ||
        actualImage.nFileIndexLow != expectedImage.nFileIndexLow ||
        actualImage.nFileSizeHigh != expectedImage.nFileSizeHigh ||
        actualImage.nFileSizeLow != expectedImage.nFileSizeLow || actualImage.nNumberOfLinks != 1 ||
        (actualImage.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
        !finalPathEquals(rawFile, extendedImage)) return false;
    FILE_DISPOSITION_INFO fileDisposition{TRUE};
    if (!SetFileInformationByHandle(rawFile, FileDispositionInfo, &fileDisposition, sizeof(fileDisposition)))
        return false;
    deleteFile = detail::Handle{};

    ancestors_.pop_back();
    HANDLE rawDirectory = CreateFileW(extendedDirectory.c_str(), DELETE | FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (rawDirectory == INVALID_HANDLE_VALUE) return false;
    detail::Handle deleteDirectory(rawDirectory);
    BY_HANDLE_FILE_INFORMATION actualDirectory{};
    if (!GetFileInformationByHandle(rawDirectory, &actualDirectory) ||
        actualDirectory.dwVolumeSerialNumber != expectedDirectory.dwVolumeSerialNumber ||
        actualDirectory.nFileIndexHigh != expectedDirectory.nFileIndexHigh ||
        actualDirectory.nFileIndexLow != expectedDirectory.nFileIndexLow ||
        (actualDirectory.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) !=
            FILE_ATTRIBUTE_DIRECTORY || !finalPathEquals(rawDirectory, extendedDirectory)) return false;
    FILE_DISPOSITION_INFO directoryDisposition{TRUE};
    if (!SetFileInformationByHandle(rawDirectory, FileDispositionInfo, &directoryDisposition,
                                    sizeof(directoryDisposition))) return false;
    deleteDirectory = detail::Handle{};
    imagePath_.clear();
    stagingRoot_.clear();
    return true;
}

}  // namespace motchi::startup::launch
