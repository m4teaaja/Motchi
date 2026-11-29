// Behaviour adapted from reference A native/src/app/config_store.cpp (SHA-256
// 65e7a29f5f0a625b146e0c1539b9ece844138574dd25deca1151f2879e1a2fe0). See NOTICE-A.md in this library.
// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/config/schema.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "motchi/model/ids.h"

namespace motchi::config {
namespace {

bool isDeviceNameUpper(std::string_view up) {
    if (up == "CON" || up == "PRN" || up == "AUX" || up == "NUL") return true;
    return up.size() == 4 && (up.substr(0, 3) == "COM" || up.substr(0, 3) == "LPT") && up[3] >= '1' && up[3] <= '9';
}

// Members in key order, so equal data always serialises to equal bytes (import de-duplication).
std::vector<const json::Member*> sortedMembers(const json::Value& object) {
    std::vector<const json::Member*> out;
    for (const auto& m : object.members()) out.push_back(&m);
    std::sort(out.begin(), out.end(), [](const json::Member* a, const json::Member* b) { return a->key < b->key; });
    return out;
}

json::Value sanitizeTree(const json::Value& v, int depth) {
    if (depth > 16) return json::Value{};
    if (v.isObject()) {
        json::Value out = json::Value::object();
        for (const json::Member* m : sortedMembers(v)) {
            if (app::isReservedId(m->key)) continue;  // credential-like member names never travel through config
            out.set(m->key, sanitizeTree(m->value, depth + 1));
        }
        return out;
    }
    if (v.isArray()) {
        json::Value out = json::Value::array();
        for (const auto& item : v.items()) out.push(sanitizeTree(item, depth + 1));
        return out;
    }
    return v;
}

}  // namespace

bool isValidPresetName(std::string_view name) noexcept {
    if (name.empty() || name.size() > kMaxPresetNameLength) return false;
    if (name.front() == ' ' || name.back() == ' ') return false;
    std::string up;
    for (const char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' ||
                        c == '_' || c == '-';
        if (!ok) return false;
        up.push_back((c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c);
    }
    return !isDeviceNameUpper(up);
}

ParsedFile parseVersioned(std::string_view text) {
    ParsedFile out;
    out.status = FileStatus::Corrupt;
    auto root = json::parse(text, &out.error);
    if (!root || !root->isObject()) {
        if (out.error.empty()) out.error = "not a JSON object";
        return out;
    }
    const json::Value* version = root->find("version");
    if (!version) {
        out.version = 1;  // files written before the version field existed
    } else {
        const double v = version->asNumber(-1);
        if (!version->isNumber() || v < 1 || v > kMaxSupportedVersionField || std::floor(v) != v) {
            out.error = "invalid schema version";
            return out;
        }
        out.version = static_cast<int>(v);
    }
    const json::Value* modules = root->find("modules");
    const json::Value* gui = root->find("gui");
    if ((modules && !modules->isObject()) || (gui && !gui->isObject())) {
        out.error = "unexpected structure";
        return out;
    }
    out.root = std::move(*root);
    out.status = FileStatus::Ok;
    return out;
}

json::Value sanitizeModules(const json::Value& modules, size_t* dropped) {
    size_t drop = 0;
    json::Value out = json::Value::object();
    size_t kept = 0;
    for (const json::Member* m : sortedMembers(modules)) {
        if (!app::isValidId(m->key) || !m->value.isObject() || kept >= kMaxImportModules) {
            ++drop;
            continue;
        }
        json::Value rec = json::Value::object();
        if (const json::Value* e = m->value.find("enabled"); e && e->isBool()) rec.set("enabled", e->asBool());
        if (const json::Value* s = m->value.find("settings"); s && s->isObject()) {
            json::Value settings = json::Value::object();
            for (const json::Member* sm : sortedMembers(*s)) {
                if (!app::isValidId(sm->key)) {
                    ++drop;
                    continue;
                }
                settings.set(sm->key, sanitizeTree(sm->value, 0));
            }
            rec.set("settings", std::move(settings));
        }
        out.set(m->key, std::move(rec));
        ++kept;
    }
    if (dropped) *dropped = drop;
    return out;
}

}  // namespace motchi::config
