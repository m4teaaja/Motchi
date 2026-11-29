// Atomic replace-with-recovery over config::FileSystem. Behaviour adapted from reference A
// native/src/app/config_store.cpp `writeFileAtomic` (SHA-256 65e7a29f5f0a625b146e0c1539b9ece844138574dd25deca1151f2879e1a2fe0);
// exclusive temp names, partial-replace recovery and orphan cleanup are product additions.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <filesystem>
#include <functional>
#include <string_view>

#include "motchi/config/file_system.h"

namespace motchi::config {

struct AtomicWriteOptions {
    int attempts = 5;            // transient failures (sharing violations from scanners) are retried
    uint32_t retryDelayMs = 40;  // multiplied by the attempt number; worker thread only
};

// Writes `data` to a new exclusive temporary file next to `target` (<target>.tmp<pid>-<n>), flushes it to stable
// storage, then atomically replaces `target` with it, keeping the previous target at `backup` when given. The
// target is therefore always either the complete old content or the complete new content; a failed or
// interrupted write leaves the old content and removes its temporary file. If the replace stops half way
// (target gone, previous copy at `backup`) the previous copy is moved back before returning the failure.
IoStatus writeFileAtomic(FileSystem& fs, const std::filesystem::path& target, std::string_view data,
                         const std::filesystem::path* backup, const AtomicWriteOptions& options = {});

// True for "<anything>.tmp<digits>-<digits>".
[[nodiscard]] bool isTempFileName(std::string_view name);

// Removes temporary files left by a crashed writer in `dir`, but only those whose target name satisfies
// `ownsTarget` (e.g. "config.json"). The caller must hold the writer lock: no live writer shares the
// directory. Returns the number removed.
size_t removeOrphanTemps(FileSystem& fs, const std::filesystem::path& dir,
                         const std::function<bool(std::string_view target)>& ownsTarget);

}  // namespace motchi::config
