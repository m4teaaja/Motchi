// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/config/scoped_root.h"

#include <array>
#include <cwctype>

#include "motchi/config/schema.h"

namespace motchi::config {
namespace {

namespace fs = std::filesystem;

std::wstring upperAscii(std::wstring_view s) {
    std::wstring out(s);
    for (wchar_t& c : out)
        if (c >= L'a' && c <= L'z') c = static_cast<wchar_t>(c - L'a' + L'A');
    return out;
}

bool isDeviceName(std::wstring_view component) {
    // "CON", "con.txt" and "COM1.json" all open the device on Windows: compare the part before the first dot.
    const std::wstring base = upperAscii(component.substr(0, component.find(L'.')));
    static constexpr std::array<std::wstring_view, 4> kPlain{L"CON", L"PRN", L"AUX", L"NUL"};
    for (const auto n : kPlain)
        if (base == n) return true;
    if (base.size() == 4 && (base.starts_with(L"COM") || base.starts_with(L"LPT")) && base[3] >= L'1' &&
        base[3] <= L'9')
        return true;
    return false;
}

bool isOtherTrustDomain(std::wstring_view component) {
    static constexpr std::array<std::wstring_view, 11> kDenied{
        L"TRUST", L"TRUST-STATE", L"TRUST_STATE", L"TUF",     L"KEYS",         L"CREDENTIALS",
        L"SECRETS", L"TOKENS",    L"STARTUP",     L"SESSION", L"PROVISIONING"};
    const std::wstring up = upperAscii(component);
    for (const auto d : kDenied)
        if (up == d) return true;
    return false;
}

const char* badComponent(std::wstring_view c) {
    if (c.empty()) return "empty path component";
    if (c == L"." || c == L"..") return "relative path component";
    if (c.size() > 100) return "path component too long";
    if (c.back() == L'.' || c.back() == L' ') return "path component ends with a dot or space";
    for (const wchar_t ch : c) {
        if (ch < 0x20 || ch == L'<' || ch == L'>' || ch == L':' || ch == L'"' || ch == L'/' || ch == L'\\' ||
            ch == L'|' || ch == L'?' || ch == L'*')
            return "illegal character in path";
    }
    if (isDeviceName(c)) return "reserved device name";
    return nullptr;
}

}  // namespace

std::optional<ScopedRoot> ScopedRoot::make(const fs::path& in, std::string* why) {
    auto bad = [&](const char* reason) -> std::optional<ScopedRoot> {
        if (why) *why = reason;
        return std::nullopt;
    };
    fs::path preferred = in;
    preferred.make_preferred();
    std::wstring w = preferred.native();
    if (w.size() > 3 && w.back() == L'\\') w.pop_back();  // one trailing separator is harmless
    if (w.empty() || w.size() > kMaxRootPathChars) return bad("empty or too long");
    const bool drive = w.size() >= 4 && ((w[0] >= L'a' && w[0] <= L'z') || (w[0] >= L'A' && w[0] <= L'Z')) &&
                       w[1] == L':' && w[2] == L'\\';
    if (!drive) return bad("an absolute local drive path is required");

    std::wstring last;
    size_t pos = 3;
    while (pos <= w.size()) {
        size_t end = w.find(L'\\', pos);
        if (end == std::wstring::npos) end = w.size();
        const std::wstring_view comp(w.data() + pos, end - pos);
        if (const char* r = badComponent(comp)) return bad(r);
        last.assign(comp);
        if (end == w.size()) break;
        pos = end + 1;
    }
    if (isOtherTrustDomain(last)) return bad("directory belongs to another data domain");
    return ScopedRoot(fs::path(w));
}

fs::path ScopedRoot::presetFile(std::string_view name) const {
    if (!isValidPresetName(name)) return {};
    return presetsDir() / (std::string(name) + kPresetExtension);
}

fs::path ScopedRoot::presetBackup(std::string_view name) const {
    if (!isValidPresetName(name)) return {};
    return presetsDir() / (std::string(name) + kPresetExtension + kBackupExtension);
}

fs::path ScopedRoot::futureCopy(int version, int copy) const {
    std::string n = std::string(kConfigFile) + ".v" + std::to_string(version);
    if (copy > 0) n += "." + std::to_string(copy);
    return root_ / (n + kBackupExtension);
}

bool ScopedRoot::contains(const fs::path& p) const {
    auto fold = [](std::wstring s) {
        for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(c)));
        return s;
    };
    const std::wstring base = fold(root_.lexically_normal().native());
    std::wstring other = fold(p.lexically_normal().native());
    if (other == base) return true;
    return other.size() > base.size() && other.compare(0, base.size(), base) == 0 && other[base.size()] == L'\\';
}

}  // namespace motchi::config
