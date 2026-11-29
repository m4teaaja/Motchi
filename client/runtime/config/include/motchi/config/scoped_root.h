// The trusted, scoped configuration root and every file name the store may touch. Independently authored.
// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace motchi::config {

// Exact on-disk layout under the root the host supplies. These names are the complete list of files the
// store reads or writes; nothing else in the directory is ever opened, listed for deletion or modified, so
// startup/session preferences and trust state in sibling or foreign files stay untouched.
//
//   <root>\config.json                     live settings (schema v1)
//   <root>\config.json.bak                 previous valid config.json (kept by every replace)
//   <root>\config.json.broken              a config.json that failed validation, moved aside by load()
//   <root>\config.json.v<N>[.<k>].bak      untouched copy of a future-schema config.json, made at migration
//   <root>\.motchi-config.lock             single-writer advisory lock (delete-on-close)
//   <root>\presets\<name>.json             one preset (name per isValidPresetName)
//   <root>\presets\<name>.json.bak         previous version of an overwritten or deleted preset
//   <dir>\<file>.tmp<pid>-<n>              temporary file of an in-flight atomic write; always in the SAME
//                                          directory as its target; orphans are removed by the lock holder
inline constexpr const char* kConfigFile = "config.json";
inline constexpr const char* kConfigBackupFile = "config.json.bak";
inline constexpr const char* kConfigBrokenFile = "config.json.broken";
inline constexpr const char* kLockFile = ".motchi-config.lock";
inline constexpr const char* kPresetsDir = "presets";
inline constexpr const char* kPresetExtension = ".json";
inline constexpr const char* kBackupExtension = ".bak";
inline constexpr size_t kMaxRootPathChars = 160;  // leaves room for presets\<32>.json.tmp<pid>-<n> under MAX_PATH

class ScopedRoot {
public:
    // Validates a host-supplied path purely lexically (no disk access). Accepted: an absolute local drive path
    // ("C:\...") with at least one directory component, normalised (no "." or ".." or empty components), no
    // alternate data streams, no reserved device names, no trailing dot or space, at most kMaxRootPathChars,
    // and a final component that does not name another trust domain (trust, tuf, keys, credentials, secrets,
    // tokens, startup, session, provisioning). Rejected: relative paths, UNC and \\?\ or \\.\ forms.
    // On failure returns nullopt and, when `why` is given, a short reason.
    [[nodiscard]] static std::optional<ScopedRoot> make(const std::filesystem::path& root, std::string* why = nullptr);

    [[nodiscard]] const std::filesystem::path& root() const { return root_; }
    [[nodiscard]] std::filesystem::path configFile() const { return root_ / kConfigFile; }
    [[nodiscard]] std::filesystem::path configBackup() const { return root_ / kConfigBackupFile; }
    [[nodiscard]] std::filesystem::path configBroken() const { return root_ / kConfigBrokenFile; }
    [[nodiscard]] std::filesystem::path lockFile() const { return root_ / kLockFile; }
    [[nodiscard]] std::filesystem::path presetsDir() const { return root_ / kPresetsDir; }
    // `name` must satisfy isValidPresetName (checked by the callers; asserted here by returning an empty path).
    [[nodiscard]] std::filesystem::path presetFile(std::string_view name) const;
    [[nodiscard]] std::filesystem::path presetBackup(std::string_view name) const;
    [[nodiscard]] std::filesystem::path futureCopy(int version, int copy) const;

    // True when `p` is the root or lies below it (lexical, case-insensitive like NTFS names).
    [[nodiscard]] bool contains(const std::filesystem::path& p) const;

private:
    explicit ScopedRoot(std::filesystem::path root) : root_(std::move(root)) {}
    std::filesystem::path root_;
};

}  // namespace motchi::config
