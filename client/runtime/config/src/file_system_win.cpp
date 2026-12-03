// Windows implementation of config::FileSystem. Kernel32 only.
// Behaviour adapted from reference A native/src/app/config_store.cpp (SHA-256
// 65e7a29f5f0a625b146e0c1539b9ece844138574dd25deca1151f2879e1a2fe0): bounded reads, write-through temp file,
// FlushFileBuffers, ReplaceFileW with a backup, MoveFileExW write-through. Exclusive creation, reparse-point
// refusal, the advisory writer lock and the partial-replace status are product additions.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include <algorithm>
#include <atomic>
#include <string>

#include "motchi/config/file_system.h"
#include "motchi/platform/unique_handle.h"
#include "motchi/platform/utf16.h"
#include "motchi/platform/win32.h"

namespace motchi::config {
namespace {

IoStatus fail(DWORD error) {
    IoStatus s;
    s.osError = error;
    switch (error) {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND: s.code = IoCode::NotFound; break;
        case ERROR_ACCESS_DENIED: s.code = IoCode::AccessDenied; break;
        case ERROR_SHARING_VIOLATION:
        case ERROR_LOCK_VIOLATION:
        case ERROR_UNABLE_TO_REMOVE_REPLACED: s.code = IoCode::SharingViolation; break;  // nothing changed yet
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL: s.code = IoCode::DiskFull; break;
        case ERROR_OPERATION_ABORTED: s.code = IoCode::Cancelled; break;
        case ERROR_ALREADY_EXISTS:
        case ERROR_FILE_EXISTS: s.code = IoCode::AlreadyExists; break;
        case ERROR_UNABLE_TO_MOVE_REPLACEMENT:
        case ERROR_UNABLE_TO_MOVE_REPLACEMENT_2: s.code = IoCode::ReplacePartial; break;
        default: s.code = IoCode::Other; break;
    }
    return s;
}

IoStatus failLast() { return fail(GetLastError()); }

IoStatus notRegular() {
    IoStatus s;
    s.code = IoCode::NotRegularFile;
    return s;
}

class WindowsLock final : public FileLock {
public:
    explicit WindowsLock(UniqueHandle h) : handle_(std::move(h)) {}

private:
    UniqueHandle handle_;  // DELETE_ON_CLOSE: closing the handle (or dying) releases and removes the file
};

class WindowsFileSystem final : public FileSystem {
public:
    IoStatus stat(const std::filesystem::path& path, FileStat& out) override {
        out = {};
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
            const DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return IoStatus::success();  // exists=false
            return fail(e);
        }
        out.exists = true;
        out.directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        out.reparsePoint = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        out.size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
        return IoStatus::success();
    }

    IoStatus readFile(const std::filesystem::path& path, size_t maxBytes, std::string& out, bool followLinks) override {
        out.clear();
        UniqueHandle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL | (followLinks ? 0 : FILE_FLAG_OPEN_REPARSE_POINT), nullptr));
        if (!f) return failLast();
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(f.get(), &info)) return failLast();
        if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return notRegular();
        if (!followLinks && (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return notRegular();
        if (GetFileType(f.get()) != FILE_TYPE_DISK) return notRegular();
        const uint64_t size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
        if (size > maxBytes) {
            IoStatus s;
            s.code = IoCode::TooLarge;
            return s;
        }
        out.resize(static_cast<size_t>(size));
        size_t done = 0;
        while (done < out.size()) {
            DWORD got = 0;
            const DWORD want = static_cast<DWORD>(std::min<size_t>(out.size() - done, 1u << 20));
            if (!ReadFile(f.get(), out.data() + done, want, &got, nullptr)) {
                const IoStatus s = failLast();
                out.clear();
                return s;
            }
            if (got == 0) break;  // the file shrank while reading
            done += got;
        }
        if (done != out.size()) {
            out.clear();
            return fail(ERROR_HANDLE_EOF);
        }
        return IoStatus::success();
    }

    IoStatus createDirectory(const std::filesystem::path& path) override {
        FileStat st;
        if (IoStatus s = stat(path, st); !s.ok()) return s;
        if (st.exists) return (st.directory && !st.reparsePoint) ? IoStatus::success() : notRegular();
        if (!CreateDirectoryW(path.c_str(), nullptr)) {
            const DWORD e = GetLastError();
            if (e != ERROR_ALREADY_EXISTS) return fail(e);
            if (IoStatus s = stat(path, st); !s.ok()) return s;
            return (st.exists && st.directory && !st.reparsePoint) ? IoStatus::success() : notRegular();
        }
        return IoStatus::success();
    }

    IoStatus writeNew(const std::filesystem::path& path, std::string_view data) override {
        UniqueHandle f(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr));
        if (!f) return failLast();
        IoStatus result = IoStatus::success();
        size_t done = 0;
        while (done < data.size()) {
            DWORD wrote = 0;
            const DWORD want = static_cast<DWORD>(std::min<size_t>(data.size() - done, 1u << 20));
            if (!WriteFile(f.get(), data.data() + done, want, &wrote, nullptr) || wrote != want) {
                result = failLast();
                if (result.ok()) result = fail(ERROR_WRITE_FAULT);
                break;
            }
            done += wrote;
        }
        if (result.ok() && !FlushFileBuffers(f.get())) result = failLast();
        f.reset();
        if (!result.ok()) DeleteFileW(path.c_str());
        return result;
    }

    IoStatus replace(const std::filesystem::path& target, const std::filesystem::path& tmp,
                     const std::filesystem::path* backup) override {
        FileStat st;
        if (IoStatus s = stat(target, st); !s.ok()) return s;
        if (st.exists && (st.directory || st.reparsePoint)) return notRegular();
        if (st.exists && backup) {
            if (ReplaceFileW(target.c_str(), tmp.c_str(), backup->c_str(), REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr,
                             nullptr))
                return IoStatus::success();
            return failLast();
        }
        if (MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return IoStatus::success();
        return failLast();
    }

    IoStatus rename(const std::filesystem::path& from, const std::filesystem::path& to, bool replaceExisting) override {
        const DWORD flags = (replaceExisting ? MOVEFILE_REPLACE_EXISTING : 0) | MOVEFILE_WRITE_THROUGH;
        if (MoveFileExW(from.c_str(), to.c_str(), flags)) return IoStatus::success();
        return failLast();
    }

    IoStatus remove(const std::filesystem::path& path) override {
        if (DeleteFileW(path.c_str())) return IoStatus::success();
        return failLast();
    }

    IoStatus copyNew(const std::filesystem::path& from, const std::filesystem::path& to) override {
        if (CopyFileW(from.c_str(), to.c_str(), TRUE)) return IoStatus::success();
        return failLast();
    }

    IoStatus listFiles(const std::filesystem::path& dir, size_t maxEntries, std::vector<std::string>& names) override {
        names.clear();
        const std::wstring pattern = (dir / L"*").wstring();
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        if (h == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            return e == ERROR_FILE_NOT_FOUND ? IoStatus::success() : fail(e);  // empty directory
        }
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            if (auto name = utf::fromWideStrict(fd.cFileName, MAX_PATH)) {
                if (names.size() >= maxEntries) break;
                names.push_back(std::move(*name));
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        return IoStatus::success();
    }

    IoStatus lock(const std::filesystem::path& lockFile, std::unique_ptr<FileLock>& out) override {
        out.reset();
        UniqueHandle h(CreateFileW(lockFile.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
        if (!h) return failLast();
        out = std::make_unique<WindowsLock>(std::move(h));
        return IoStatus::success();
    }

    std::string tempSuffix() override {
        return "tmp" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(counter_.fetch_add(1) + 1);
    }

    void sleepMs(uint32_t ms) override { Sleep(ms); }

private:
    std::atomic<uint32_t> counter_{0};
};

}  // namespace

std::shared_ptr<FileSystem> defaultFileSystem() {
    static const std::shared_ptr<FileSystem> instance = std::make_shared<WindowsFileSystem>();
    return instance;
}

}  // namespace motchi::config
