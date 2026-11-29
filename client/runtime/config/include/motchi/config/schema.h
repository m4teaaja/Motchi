// Configuration schema: version rules, safe preset names and validated parsing of config/preset files.
// Behaviour adapted from reference A native/src/app/config_store.cpp (SHA-256
// 65e7a29f5f0a625b146e0c1539b9ece844138574dd25deca1151f2879e1a2fe0): `parseVersioned`, `isValidPresetName`.
// Reserved device names, case-insensitive handling and the member sanitiser are product additions.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <cstddef>
#include <string>
#include <string_view>

#include "motchi/core/json.h"

namespace motchi::config {

// Schema v1 (config.json and presets share the envelope):
//   { "version": 1,                                  absent means 1 (files written before the field existed)
//     "gui":     { "columns": { "<category>": { "custom": b, "x": n, "y": n, "collapsed": b } } },   config only
//     "modules": { "<moduleId>": { "enabled": b, "settings": { "<settingId>": <value> } } } }
// Unknown members are ignored on read and are NOT written back (a v1 file never carries foreign data).
// A version above kSchemaVersion is a future schema: it is loaded read-only and never rewritten (ConfigStore).
inline constexpr int kSchemaVersion = 1;
inline constexpr int kMaxSupportedVersionField = 1'000'000;  // larger values are corrupt, not "future"
inline constexpr size_t kMaxConfigBytes = 2u << 20;
inline constexpr size_t kMaxPresets = 128;
inline constexpr size_t kMaxPresetNameLength = 32;
inline constexpr size_t kMaxImportModules = 256;

// 1-32 characters from [A-Za-z0-9 _-], no leading or trailing space, and not a Windows device name (CON,
// PRN, AUX, NUL, COM1-9, LPT1-9, case-insensitive) which would open a device instead of a file.
[[nodiscard]] bool isValidPresetName(std::string_view name) noexcept;

enum class FileStatus { Ok, Missing, Corrupt };

struct ParsedFile {
    FileStatus status = FileStatus::Missing;
    json::Value root;
    int version = 0;
    std::string error;
};

// Parses and validates the envelope of a config or preset file: a JSON object, a positive integral version
// (or none), and object-typed "modules"/"gui" members. Status is Corrupt for anything else.
[[nodiscard]] ParsedFile parseVersioned(std::string_view text);

// Copies only what a v1 module record may contain ("enabled" bool, "settings" object keyed by valid native
// IDs, no reserved IDs). Returns the cleaned `modules` object; `dropped` counts discarded members.
[[nodiscard]] json::Value sanitizeModules(const json::Value& modules, size_t* dropped = nullptr);

}  // namespace motchi::config
