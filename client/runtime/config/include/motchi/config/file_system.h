// The configuration store's only route to the disk. Independently authored for the product; the Windows
// implementation follows the behaviour of reference A's file helpers (native/src/app/config_store.cpp,
// SHA-256 65e7a29f5f0a625b146e0c1539b9ece844138574dd25deca1151f2879e1a2fe0; see NOTICE-A.md).
// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace motchi::config {

enum class IoCode : uint8_t {
    Ok,
    NotFound,
    AccessDenied,
    SharingViolation,  // another process holds the file (virus scanner, second instance): transient
    DiskFull,
    TooLarge,          // bounded read exceeded its limit
    AlreadyExists,
    NotRegularFile,    // directory, device or reparse point where a plain file is required
    ReplacePartial,    // replace() stopped half way: the target may be gone, the previous copy sits at the backup
    Injected,          // a fault-injection wrapper failed this operation on purpose
    Cancelled,         // Windows cancelled a pending synchronous read/write request
    Other,
};

struct IoStatus {
    IoCode code = IoCode::Ok;
    uint32_t osError = 0;  // GetLastError() value, for diagnostics only
    [[nodiscard]] bool ok() const { return code == IoCode::Ok; }
    // Worth retrying a few times: the cause is usually another process that lets go quickly.
    [[nodiscard]] bool transient() const {
        return code == IoCode::SharingViolation || code == IoCode::AccessDenied;
    }
    static IoStatus success() { return {}; }
};

struct FileStat {
    bool exists = false;
    bool directory = false;
    bool reparsePoint = false;  // symbolic link, junction or mount point
    uint64_t size = 0;
};

// An exclusive advisory lock that lives as long as the object (released on destruction or process death).
class FileLock {
public:
    virtual ~FileLock() = default;
};

// Every operation is a single synchronous disk action. Callers run them on the persistence worker. Windows
// CancelSynchronousIo requests cancellation of a pending synchronous operation on that worker thread.
// ReadFile/WriteFile can report ERROR_OPERATION_ABORTED, but completion can race and drivers may delay or
// ignore cancellation. Windows documents CopyFile, MoveFileEx and ReplaceFile as non-cancellable; directory
// and metadata calls also have no cancellation callback here. FlushFileBuffers is synchronous, but its
// cancellation latency is not guaranteed. A timed-out worker therefore remains owned and quarantined until
// it exits. Paths are always built by ScopedRoot; the interface itself never resolves relative paths.
class FileSystem {
public:
    virtual ~FileSystem() = default;

    virtual IoStatus stat(const std::filesystem::path& path, FileStat& out) = 0;
    // Reads a regular file of at most `maxBytes`. A reparse point is refused unless `followLinks` (used only
    // for a file the user explicitly chose to import).
    virtual IoStatus readFile(const std::filesystem::path& path, size_t maxBytes, std::string& out,
                              bool followLinks) = 0;
    // Creates the final path component if absent. Ok when it already is a plain directory; a reparse point
    // is NotRegularFile.
    virtual IoStatus createDirectory(const std::filesystem::path& path) = 0;
    // Creates `path` exclusively (fails if it exists), writes all of `data`, flushes it to stable storage and
    // closes it. On failure nothing is left behind.
    virtual IoStatus writeNew(const std::filesystem::path& path, std::string_view data) = 0;
    // Atomically makes `tmp` the content of `target`. If `target` exists and `backup` is non-null the previous
    // `target` is kept as `backup` (replacing an older backup). `tmp` is consumed on success.
    virtual IoStatus replace(const std::filesystem::path& target, const std::filesystem::path& tmp,
                             const std::filesystem::path* backup) = 0;
    virtual IoStatus rename(const std::filesystem::path& from, const std::filesystem::path& to,
                            bool replaceExisting) = 0;
    virtual IoStatus remove(const std::filesystem::path& path) = 0;
    // Copies `from` to a new file `to`; fails with AlreadyExists if `to` exists.
    virtual IoStatus copyNew(const std::filesystem::path& from, const std::filesystem::path& to) = 0;
    // Names (UTF-8, not paths) of the plain files directly inside `dir`, at most `maxEntries`.
    virtual IoStatus listFiles(const std::filesystem::path& dir, size_t maxEntries,
                               std::vector<std::string>& names) = 0;
    virtual IoStatus lock(const std::filesystem::path& lockFile, std::unique_ptr<FileLock>& out) = 0;

    // "tmp<pid>-<n>": unique per process and per call, so two processes never share a temporary name.
    virtual std::string tempSuffix() = 0;
    virtual void sleepMs(uint32_t ms) = 0;
};

// The Windows implementation. Process-wide, stateless apart from the temp counter.
[[nodiscard]] std::shared_ptr<FileSystem> defaultFileSystem();

}  // namespace motchi::config
