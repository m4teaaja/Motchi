// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/startup/launch/runtime_retirement.h"

#include <array>
#include <cwchar>
#include <string>

#include <shlobj.h>

#include "motchi/startup/launch/image_pin.h"

namespace motchi::startup::launch {
namespace {

bool directoryWithoutReparse(std::wstring_view path, detail::Handle& pin) noexcept {
    std::wstring full;
    try { full.assign(path); }
    catch (...) { return false; }
    std::wstring extended;
    try { extended = L"\\\\?\\" + full; }
    catch (...) { return false; }
    HANDLE raw = CreateFileW(extended.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return false;
    detail::Handle opened(raw);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(raw, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) !=
            FILE_ATTRIBUTE_DIRECTORY) return false;
    std::array<wchar_t, 32768> final{};
    const DWORD length = GetFinalPathNameByHandleW(raw, final.data(), static_cast<DWORD>(final.size()),
                                                    FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (length == 0 || length >= final.size() ||
        CompareStringOrdinal(final.data(), static_cast<int>(length), extended.data(),
                             static_cast<int>(extended.size()), TRUE) != CSTR_EQUAL) return false;
    pin = std::move(opened);
    return true;
}

bool removeTreeContents(const std::wstring& directory, unsigned depth, unsigned& entries) noexcept {
    if (depth > 16 || entries > 1024) return false;
    detail::Handle directoryPin;
    if (!directoryWithoutReparse(directory, directoryPin)) return false;
    std::wstring pattern;
    try { pattern = directory + L"\\*"; }
    catch (...) { return false; }
    WIN32_FIND_DATAW entry{};
    HANDLE raw = FindFirstFileW(pattern.c_str(), &entry);
    if (raw == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    bool ok = true;
    do {
        if (std::wcscmp(entry.cFileName, L".") == 0 || std::wcscmp(entry.cFileName, L"..") == 0) continue;
        if (++entries > 1024) { ok = false; break; }
        std::wstring child;
        try { child = directory + L"\\" + entry.cFileName; }
        catch (...) { ok = false; break; }
        if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if ((entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                ok = RemoveDirectoryW(child.c_str()) != FALSE && ok;
            } else {
                ok = removeTreeContents(child, depth + 1, entries) && ok;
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

}  // namespace

bool retirePairedRuntimeSettings(std::wstring_view settingsRoot, std::wstring_view pairDirectory,
                                 uint64_t pairId) noexcept {
    if (settingsRoot.empty() || pairId == 0 || pairDirectory.size() != settingsRoot.size() + 17 ||
        CompareStringOrdinal(pairDirectory.data(), static_cast<int>(settingsRoot.size()), settingsRoot.data(),
                             static_cast<int>(settingsRoot.size()), TRUE) != CSTR_EQUAL ||
        pairDirectory[settingsRoot.size()] != L'\\') return false;
    constexpr wchar_t hex[] = L"0123456789abcdef";
    for (size_t shift = 0; shift < 16; ++shift) {
        const size_t nibble = 15 - shift;
        if (pairDirectory[settingsRoot.size() + 1 + shift] != hex[(pairId >> (nibble * 4)) & 0x0f]) return false;
    }
    std::wstring root;
    std::wstring path;
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &local))) return false;
    try {
        root.assign(settingsRoot);
        path.assign(pairDirectory);
    }
    catch (...) { CoTaskMemFree(local); return false; }
    std::wstring expectedRoot;
    try { expectedRoot.assign(local).append(L"\\MotchiStandaloneQA\\runtime"); }
    catch (...) { CoTaskMemFree(local); return false; }
    CoTaskMemFree(local);
    if (CompareStringOrdinal(root.data(), static_cast<int>(root.size()), expectedRoot.data(),
                             static_cast<int>(expectedRoot.size()), TRUE) != CSTR_EQUAL) return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
    if ((attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != FILE_ATTRIBUTE_DIRECTORY)
        return false;
    detail::Handle rootPin;
    if (!directoryWithoutReparse(root, rootPin)) return false;
    unsigned entries = 0;
    return removeTreeContents(path, 0, entries) && RemoveDirectoryW(path.c_str());
}

}  // namespace motchi::startup::launch
