#include "metadata.hpp"

#include <sodium.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <map>
#include <ostream>
#include <regex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <unordered_map>
#include <utility>
#include <vector>

namespace motchi::native_tuf {
namespace {

constexpr std::size_t kMaxRootBytes = 512'000U;
constexpr std::size_t kMaxTimestampBytes = 16'384U;
constexpr std::size_t kMaxSnapshotBytes = 2'000'000U;
constexpr std::size_t kMaxTargetsBytes = 5'000'000U;
constexpr std::size_t kMaxAssignmentBytes = 8'192U;
constexpr std::size_t kMaxArtifactBytes = 128U * 1024U * 1024U;
constexpr std::size_t kMaxCustomBytes = 4'096U;
constexpr std::size_t kMaxJsonDepth = 24U;
constexpr std::size_t kMaxJsonEvents = 1'000'000U;
constexpr std::size_t kMaxCanonicalBytes = 32U * 1024U * 1024U;
constexpr std::int64_t kMaxRoleVersion = (std::int64_t{1} << 53) - 1;
constexpr std::int64_t kMaxOrdinal = kMaxRoleVersion;
using Bytes = std::vector<unsigned char>;

struct Budget {
    std::size_t events = 0;
};

class StrictSax final : public nlohmann::json_sax<Json> {
public:
    explicit StrictSax(Budget& budget) : budget_(budget) {}
    bool null() override { return event(); }
    bool boolean(bool) override { return event(); }
    bool number_integer(number_integer_t) override { return event(); }
    bool number_unsigned(number_unsigned_t) override { return event(); }
    bool number_float(number_float_t, const string_t&) override { return event(); }
    bool string(string_t&) override { return event(); }
    bool binary(binary_t&) override { failed_ = true; return false; }
    bool start_object(std::size_t) override { return start(true); }
    bool key(string_t& value) override {
        if (!event() || frames_.empty() || !frames_.back().object) {
            failed_ = true;
            return false;
        }
        if (!frames_.back().keys.insert(value).second) {
            duplicate_ = true;
            failed_ = true;
            return false;
        }
        return true;
    }
    bool end_object() override { return end(true); }
    bool start_array(std::size_t) override { return start(false); }
    bool end_array() override { return end(false); }
    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception&) override {
        failed_ = true;
        return false;
    }
    bool failed() const { return failed_; }
    bool duplicate() const { return duplicate_; }

private:
    struct Frame {
        bool object;
        std::unordered_set<std::string> keys;
    };
    bool event() {
        if (++budget_.events > kMaxJsonEvents) {
            failed_ = true;
            return false;
        }
        return true;
    }
    bool start(bool object) {
        if (!event() || frames_.size() + 1U > kMaxJsonDepth) {
            failed_ = true;
            return false;
        }
        frames_.push_back(Frame{object, {}});
        return true;
    }
    bool end(bool object) {
        if (!event() || frames_.empty() || frames_.back().object != object) {
            failed_ = true;
            return false;
        }
        frames_.pop_back();
        return true;
    }

    Budget& budget_;
    std::vector<Frame> frames_;
    bool duplicate_ = false;
    bool failed_ = false;
};

[[noreturn]] void reject(std::string_view phase, std::string_view category) {
    throw VerificationError(std::string(phase), std::string(category));
}

Json parseStrict(std::string_view raw, std::size_t maximum, std::string_view phase, Budget& budget) {
    if (raw.empty() || raw.size() > maximum || raw.find('\0') != std::string_view::npos) {
        reject(phase, "metadata");
    }
    StrictSax sax(budget);
    if (!Json::sax_parse(raw, &sax, Json::input_format_t::json, true, false)
        || sax.failed() || sax.duplicate()) {
        reject(phase, "metadata");
    }
    try {
        Json parsed = Json::parse(raw);
        if (!parsed.is_object()) reject(phase, "metadata");
        return parsed;
    } catch (const VerificationError&) {
        throw;
    } catch (const std::exception&) {
        reject(phase, "metadata");
    }
}

void appendCanonicalString(std::string_view value, std::string& out) {
    if (out.size() + value.size() + 2U > kMaxCanonicalBytes) reject("metadata", "metadata");
    out.push_back('"');
    for (const unsigned char ch : value) {
        if (ch == '"' || ch == '\\') out.push_back('\\');
        out.push_back(static_cast<char>(ch));
        if (out.size() > kMaxCanonicalBytes) reject("metadata", "metadata");
    }
    out.push_back('"');
}

void appendCanonical(const Json& value, std::string& out) {
    if (out.size() > kMaxCanonicalBytes) reject("metadata", "metadata");
    if (value.is_object()) {
        out.push_back('{');
        bool first = true;
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!first) out.push_back(',');
            first = false;
            appendCanonicalString(it.key(), out);
            out.push_back(':');
            appendCanonical(it.value(), out);
        }
        out.push_back('}');
    } else if (value.is_array()) {
        out.push_back('[');
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (i != 0U) out.push_back(',');
            appendCanonical(value[i], out);
        }
        out.push_back(']');
    } else if (value.is_string()) {
        appendCanonicalString(value.get_ref<const std::string&>(), out);
    } else if (value.is_number_unsigned()) {
        if (value.get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            reject("metadata", "metadata");
        }
        out += value.dump();
    } else if (value.is_number_integer()) {
        out += value.dump();
    } else if (value.is_number_float()) {
        const double number = value.get<double>();
        if (!std::isfinite(number) || std::trunc(number) != number
            || number < -9223372036854775808.0
            || number >= 9223372036854775808.0) {
            reject("metadata", "metadata");
        }
        const auto whole = static_cast<std::int64_t>(number);
        if (number == 0.0 && std::signbit(number)) out += "-0";
        else out += std::to_string(whole);
    } else if (value.is_boolean()) {
        out += value.get<bool>() ? "true" : "false";
    } else if (value.is_null()) {
        out += "null";
    } else {
        reject("metadata", "metadata");
    }
    if (out.size() > kMaxCanonicalBytes) reject("metadata", "metadata");
}

thread_local SignatureWork* activeSignatureWork{};

void recordCanonicalBytes(std::size_t count);

std::string canonical(const Json& value) {
    std::string out;
    appendCanonical(value, out);
    recordCanonicalBytes(out.size());
    return out;
}

std::string sha256(std::span<const unsigned char> bytes) {
    std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
    if (crypto_hash_sha256(digest.data(), bytes.data(), bytes.size()) != 0) {
        throw std::runtime_error("SHA-256 failed");
    }
    std::array<char, crypto_hash_sha256_BYTES * 2U + 1U> encoded{};
    sodium_bin2hex(encoded.data(), encoded.size(), digest.data(), digest.size());
    return std::string(encoded.data(), crypto_hash_sha256_BYTES * 2U);
}

std::string sha512(std::span<const unsigned char> bytes) {
    std::array<unsigned char, crypto_hash_sha512_BYTES> digest{};
    if (crypto_hash_sha512(digest.data(), bytes.data(), bytes.size()) != 0) {
        throw std::runtime_error("SHA-512 failed");
    }
    std::array<char, crypto_hash_sha512_BYTES * 2U + 1U> encoded{};
    sodium_bin2hex(encoded.data(), encoded.size(), digest.data(), digest.size());
    return std::string(encoded.data(), crypto_hash_sha512_BYTES * 2U);
}

Bytes decodeBase64(const Json& value, std::size_t maximum, std::string_view phase) {
    if (!value.is_string()) reject(phase, "metadata");
    const std::string text = value.get<std::string>();
    if (text.empty() || text.size() > ((maximum + 2U) / 3U) * 4U + 4U) reject(phase, "metadata");
    Bytes result((text.size() / 4U + 1U) * 3U);
    std::size_t size = 0;
    if (sodium_base642bin(result.data(), result.size(), text.data(), text.size(),
                          nullptr, &size, nullptr, sodium_base64_VARIANT_ORIGINAL) != 0
        || size == 0U || size > maximum) {
        reject(phase, "metadata");
    }
    result.resize(size);
    std::vector<char> canonicalText(((size + 2U) / 3U) * 4U + 1U);
    sodium_bin2base64(canonicalText.data(), canonicalText.size(), result.data(), result.size(),
                      sodium_base64_VARIANT_ORIGINAL);
    if (text != canonicalText.data()) reject(phase, "metadata");
    return result;
}

int hexDigit(unsigned char ch) {
    if (ch >= '0' && ch <= '9') return static_cast<int>(ch - '0');
    if (ch >= 'a' && ch <= 'f') return static_cast<int>(ch - 'a') + 10;
    if (ch >= 'A' && ch <= 'F') return static_cast<int>(ch - 'A') + 10;
    return -1;
}

Bytes decodeHex(std::string_view value, std::string_view phase) {
    if (value.size() % 2U != 0U) reject(phase, "metadata");
    Bytes result(value.size() / 2U);
    for (std::size_t i = 0; i < result.size(); ++i) {
        const int hi = hexDigit(static_cast<unsigned char>(value[2U * i]));
        const int lo = hexDigit(static_cast<unsigned char>(value[2U * i + 1U]));
        if (hi < 0 || lo < 0) reject(phase, "metadata");
        result[i] = static_cast<unsigned char>((hi << 4) | lo);
    }
    return result;
}

std::string encodeHex(std::span<const unsigned char> bytes) {
    std::vector<char> encoded(bytes.size() * 2U + 1U);
    sodium_bin2hex(encoded.data(), encoded.size(), bytes.data(), bytes.size());
    return std::string(encoded.data(), bytes.size() * 2U);
}

std::int64_t integer(const Json& value, std::string_view phase) {
    if (value.is_number_unsigned()) {
        const auto number = value.get<std::uint64_t>();
        if (number <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return static_cast<std::int64_t>(number);
        }
    }
    if (value.is_number_integer()) return value.get<std::int64_t>();
    reject(phase, "metadata");
}

std::int64_t integerField(const Json& object, std::string_view field, std::string_view phase,
                          std::int64_t fallback = 0) {
    const auto found = object.find(std::string(field));
    return found == object.end() ? fallback : integer(*found, phase);
}

std::string stringField(const Json& object, std::string_view field, std::string_view phase,
                        std::string fallback = {}) {
    const auto found = object.find(std::string(field));
    if (found == object.end()) return fallback;
    if (!found->is_string()) reject(phase, "metadata");
    return found->get<std::string>();
}

bool boolField(const Json& object, std::string_view field, std::string_view phase,
               bool fallback = false) {
    const auto found = object.find(std::string(field));
    if (found == object.end()) return fallback;
    if (!found->is_boolean()) reject(phase, "metadata");
    return found->get<bool>();
}

struct ParsedTime {
    EffectiveTime instant{};
    std::string canonical;
    int year = 1;
    int month = 1;
    int day = 1;
    int hour = 0;
    int minute = 0;
    int second = 0;
    int nanos = 0;
    int offsetMinutes = 0;
};

bool parseTime(std::string_view text, ParsedTime& result) {
    if (text.size() < 20U || text[4] != '-' || text[7] != '-' || text[10] != 'T'
        || text[13] != ':' || text[16] != ':') return false;
    const auto part = [&](std::size_t start, std::size_t length, int& value) {
        const auto parsed = std::from_chars(text.data() + start, text.data() + start + length, value);
        return parsed.ec == std::errc{} && parsed.ptr == text.data() + start + length;
    };
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (!part(0, 4, year) || !part(5, 2, month) || !part(8, 2, day)
        || !part(11, 2, hour) || !part(14, 2, minute) || !part(17, 2, second)
        || year < 0 || year > 9999 || month < 1 || month > 12 || day < 1 ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) return false;
    std::size_t position = 19U;
    int nanos = 0;
    if (position < text.size() && (text[position] == '.' || text[position] == ',')) {
        ++position;
        std::size_t digits = 0;
        while (position < text.size() && text[position] >= '0' && text[position] <= '9') {
            if (digits < 9U) nanos = nanos * 10 + static_cast<int>(text[position] - '0');
            ++digits;
            ++position;
        }
        if (digits == 0U) return false;
        for (std::size_t i = digits; i < 9U; ++i) nanos *= 10;
    }
    int offsetMinutes = 0;
    if (position < text.size() && text[position] == 'Z') {
        if (++position != text.size()) return false;
    } else {
        if (position + 6U != text.size() || (text[position] != '+' && text[position] != '-')
            || text[position + 3U] != ':') return false;
        int offsetHour = 0, offsetMinute = 0;
        if (!part(position + 1U, 2U, offsetHour) || !part(position + 4U, 2U, offsetMinute)
            || offsetHour < 0 || offsetHour > 23 || offsetMinute < 0 || offsetMinute > 59) return false;
        offsetMinutes = offsetHour * 60 + offsetMinute;
        if (text[position] == '-') offsetMinutes = -offsetMinutes;
    }
    const std::chrono::year_month_day calendar{std::chrono::year{year},
        std::chrono::month{static_cast<unsigned>(month)}, std::chrono::day{static_cast<unsigned>(day)}};
    if (!calendar.ok()) return false;
    const std::int64_t days = std::chrono::sys_days{calendar}.time_since_epoch().count();
    const std::int64_t seconds = days * 86'400LL + hour * 3'600LL + minute * 60LL + second
        - static_cast<std::int64_t>(offsetMinutes) * 60LL;
    result.instant = EffectiveTime{seconds, nanos};
    result.year = year;
    result.month = month;
    result.day = day;
    result.hour = hour;
    result.minute = minute;
    result.second = second;
    result.nanos = nanos;
    result.offsetMinutes = offsetMinutes;
    char dateTime[32]{};
    std::snprintf(dateTime, sizeof(dateTime), "%04d-%02d-%02dT%02d:%02d:%02d",
        year, month, day, hour, minute, second);
    result.canonical = dateTime;
    if (nanos != 0) {
        char fraction[10]{};
        std::snprintf(fraction, sizeof(fraction), "%09d", nanos);
        std::string trimmed(fraction);
        while (!trimmed.empty() && trimmed.back() == '0') trimmed.pop_back();
        result.canonical += "." + trimmed;
    }
    if (offsetMinutes == 0) {
        result.canonical += "Z";
    } else {
        const int absoluteOffset = std::abs(offsetMinutes);
        char zone[8]{};
        std::snprintf(zone, sizeof(zone), "%c%02d:%02d", offsetMinutes < 0 ? '-' : '+',
            absoluteOffset / 60, absoluteOffset % 60);
        result.canonical += zone;
    }
    return true;
}

ParsedTime parseTimeValue(const Json& value, std::string_view phase) {
    if (!value.is_string()) reject(phase, "metadata");
    ParsedTime result;
    if (!parseTime(value.get_ref<const std::string&>(), result)) reject(phase, "metadata");
    return result;
}

ParsedTime timeField(const Json& object, std::string_view field, std::string_view phase) {
    const auto found = object.find(std::string(field));
    if (found == object.end()) {
        ParsedTime zero;
        if (!parseTime("0001-01-01T00:00:00Z", zero)) reject(phase, "metadata");
        return zero;
    }
    return parseTimeValue(*found, phase);
}

bool expiredAt(EffectiveTime now, const ParsedTime& expires) {
    return now > expires.instant;
}

Json normalizeGoUnknown(const Json& value, std::string_view phase) {
    if (value.is_number_unsigned()) {
        return static_cast<double>(value.get<std::uint64_t>());
    }
    if (value.is_number_integer()) {
        return static_cast<double>(value.get<std::int64_t>());
    }
    if (value.is_array()) {
        Json result = Json::array();
        for (const Json& item : value) result.push_back(normalizeGoUnknown(item, phase));
        return result;
    }
    if (value.is_object()) {
        Json result = Json::object();
        for (auto it = value.begin(); it != value.end(); ++it) {
            result[it.key()] = normalizeGoUnknown(it.value(), phase);
        }
        return result;
    }
    return value;
}

Json unknownFields(const Json& source, const std::set<std::string>& known,
                   std::string_view phase) {
    if (!source.is_object()) reject(phase, "metadata");
    Json result = Json::object();
    for (auto it = source.begin(); it != source.end(); ++it) {
        if (!known.contains(it.key())) result[it.key()] = normalizeGoUnknown(it.value(), phase);
    }
    return result;
}

void validateRawCanonicalNumbers(const Json& value, std::string_view phase) {
    if (value.is_number_float()
        || (value.is_number_unsigned()
            && value.get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))) {
        reject(phase, "metadata");
    }
    if (value.is_array()) {
        for (const Json& item : value) validateRawCanonicalNumbers(item, phase);
    } else if (value.is_object()) {
        for (auto it = value.begin(); it != value.end(); ++it) {
            validateRawCanonicalNumbers(it.value(), phase);
        }
    }
}

std::string asciiLowerHex(std::string_view value) {
    if (value.size() % 2U != 0U) return {};
    for (unsigned char ch : value) {
        if (hexDigit(ch) < 0) return {};
    }
    std::string out(value);
    std::transform(out.begin(), out.end(), out.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return out;
}

Json typedKey(const Json& source, std::string_view phase);
Json typedRole(const Json& source, std::string_view phase);
Json typedMetaFiles(const Json& source, std::string_view phase);
Json typedTargetFiles(const Json& source, std::string_view phase);

Json typedMap(const Json& source, std::string_view phase,
              Json (*mapper)(const Json&, std::string_view)) {
    if (source.is_null()) return nullptr;
    if (!source.is_object()) reject(phase, "metadata");
    Json result = source;
    for (auto it = source.begin(); it != source.end(); ++it) {
        if (it.value().is_null()) reject(phase, "metadata");
        result[it.key()] = mapper(it.value(), phase);
    }
    return result;
}

Json typedKey(const Json& source, std::string_view phase) {
    if (source.is_null()) reject(phase, "metadata");
    Json result = unknownFields(source, {"keytype", "scheme", "keyval"}, phase);
    result["keytype"] = stringField(source, "keytype", phase);
    result["scheme"] = stringField(source, "scheme", phase);
    const Json& keyValue = source.at("keyval");
    Json value = unknownFields(keyValue, {"public"}, phase);
    value["public"] = stringField(keyValue, "public", phase);
    result["keyval"] = std::move(value);
    return result;
}

Json typedRole(const Json& source, std::string_view phase) {
    Json result = unknownFields(source, {"keyids", "threshold"}, phase);
    const auto ids = source.find("keyids");
    if (ids == source.end() || ids->is_null()) {
        result["keyids"] = nullptr;
    } else {
        if (!ids->is_array()) reject(phase, "metadata");
        for (const Json& id : *ids) if (!id.is_string()) reject(phase, "metadata");
        result["keyids"] = *ids;
    }
    result["threshold"] = integerField(source, "threshold", phase);
    return result;
}

Json typedHashMap(const Json& source, std::string_view phase) {
    if (source.is_null()) return nullptr;
    if (!source.is_object()) reject(phase, "metadata");
    Json result = Json::object();
    for (auto it = source.begin(); it != source.end(); ++it) {
        if (!it.value().is_string()) reject(phase, "metadata");
        const std::string normalized = asciiLowerHex(it.value().get_ref<const std::string&>());
        if (normalized.empty() && !it.value().get_ref<const std::string&>().empty()) reject(phase, "metadata");
        result[it.key()] = normalized;
    }
    return result;
}

Json typedMetaFiles(const Json& source, std::string_view phase) {
    if (source.is_null()) reject(phase, "metadata");
    Json result = unknownFields(source, {"length", "hashes", "version"}, phase);
    const auto length = integerField(source, "length", phase);
    const auto version = integerField(source, "version", phase);
    const auto hashes = source.find("hashes");
    if (length != 0) result["length"] = length;
    else result.erase("length");
    if (hashes != source.end() && hashes->is_object() && !hashes->empty()) {
        result["hashes"] = typedHashMap(*hashes, phase);
    } else {
        if (hashes != source.end() && !hashes->is_null() && !hashes->is_object()) reject(phase, "metadata");
        result.erase("hashes");
    }
    result["version"] = version;
    return result;
}

Json typedTargetFiles(const Json& source, std::string_view phase) {
    if (source.is_null()) reject(phase, "metadata");
    Json result = unknownFields(source, {"length", "hashes", "custom"}, phase);
    result["length"] = integerField(source, "length", phase);
    const auto hashes = source.find("hashes");
    if (hashes == source.end() || !hashes->is_object() || hashes->empty()) reject(phase, "metadata");
    result["hashes"] = typedHashMap(*hashes, phase);
    const auto custom = source.find("custom");
    if (custom != source.end() && !custom->is_null()) {
        validateRawCanonicalNumbers(*custom, phase);
        result["custom"] = *custom;
    } else {
        result.erase("custom");
    }
    return result;
}

Json typedDelegatedRole(const Json& source, std::string_view phase) {
    Json result = unknownFields(source, {"name", "keyids", "threshold", "terminating",
        "path_hash_prefixes", "paths"}, phase);
    result["name"] = stringField(source, "name", phase);
    const auto ids = source.find("keyids");
    if (ids == source.end() || ids->is_null()) {
        result["keyids"] = nullptr;
    } else {
        if (!ids->is_array()) reject(phase, "metadata");
        for (const Json& id : *ids) if (!id.is_string()) reject(phase, "metadata");
        result["keyids"] = *ids;
    }
    result["threshold"] = integerField(source, "threshold", phase);
    result["terminating"] = boolField(source, "terminating", phase);
    for (const std::string_view field : {"path_hash_prefixes", "paths"}) {
        const auto found = source.find(std::string(field));
        if (found == source.end() || (found->is_array() && found->empty())) {
            result.erase(std::string(field));
        } else {
            if (!found->is_array()) reject(phase, "metadata");
            for (const Json& item : *found) if (!item.is_string()) reject(phase, "metadata");
            result[std::string(field)] = *found;
        }
    }
    return result;
}

Json typedDelegations(const Json& source, std::string_view phase) {
    if (source.is_null()) reject(phase, "metadata");
    Json result = unknownFields(source, {"keys", "roles", "succinct_roles"}, phase);
    const auto keys = source.find("keys");
    result["keys"] = keys == source.end() ? Json(nullptr) : typedMap(*keys, phase, typedKey);
    const auto roles = source.find("roles");
    if (roles != source.end() && !roles->is_null()) {
        if (!roles->is_array()) reject(phase, "metadata");
        Json mapped = Json::array();
        for (const Json& role : *roles) mapped.push_back(typedDelegatedRole(role, phase));
        if (!mapped.empty()) result["roles"] = std::move(mapped);
        else result.erase("roles");
    } else {
        result.erase("roles");
    }
    const auto succinct = source.find("succinct_roles");
    if (succinct != source.end() && !succinct->is_null()) {
        Json value = unknownFields(*succinct,
            {"keyids", "threshold", "bit_length", "name_prefix"}, phase);
        const auto ids = value.find("keyids");
        if (ids == value.end() || ids->is_null()) {
            value["keyids"] = nullptr;
        } else {
            if (!ids->is_array()) reject(phase, "metadata");
            for (const Json& id : *ids) if (!id.is_string()) reject(phase, "metadata");
            value["keyids"] = *ids;
        }
        value["threshold"] = integerField(value, "threshold", phase);
        value["bit_length"] = integerField(value, "bit_length", phase);
        value["name_prefix"] = stringField(value, "name_prefix", phase);
        result["succinct_roles"] = std::move(value);
    } else {
        result.erase("succinct_roles");
    }
    return result;
}

Json typedSigned(const Json& envelope, std::string_view type, std::string_view phase) {
    const Json& signedPart = envelope.at("signed");
    if (!signedPart.is_object()) reject(phase, "metadata");
    std::set<std::string> known{"_type", "spec_version", "version", "expires"};
    if (type == "root") {
        known.insert("consistent_snapshot");
        known.insert("keys");
        known.insert("roles");
    } else if (type == "timestamp" || type == "snapshot") {
        known.insert("meta");
    } else if (type == "targets") {
        known.insert("targets");
        known.insert("delegations");
    }
    Json result = unknownFields(signedPart, known, phase);
    result["_type"] = stringField(signedPart, "_type", phase);
    result["spec_version"] = stringField(signedPart, "spec_version", phase);
    result["version"] = integerField(signedPart, "version", phase);
    const ParsedTime expires = timeField(signedPart, "expires", phase);
    result["expires"] = expires.canonical;

    if (type == "root") {
        result["consistent_snapshot"] = boolField(signedPart, "consistent_snapshot", phase);
        const Json& keys = signedPart.at("keys");
        result["keys"] = typedMap(keys, phase, typedKey);
        const Json& roles = signedPart.at("roles");
        result["roles"] = typedMap(roles, phase, typedRole);
    } else if (type == "timestamp" || type == "snapshot") {
        const auto meta = signedPart.find("meta");
        if (type == "timestamp") {
            if (meta == signedPart.end() || !meta->is_object()
                || !meta->contains("snapshot.json") || meta->at("snapshot.json").is_null()) {
                reject(phase, "metadata");
            }
        }
        result["meta"] = meta == signedPart.end() ? Json(nullptr)
            : typedMap(*meta, phase, typedMetaFiles);
    } else if (type == "targets") {
        const auto targets = signedPart.find("targets");
        result["targets"] = targets == signedPart.end() ? Json(nullptr)
            : typedMap(*targets, phase, typedTargetFiles);
        const auto delegations = signedPart.find("delegations");
        if (delegations != signedPart.end() && !delegations->is_null()) {
            result["delegations"] = typedDelegations(*delegations, phase);
        } else {
            result.erase("delegations");
        }
    } else {
        reject(phase, "metadata");
    }
    return result;
}

struct SignatureEntry {
    std::string keyId;
    Bytes signature;
};

struct Document {
    Bytes bytes;
    Json envelope;
    Json signedPart;
    std::vector<SignatureEntry> signatures;
    std::unordered_map<std::string, std::size_t> signatureByKeyId;
    ParsedTime expires;
    std::int64_t version{};
};

bool validLowerSha256(std::string_view value) {
    return value.size() == 64U
        && value.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

bool validIdentity(const MetadataIdentity& value, std::size_t maximum) {
    return value.version >= 1 && value.version <= kMaxRoleVersion
        && value.length >= 1 && static_cast<std::uint64_t>(value.length) <= maximum
        && validLowerSha256(value.sha256);
}

MetadataIdentity identity(std::span<const unsigned char> bytes, std::int64_t version) {
    return MetadataIdentity{version, sha256(bytes), static_cast<std::int64_t>(bytes.size())};
}

std::vector<SignatureEntry> validateSignatureEnvelope(const Json& envelope,
                                                       std::string_view phase) {
    const auto found = envelope.find("signatures");
    if (found == envelope.end() || found->is_null()) return {};
    if (!found->is_array()) reject(phase, "metadata");
    std::set<std::string> seen;
    std::vector<SignatureEntry> result;
    result.reserve(found->size());
    for (const Json& signature : *found) {
        std::string id;
        Bytes decoded;
        if (!signature.is_null()) {
            if (!signature.is_object()) reject(phase, "metadata");
            id = stringField(signature, "keyid", phase);
            const auto signatureValue = signature.find("sig");
            if (signatureValue != signature.end() && !signatureValue->is_null()) {
                if (!signatureValue->is_string()) reject(phase, "metadata");
                decoded = decodeHex(signatureValue->get_ref<const std::string&>(), phase);
            }
        }
        if (!seen.insert(id).second) reject(phase, "metadata");
        result.push_back(SignatureEntry{std::move(id), std::move(decoded)});
    }
    return result;
}

void validateSpecVersion(const Json& signedPart, std::string_view phase) {
    const std::string value = stringField(signedPart, "spec_version", phase);
    std::array<std::string_view, 3> parts{};
    std::size_t count = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= value.size(); ++i) {
        if (i == value.size() || value[i] == '.') {
            if (count == parts.size()) reject(phase, "metadata");
            parts[count++] = std::string_view(value).substr(start, i - start);
            start = i + 1U;
        }
    }
    if ((count != 2U && count != 3U) || parts[0] != "1") reject(phase, "metadata");
    for (std::size_t i = 0; i < count; ++i) {
        if (parts[i].empty()) reject(phase, "metadata");
        for (const unsigned char ch : parts[i]) {
            if (ch < '0' || ch > '9') reject(phase, "metadata");
        }
    }
}

Document parseDocument(Bytes bytes, std::size_t maximum, std::string_view expectedType,
                       std::string_view phase, Budget& budget) {
    if (activeSignatureWork != nullptr) activeSignatureWork->metadataBytesParsed += bytes.size();
    const std::string_view raw(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    Json envelope = parseStrict(raw, maximum, phase, budget);
    const Json& signedPart = envelope.at("signed");
    if (!signedPart.is_object()) reject(phase, "metadata");
    if (stringField(signedPart, "_type", phase) != expectedType) reject(phase, "metadata");
    validateSpecVersion(signedPart, phase);
    const std::int64_t version = integerField(signedPart, "version", phase);
    if (version < 1) reject(phase, "metadata");
    const ParsedTime expires = timeField(signedPart, "expires", phase);
    std::vector<SignatureEntry> signatures = validateSignatureEnvelope(envelope, phase);
    Json typed = typedSigned(envelope, expectedType, phase);
    std::unordered_map<std::string, std::size_t> signatureByKeyId;
    signatureByKeyId.reserve(signatures.size());
    for (std::size_t index = 0; index < signatures.size(); ++index) {
        signatureByKeyId.emplace(signatures[index].keyId, index);
    }
    return Document{std::move(bytes), std::move(envelope), std::move(typed),
        std::move(signatures), std::move(signatureByKeyId), expires, version};
}

struct KeyMaterial {
    std::string type;
    std::string scheme;
    std::string encodedPublic;
    Bytes publicKey;
    Json typed;
};

KeyMaterial keyMaterial(const Json& keys, std::string_view id, std::string_view phase) {
    if (!keys.is_object()) reject(phase, "metadata");
    const auto found = keys.find(std::string(id));
    if (found == keys.end() || found->is_null()) reject(phase, "metadata");
    const Json typed = typedKey(*found, phase);
    const std::string type = stringField(*found, "keytype", phase);
    const std::string scheme = stringField(*found, "scheme", phase);
    const std::string encoded = stringField(found->at("keyval"), "public", phase);
    Bytes publicKey = decodeHex(encoded, phase);
    if (publicKey.size() != crypto_sign_ed25519_PUBLICKEYBYTES) reject(phase, "metadata");
    return KeyMaterial{type, scheme, encoded, std::move(publicKey), typed};
}

bool admitsPoint(std::span<const unsigned char> point) {
    return point.size() == crypto_core_ed25519_BYTES
        && crypto_core_ed25519_is_valid_point(point.data()) == 1;
}

bool admitsSignature(std::span<const unsigned char> signature) {
    if (signature.size() != crypto_sign_ed25519_BYTES || !admitsPoint(signature.first<32>())) {
        return false;
    }
    const auto scalar = signature.last<crypto_core_ed25519_SCALARBYTES>();
    std::array<unsigned char, crypto_core_ed25519_NONREDUCEDSCALARBYTES> wide{};
    std::array<unsigned char, crypto_core_ed25519_SCALARBYTES> reduced{};
    std::copy(scalar.begin(), scalar.end(), wide.begin());
    crypto_core_ed25519_scalar_reduce(reduced.data(), wide.data());
    return std::equal(scalar.begin(), scalar.end(), reduced.begin());
}

const Json& roleFor(const Json& signedPart, std::string_view name, std::string_view phase) {
    const auto roles = signedPart.find("roles");
    if (roles == signedPart.end() || !roles->is_object()) reject(phase, "metadata");
    const auto role = roles->find(std::string(name));
    if (role == roles->end() || role->is_null()) reject(phase, "metadata");
    return *role;
}

struct RoleWork {
    std::size_t signatureChecks{};
    std::size_t signedBytesChecked{};
};

void recordCanonicalBytes(std::size_t count) {
    if (activeSignatureWork != nullptr) activeSignatureWork->canonicalBytesProduced += count;
}

class ScopedSignatureWork final {
public:
    explicit ScopedSignatureWork(SignatureWork* work) : previous_(activeSignatureWork) {
        activeSignatureWork = work;
    }
    ~ScopedSignatureWork() { activeSignatureWork = previous_; }
    ScopedSignatureWork(const ScopedSignatureWork&) = delete;
    ScopedSignatureWork& operator=(const ScopedSignatureWork&) = delete;

private:
    SignatureWork* previous_;
};

RoleWork verifyRole(const Document& document, const Json& role, const Json& keys,
                    std::string_view phase) {
    const auto ids = role.find("keyids");
    if (ids == role.end() || !ids->is_array()) reject(phase, "metadata");
    const std::int64_t threshold = integerField(role, "threshold", phase);
    if (threshold < 1 || static_cast<std::uint64_t>(threshold) > ids->size()) reject(phase, "metadata");
    const auto required = static_cast<std::size_t>(threshold);
    const std::string message = canonical(document.signedPart);
    std::set<std::string> allowed;
    std::size_t verified = 0;
    RoleWork work;
    for (const Json& idValue : *ids) {
        if (!idValue.is_string()) reject(phase, "metadata");
        const std::string id = idValue.get<std::string>();
        if (!allowed.insert(id).second) reject(phase, "metadata");
        const KeyMaterial key = keyMaterial(keys, id, phase);
        if (key.type != "ed25519" || key.scheme != "ed25519") reject(phase, "metadata");
        const std::string keyBytes = canonical(key.typed);
        if (sha256(std::span<const unsigned char>(
                reinterpret_cast<const unsigned char*>(keyBytes.data()), keyBytes.size())) != id) {
            reject(phase, "metadata");
        }
        // Keep validating authorization layout after reaching the threshold.
        // Additional signatures cannot change the threshold decision.
        if (verified == required) continue;
        const auto signatureIndex = document.signatureByKeyId.find(id);
        if (signatureIndex == document.signatureByKeyId.end() || !admitsPoint(key.publicKey)) continue;
        const SignatureEntry& signature = document.signatures[signatureIndex->second];
        if (!admitsSignature(signature.signature)) continue;
        ++work.signatureChecks;
        work.signedBytesChecked += message.size();
        if (activeSignatureWork != nullptr) {
            ++activeSignatureWork->signatureChecks;
            activeSignatureWork->signedBytesChecked += message.size();
            ++activeSignatureWork->checksByPhase[std::string(phase)];
        }
        if (crypto_sign_ed25519_verify_detached(signature.signature.data(),
                reinterpret_cast<const unsigned char*>(message.data()),
                static_cast<unsigned long long>(message.size()), key.publicKey.data()) == 0) {
            ++verified;
        }
    }
    if (verified < required) reject(phase, "signature");
    return work;
}

bool validKeys(const Json& keys, const Json& role, std::set<std::string>& used,
               std::string_view phase) {
    const auto ids = role.find("keyids");
    if (ids == role.end() || !ids->is_array()) return false;
    const std::int64_t threshold = integerField(role, "threshold", phase);
    if (threshold < 1 || static_cast<std::uint64_t>(threshold) > ids->size()) return false;
    std::set<std::string> seenIds;
    for (const Json& idValue : *ids) {
        if (!idValue.is_string()) return false;
        const std::string id = idValue.get<std::string>();
        if (!seenIds.insert(id).second) return false;
        const KeyMaterial key = keyMaterial(keys, id, phase);
        if (key.type != "ed25519" || key.scheme != "ed25519") return false;
        const std::string keyBytes = canonical(key.typed);
        if (sha256(std::span<const unsigned char>(
                reinterpret_cast<const unsigned char*>(keyBytes.data()), keyBytes.size())) != id
            || !admitsPoint(key.publicKey)) return false;
        if (!used.insert(encodeHex(key.publicKey)).second) return false;
    }
    return true;
}

bool validRootLayout(const Document& root, std::string_view phase) {
    const Json& signedPart = root.envelope.at("signed");
    if (!boolField(signedPart, "consistent_snapshot", phase)) return false;
    const Json& roles = signedPart.at("roles");
    const Json& keys = signedPart.at("keys");
    if (!roles.is_object() || roles.size() != 4U || !keys.is_object()) return false;
    std::set<std::string> used;
    const std::array<std::string_view, 4> names{"root", "timestamp", "snapshot", "targets"};
    for (const std::string_view name : names) {
        const auto role = roles.find(std::string(name));
        if (role == roles.end() || role->is_null() || !validKeys(keys, *role, used, phase)) return false;
    }
    return true;
}

bool validChannelLayout(const Document& root, const Document& targets,
                        std::string_view phase) {
    const Json& signedRoot = root.envelope.at("signed");
    const Json& signedTargets = targets.envelope.at("signed");
    const auto delegationsFound = signedTargets.find("delegations");
    if (delegationsFound == signedTargets.end() || delegationsFound->is_null()
        || !delegationsFound->is_object()) return false;
    const Json& delegations = *delegationsFound;
    const auto succinct = delegations.find("succinct_roles");
    if (succinct != delegations.end() && !succinct->is_null()) return false;
    const auto roleValues = delegations.find("roles");
    const auto keys = delegations.find("keys");
    if (roleValues == delegations.end() || !roleValues->is_array() || roleValues->size() != 3U
        || keys == delegations.end() || !keys->is_object()) return false;
    std::set<std::string> used;
    const Json& rootRoles = signedRoot.at("roles");
    const Json& rootKeys = signedRoot.at("keys");
    for (auto it = rootRoles.begin(); it != rootRoles.end(); ++it) {
        const auto ids = it.value().find("keyids");
        if (ids == it.value().end() || !ids->is_array()) return false;
        for (const Json& id : *ids) {
            if (!id.is_string()) return false;
            const KeyMaterial key = keyMaterial(rootKeys, id.get_ref<const std::string&>(), phase);
            used.insert(encodeHex(key.publicKey));
        }
    }
    std::set<std::string> names{"stable", "beta", "dev"};
    for (const Json& role : *roleValues) {
        if (!role.is_object()) return false;
        const std::string name = stringField(role, "name", phase);
        if (!names.contains(name) || !boolField(role, "terminating", phase)) return false;
        names.erase(name);
        const auto hashPrefixes = role.find("path_hash_prefixes");
        if (hashPrefixes != role.end() && !hashPrefixes->is_null()
            && (!hashPrefixes->is_array() || !hashPrefixes->empty())) return false;
        const auto paths = role.find("paths");
        if (paths == role.end() || !paths->is_array() || paths->size() != 1U
            || !paths->front().is_string() || paths->front().get<std::string>() != name + "/*") return false;
        Json typed = typedDelegatedRole(role, phase);
        const auto ids = typed.find("keyids");
        if (ids == typed.end() || !ids->is_array()) return false;
        const std::int64_t threshold = integerField(typed, "threshold", phase);
        if (threshold < 1 || static_cast<std::uint64_t>(threshold) > ids->size()) return false;
        std::set<std::string> roleIds;
        for (const Json& idValue : *ids) {
            if (!idValue.is_string()) return false;
            const std::string id = idValue.get<std::string>();
            if (!roleIds.insert(id).second) return false;
            const KeyMaterial key = keyMaterial(*keys, id, phase);
            if (key.type != "ed25519" || key.scheme != "ed25519") return false;
            const std::string keyBytes = canonical(key.typed);
            if (sha256(std::span<const unsigned char>(
                    reinterpret_cast<const unsigned char*>(keyBytes.data()), keyBytes.size())) != id
                || !admitsPoint(key.publicKey)
                || !used.insert(encodeHex(key.publicKey)).second) return false;
        }
    }
    return names.empty();
}

void validateMetaBound(const Json& refs, std::string_view name,
                       std::string_view phase) {
    if (!refs.is_object()) reject(phase, "binding");
    const auto found = refs.find(std::string(name));
    if (found == refs.end() || found->is_null() || !found->is_object()) reject(phase, "binding");
    const std::int64_t length = integerField(*found, "length", phase);
    const auto hashes = found->find("hashes");
    if (length <= 0 || hashes == found->end() || !hashes->is_object()) reject(phase, "binding");
    const auto hash = hashes->find("sha256");
    if (hash == hashes->end() || !hash->is_string()
        || decodeHex(hash->get_ref<const std::string&>(), phase).size() != 32U) {
        reject(phase, "binding");
    }
}

void verifyMetaBytes(const Json& refs, std::string_view name,
                     std::span<const unsigned char> bytes, std::string_view phase) {
    const auto found = refs.find(std::string(name));
    if (found == refs.end() || found->is_null() || !found->is_object()) reject(phase, "binding");
    const std::int64_t expectedLength = integerField(*found, "length", phase);
    const auto hashes = found->find("hashes");
    if (hashes == found->end() || !hashes->is_object()) reject(phase, "binding");
    for (auto it = hashes->begin(); it != hashes->end(); ++it) {
        if (!it.value().is_string()) reject(phase, "binding");
        const std::string expected = asciiLowerHex(it.value().get_ref<const std::string&>());
        if (expected.empty() && !it.value().get_ref<const std::string&>().empty()) reject(phase, "binding");
        std::string actual;
        if (it.key() == "sha256") actual = sha256(bytes);
        else if (it.key() == "sha512") actual = sha512(bytes);
        else reject(phase, "binding");
        if (actual != expected) reject(phase, "binding");
    }
    if (expectedLength != static_cast<std::int64_t>(bytes.size())) reject(phase, "binding");
}

void verifyMetaVersion(const Json& refs, std::string_view name, const Document& target,
                       std::string_view phase) {
    const auto found = refs.find(std::string(name));
    if (found == refs.end() || found->is_null() || !found->is_object()) reject(phase, "binding");
    const std::int64_t referenceVersion = integerField(*found, "version", phase);
    if (referenceVersion != target.version) reject(phase, "rollback");
}

std::string requiredDigest(const Json& file, std::string_view phase) {
    const auto hashes = file.find("hashes");
    if (hashes == file.end() || !hashes->is_object()) reject(phase, "target");
    const auto hash = hashes->find("sha256");
    if (hash == hashes->end() || !hash->is_string()) reject(phase, "target");
    const Bytes bytes = decodeHex(hash->get_ref<const std::string&>(), phase);
    if (bytes.size() != 32U) reject(phase, "target");
    return encodeHex(bytes);
}

std::map<std::string, std::string> requiredTargetHashes(const Json& file,
                                                        std::string_view phase) {
    const auto hashes = file.find("hashes");
    if (hashes == file.end() || !hashes->is_object()) reject(phase, "target");
    std::map<std::string, std::string> result;
    for (auto it = hashes->begin(); it != hashes->end(); ++it) {
        if (!it.value().is_string()) reject(phase, "target");
        const std::string& raw = it.value().get_ref<const std::string&>();
        const std::string normalized = asciiLowerHex(raw);
        if (normalized.empty() && !raw.empty()) reject(phase, "target");
        result.emplace(it.key(), normalized);
    }
    const auto sha256Hash = result.find("sha256");
    if (sha256Hash == result.end() || sha256Hash->second.size() != crypto_hash_sha256_BYTES * 2U) {
        reject(phase, "target");
    }
    return result;
}

bool validEnvironment(std::string_view value) {
    return value == "local" || value == "test" || value == "staging" || value == "production";
}

bool validChannel(std::string_view value) {
    return value == "stable" || value == "beta" || value == "dev";
}

bool validDigest(std::string_view value) { return validLowerSha256(value); }

bool validTargetIdentity(const MetadataIdentity& id, const Json& target, std::string_view phase,
                         Json& output) {
    const std::string name = stringField(target, "name", phase);
    const std::string digest = stringField(target, "sha256", phase);
    const std::int64_t length = integerField(target, "length", phase);
    static const std::regex suffixPattern(R"(^[a-z0-9][a-z0-9.-]{0,95}$)", std::regex::ECMAScript);
    const std::string prefix = digest + ".";
    const std::string suffix = name.starts_with(prefix) ? name.substr(prefix.size()) : std::string{};
    if (!validDigest(digest) || !name.starts_with(prefix)
        || !std::regex_match(suffix, suffixPattern)
        || name.back() == '.' || length < 1
        || static_cast<std::uint64_t>(length) > kMaxArtifactBytes) {
        reject(phase, "invalid");
    }
    (void)id;
    output = Json{{"name", name}, {"sha256", digest}, {"length", length}};
    return true;
}

struct Host {
    std::string environment;
    std::string channel;
    std::string profile;
    std::int64_t osBuild{};
    std::int64_t abiMajor{};
    std::int64_t abiMinor{};
};

Host parseHost(const Json& input) {
    const Json& value = input.at("host");
    Host host{stringField(value, "Environment", "host"),
        stringField(value, "Channel", "host"),
        stringField(value, "Profile", "host"),
        integerField(value, "OSBuild", "host"),
        integerField(value, "ABIMajor", "host"),
        integerField(value, "ABIMinor", "host")};
    if (!validEnvironment(host.environment)) reject("custom", "invalid");
    return host;
}

struct TargetCustom {
    Json json;
    std::string environment;
    std::string channel;
    std::string sourceCommit;
    std::int64_t promotion{};
};

TargetCustom validateTargetCustom(const Json& entry, const Json& targetIdentity,
                                  const Host& host, std::string_view phase) {
    const auto custom = entry.find("custom");
    if (custom == entry.end() || custom->is_null()) reject(phase, "target");
    const std::string raw = custom->dump();
    if (raw.size() > kMaxCustomBytes + 64U || !custom->is_object() || custom->size() != 1U
        || !custom->contains("motchi")) reject("custom", "invalid");
    const Json& c = custom->at("motchi");
    if (!c.is_object() || c.size() != 12U) reject("custom", "invalid");
    static const std::set<std::string> fields{"schema", "environment", "product", "artifactKind",
        "displayVersion", "platform", "runtimeAbi", "profiles", "compatibility", "channel",
        "promotionOrdinal", "sourceCommit"};
    for (auto it = c.begin(); it != c.end(); ++it) if (!fields.contains(it.key())) reject("custom", "invalid");
    const std::int64_t schema = integerField(c, "schema", "custom");
    const std::string environment = stringField(c, "environment", "custom");
    const std::string product = stringField(c, "product", "custom");
    const std::string artifactKind = stringField(c, "artifactKind", "custom");
    const std::string displayVersion = stringField(c, "displayVersion", "custom");
    const std::string platform = stringField(c, "platform", "custom");
    const std::string channel = stringField(c, "channel", "custom");
    const std::int64_t promotion = integerField(c, "promotionOrdinal", "custom");
    const std::string sourceCommit = stringField(c, "sourceCommit", "custom");
    const Json& abi = c.at("runtimeAbi");
    const Json& compatibility = c.at("compatibility");
    const auto profiles = c.find("profiles");
    if (!abi.is_object() || abi.size() != 3U || !compatibility.is_object() || compatibility.size() != 1U
        || profiles == c.end() || !profiles->is_array() || profiles->size() != 1U
        || !profiles->front().is_string()) reject("custom", "invalid");
    const std::int64_t abiMajor = integerField(abi, "major", "custom");
    const std::int64_t abiMinMinor = integerField(abi, "minMinor", "custom");
    const std::int64_t abiMaxMinor = integerField(abi, "maxMinor", "custom");
    const std::int64_t minimumBuild = integerField(compatibility, "minOsBuild", "custom");
    static const std::regex semver(R"(^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?$)", std::regex::ECMAScript);
    static const std::regex commit(R"(^[0-9a-f]{40}$)", std::regex::ECMAScript);
    const std::string profile = profiles->front().get<std::string>();
    if (schema != 1 || !validEnvironment(environment) || environment != host.environment
        || product != "motchi" || artifactKind != "standalone-runtime-exe"
        || displayVersion.size() > 64U || !std::regex_match(displayVersion, semver)
        || platform != "windows-x64" || abiMajor != 1 || abiMinMinor < 0 || abiMaxMinor > 65535
        || abiMinMinor > abiMaxMinor || profile != "standalone-dev-windows-x64"
        || profile != host.profile || minimumBuild < 22000 || minimumBuild > 99999
        || host.osBuild < minimumBuild || !validChannel(channel) || channel != host.channel
        || promotion < 1 || promotion > kMaxOrdinal || !std::regex_match(sourceCommit, commit)
        || host.abiMajor != abiMajor || host.abiMinor < abiMinMinor) {
        reject("custom", "invalid");
    }
    Json output = Json{{"schema", schema}, {"environment", environment}, {"product", product},
        {"artifactKind", artifactKind}, {"displayVersion", displayVersion}, {"platform", platform},
        {"runtimeAbi", Json{{"major", abiMajor}, {"minMinor", abiMinMinor}, {"maxMinor", abiMaxMinor}}},
        {"profiles", Json::array({profile})},
        {"compatibility", Json{{"minOsBuild", minimumBuild}}},
        {"channel", channel}, {"promotionOrdinal", promotion}, {"sourceCommit", sourceCommit}};
    (void)targetIdentity;
    return TargetCustom{std::move(output), environment, channel, sourceCommit, promotion};
}

MetadataIdentity metaIdentity(const Document& document) {
    return identity(document.bytes, document.version);
}

Json roleFloorsJson(const MetadataIdentity& root, const Document& timestamp,
                    const Document& snapshot, const Document& targets, const Document& channel) {
    return Json{{"root", root.toJson()},
        {"timestamp", metaIdentity(timestamp).toJson()},
        {"snapshot", metaIdentity(snapshot).toJson()},
        {"targets", metaIdentity(targets).toJson()},
        {"channel", metaIdentity(channel).toJson()}};
}

ParsedTime earliest(ParsedTime first, const ParsedTime& second) {
    if (second.instant < first.instant) return second;
    return first;
}

void validateAssignmentPairs(const Json& entries, std::string_view channel) {
    if (!entries.is_object()) reject("assignment", "invalid");
    const std::string prefix = std::string(channel) + "/";
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        if (it.value().is_null() || !it.key().starts_with(prefix)) reject("assignment", "invalid");
        const std::string name = it.key().substr(prefix.size());
        if (name.find_first_of("/\\") != std::string::npos) reject("assignment", "invalid");
        if (!name.ends_with(".assignment.json")) continue;
        const std::string base = name.substr(0, name.size() - std::string(".assignment.json").size());
        const std::string runtimePath = prefix + base;
        const auto runtime = entries.find(runtimePath);
        if (runtime == entries.end() || runtime->is_null()) reject("assignment", "invalid");
        const std::int64_t length = integerField(*runtime, "length", "assignment");
        const std::string digest = requiredDigest(*runtime, "assignment");
        if (length <= 0 || digest.size() != 64U || !base.starts_with(digest + ".")) {
            reject("assignment", "invalid");
        }
    }
}

Json typedIdentity(std::string name, std::string digest, std::int64_t length) {
    return Json{{"name", std::move(name)}, {"sha256", std::move(digest)}, {"length", length}};
}

struct Applicability {
    Json json;
    ParsedTime expires;
};

Applicability validateAssignmentCustom(const Json& assignmentEntry,
        const Json& assignmentIdentity, const Json& targetIdentity,
        const TargetCustom& custom, const MetadataIdentity& channelRole,
        const Host& host, EffectiveTime now) {
    const auto customField = assignmentEntry.find("custom");
    if (customField == assignmentEntry.end() || customField->is_null()) reject("assignment-custom", "invalid");
    const std::string raw = customField->dump();
    if (raw.size() > kMaxCustomBytes || !customField->is_object() || customField->size() != 1U
        || !customField->contains("motchi")) reject("assignment-custom", "invalid");
    const Json& d = customField->at("motchi");
    if (!d.is_object() || d.size() != 11U) reject("assignment-custom", "invalid");
    static const std::set<std::string> fields{"schema", "kind", "environment", "channel",
        "assignmentTarget", "target", "promotionOrdinal", "sourceCommit", "evidenceSha256",
        "signedRole", "applicabilityExpiresAt"};
    for (auto it = d.begin(); it != d.end(); ++it) if (!fields.contains(it.key())) reject("assignment-custom", "invalid");
    const Json& a = d.at("assignmentTarget");
    const Json& t = d.at("target");
    const Json& role = d.at("signedRole");
    if (!a.is_object() || a.size() != 3U || !t.is_object() || t.size() != 3U
        || !role.is_object() || role.size() != 2U) reject("assignment-custom", "invalid");
    const std::string assignmentName = stringField(a, "name", "assignment-custom");
    const std::string assignmentDigest = stringField(a, "sha256", "assignment-custom");
    const std::int64_t assignmentLength = integerField(a, "length", "assignment-custom");
    const std::string targetName = stringField(t, "name", "assignment-custom");
    const std::string targetDigest = stringField(t, "sha256", "assignment-custom");
    const std::int64_t targetLength = integerField(t, "length", "assignment-custom");
    const std::string channel = stringField(d, "channel", "assignment-custom");
    const std::string environment = stringField(d, "environment", "assignment-custom");
    const std::string sourceCommit = stringField(d, "sourceCommit", "assignment-custom");
    const std::string evidence = stringField(d, "evidenceSha256", "assignment-custom");
    const std::string roleName = stringField(role, "role", "assignment-custom");
    const std::int64_t roleVersion = integerField(role, "version", "assignment-custom");
    const std::int64_t promotion = integerField(d, "promotionOrdinal", "assignment-custom");
    ParsedTime expires;
    const std::string expiresText = stringField(d, "applicabilityExpiresAt", "assignment-custom");
    if (!parseTime(expiresText, expires) || expiresText.size() != 20U || expiresText.back() != 'Z'
        || expires.canonical != expiresText || expires.year < 1) reject("assignment-custom", "invalid");
    if (integerField(d, "schema", "assignment-custom") != 1
        || stringField(d, "kind", "assignment-custom") != "channel-assignment-descriptor"
        || !validEnvironment(environment) || environment != host.environment
        || !validChannel(channel) || channel != host.channel
        || assignmentName != assignmentIdentity.at("name").get<std::string>()
        || assignmentDigest != assignmentIdentity.at("sha256").get<std::string>()
        || assignmentLength != integer(assignmentIdentity.at("length"), "assignment-custom")
        || assignmentName != channel + "/" + targetIdentity.at("name").get<std::string>() + ".assignment.json"
        || !validDigest(assignmentDigest) || assignmentLength < 1
        || assignmentLength > static_cast<std::int64_t>(kMaxAssignmentBytes)
        || targetName != targetIdentity.at("name").get<std::string>()
        || targetDigest != targetIdentity.at("sha256").get<std::string>()
        || targetLength != integer(targetIdentity.at("length"), "assignment-custom")
        || promotion != custom.promotion || sourceCommit != custom.sourceCommit
        || environment != custom.environment || channel != custom.channel
        || !validDigest(evidence) || roleName != channel || roleVersion < 1
        || roleVersion != channelRole.version || !validIdentity(channelRole, kMaxTargetsBytes)) {
        reject("assignment-custom", "invalid");
    }
    if (now >= expires.instant) reject("applicability", "expired");
    Json result{
        {"AssignmentTarget", assignmentIdentity}, {"Target", targetIdentity},
        {"Environment", environment}, {"Channel", channel}, {"Promotion", promotion},
        {"SourceCommit", sourceCommit}, {"EvidenceSHA256", evidence},
        {"ChannelRole", channelRole.toJson()}, {"Expires", expires.canonical}};
    return Applicability{std::move(result), std::move(expires)};
}

VerifiedTarget verifyMetadataCore(const Json& input, const MetadataIdentity& enrolled,
                                  EffectiveTime now, Budget& budget) {
    const Json& bundle = input.at("bundle");
    if (!bundle.is_object()) reject("root", "metadata");
    Bytes rootBytes = decodeBase64(bundle.at("Root"), kMaxRootBytes, "root");
    Bytes timestampBytes = decodeBase64(bundle.at("Timestamp"), kMaxTimestampBytes, "timestamp");
    Bytes snapshotBytes = decodeBase64(bundle.at("Snapshot"), kMaxSnapshotBytes, "snapshot");
    Bytes targetsBytes = decodeBase64(bundle.at("Targets"), kMaxTargetsBytes, "targets");
    Bytes channelBytes = decodeBase64(bundle.at("Channel"), kMaxTargetsBytes, "channel");
    const std::size_t aggregate = rootBytes.size() + timestampBytes.size() + snapshotBytes.size()
        + targetsBytes.size() + channelBytes.size();
    if (aggregate > kMaxRootBytes + kMaxTimestampBytes + kMaxSnapshotBytes + 2U * kMaxTargetsBytes) {
        reject("metadata", "metadata");
    }
    if (!validIdentity(enrolled, kMaxRootBytes)
        || enrolled.length != static_cast<std::int64_t>(rootBytes.size())
        || enrolled.sha256 != sha256(rootBytes)) reject("root", "binding");
    Document root = parseDocument(std::move(rootBytes), kMaxRootBytes, "root", "root", budget);
    const Json& rootKeys = root.envelope.at("signed").at("keys");
    verifyRole(root, roleFor(root.envelope.at("signed"), "root", "root"), rootKeys, "root");
    if (root.version != enrolled.version || !validRootLayout(root, "root")) reject("root", "metadata");

    if (expiredAt(now, root.expires)) reject("root", "expired");
    Document timestamp = parseDocument(std::move(timestampBytes), kMaxTimestampBytes,
        "timestamp", "timestamp", budget);
    verifyRole(timestamp, roleFor(root.envelope.at("signed"), "timestamp", "timestamp"),
        rootKeys, "timestamp");
    if (expiredAt(now, timestamp.expires)) reject("timestamp", "expired");
    validateMetaBound(timestamp.envelope.at("signed").at("meta"), "snapshot.json", "snapshot");

    const Json& timestampMeta = timestamp.envelope.at("signed").at("meta");
    const Json& snapshotReference = timestampMeta.at("snapshot.json");
    verifyMetaBytes(timestampMeta, "snapshot.json", snapshotBytes, "snapshot");
    Document snapshot = parseDocument(std::move(snapshotBytes), kMaxSnapshotBytes,
        "snapshot", "snapshot", budget);
    verifyRole(snapshot, roleFor(root.envelope.at("signed"), "snapshot", "snapshot"),
        rootKeys, "snapshot");
    if (expiredAt(now, snapshot.expires)) reject("snapshot", "expired");
    verifyMetaVersion(timestampMeta, "snapshot.json", snapshot, "snapshot");
    const auto snapshotReferenceVersion = integerField(snapshotReference, "version", "snapshot");
    if (snapshot.version != snapshotReferenceVersion) reject("snapshot", "rollback");
    validateMetaBound(snapshot.envelope.at("signed").at("meta"), "targets.json", "targets");

    const Json& snapshotMeta = snapshot.envelope.at("signed").at("meta");
    verifyMetaBytes(snapshotMeta, "targets.json", targetsBytes, "targets");
    Document targets = parseDocument(std::move(targetsBytes), kMaxTargetsBytes,
        "targets", "targets", budget);
    verifyRole(targets, roleFor(root.envelope.at("signed"), "targets", "targets"),
        rootKeys, "targets");
    verifyMetaVersion(snapshotMeta, "targets.json", targets, "targets");
    if (expiredAt(now, targets.expires)) reject("targets", "expired");

    const Host host = parseHost(input);
    const std::string channelName = host.channel;
    if (!validChannelLayout(root, targets, "channel")) reject("channel", "metadata");
    if (!validChannel(channelName)) reject("channel", "invalid");
    const auto channelMetaName = channelName + ".json";
    validateMetaBound(snapshotMeta, channelMetaName, "channel");
    verifyMetaBytes(snapshotMeta, channelMetaName, channelBytes, "channel");
    Document channel = parseDocument(std::move(channelBytes), kMaxTargetsBytes,
        "targets", "channel", budget);
    const Json& channelRole = [&]() -> const Json& {
        const Json& roles = targets.envelope.at("signed").at("delegations").at("roles");
        for (const Json& role : roles) {
            if (stringField(role, "name", "channel") == channelName) return role;
        }
        reject("channel", "metadata");
    }();
    const Json& channelKeys = targets.envelope.at("signed").at("delegations").at("keys");
    verifyRole(channel, channelRole, channelKeys, "channel");
    const std::int64_t channelReferenceVersion = integerField(snapshotMeta.at(channelMetaName), "version", "channel");
    if (channel.version != channelReferenceVersion) reject("channel", "rollback");
    if (expiredAt(now, channel.expires)) reject("channel", "expired");

    ParsedTime expires = earliest(timestamp.expires, snapshot.expires);
    expires = earliest(std::move(expires), targets.expires);
    expires = earliest(std::move(expires), channel.expires);
    expires = earliest(std::move(expires), root.expires);
    if (now >= expires.instant) reject("chain", "expired");

    const std::string requested = stringField(input, "requested", "target");
    if (channel.envelope.at("signed").contains("delegations")
        && !channel.envelope.at("signed").at("delegations").is_null()) reject("target", "target");
    if (requested.find_first_of("/\\") != std::string::npos) reject("target", "target");
    const std::string repoPath = channelName + "/" + requested;
    const Json& targetEntries = channel.envelope.at("signed").at("targets");
    if (!targetEntries.is_object()) reject("target", "target");
    const auto targetEntry = targetEntries.find(repoPath);
    if (targetEntry == targetEntries.end() || targetEntry->is_null()) reject("target", "target");
    const Json& entry = *targetEntry;
    const std::int64_t targetLength = integerField(entry, "length", "target");
    const std::map<std::string, std::string> targetHashes = requiredTargetHashes(entry, "target");
    const std::string targetDigest = targetHashes.at("sha256");
    const auto customField = entry.find("custom");
    if (targetLength < 1 || targetLength > static_cast<std::int64_t>(kMaxArtifactBytes)
        || customField == entry.end() || customField->is_null()) reject("target", "target");
    Json targetJson = typedIdentity(requested, targetDigest, targetLength);
    Json unusedTarget;
    const MetadataIdentity targetPolicyPlaceholder{1, targetDigest, targetLength};
    (void)validTargetIdentity(targetPolicyPlaceholder, targetJson, "target", unusedTarget);
    const TargetCustom custom = validateTargetCustom(entry, targetJson, host, "target");
    const MetadataIdentity rootIdentity = identity(root.bytes, root.version);
    const MetadataIdentity timestampIdentity = metaIdentity(timestamp);
    const MetadataIdentity snapshotIdentity = metaIdentity(snapshot);
    const MetadataIdentity targetsIdentity = metaIdentity(targets);
    const MetadataIdentity channelIdentity = metaIdentity(channel);
    if (!validIdentity(rootIdentity, kMaxRootBytes)
        || !validIdentity(timestampIdentity, kMaxTimestampBytes)
        || !validIdentity(snapshotIdentity, kMaxSnapshotBytes)
        || !validIdentity(targetsIdentity, kMaxTargetsBytes)
        || !validIdentity(channelIdentity, kMaxTargetsBytes)) {
        reject("chain", "metadata");
    }
    Json applicabilityJson = Json::object();
    const auto targetMap = channel.envelope.at("signed").at("targets");
    validateAssignmentPairs(targetMap, channelName);
    const std::string assignmentPath = repoPath + ".assignment.json";
    const auto assignmentEntry = targetMap.find(assignmentPath);
    if (assignmentEntry == targetMap.end() || assignmentEntry->is_null()) {
        reject("assignment", "invalid");
    }
    const std::int64_t assignmentLength = integerField(*assignmentEntry, "length", "assignment");
    const std::string assignmentDigest = requiredDigest(*assignmentEntry, "assignment");
    if (assignmentLength < 1 || assignmentLength > static_cast<std::int64_t>(kMaxAssignmentBytes)) {
        reject("assignment", "invalid");
    }
    Json assignmentJson = typedIdentity(assignmentPath, assignmentDigest, assignmentLength);
    const Applicability applicability = validateAssignmentCustom(*assignmentEntry, assignmentJson,
        targetJson, custom, channelIdentity, host, now);
    applicabilityJson = applicability.json;
    expires = earliest(std::move(expires), applicability.expires);
    if (now >= expires.instant) reject("chain", "expired");
    Json verified{
        {"identity", targetJson},
        {"custom", custom.json},
        {"applicability", applicabilityJson},
        {"roles", roleFloorsJson(rootIdentity, timestamp, snapshot, targets, channel)},
        {"expires", expires.canonical}};
    return VerifiedTarget{std::move(verified), repoPath, targetDigest, targetHashes, targetLength};
}

Document openRoot(const Bytes& raw, const MetadataIdentity& enrolled, Budget& budget,
                  std::string_view phase) {
    if (!validIdentity(enrolled, kMaxRootBytes)
        || enrolled.length != static_cast<std::int64_t>(raw.size())
        || enrolled.sha256 != sha256(raw)) reject(phase, "binding");
    Document root = parseDocument(raw, kMaxRootBytes, "root", phase, budget);
    const Json& signedRoot = root.envelope.at("signed");
    const Json& keys = signedRoot.at("keys");
    verifyRole(root, roleFor(signedRoot, "root", phase), keys, phase);
    if (root.version != enrolled.version || !validRootLayout(root, phase)) reject(phase, "metadata");
    return root;
}

RootRotation rotateMetadataCore(const Json& input, const MetadataIdentity& enrolled,
                                Budget& budget) {
    const auto beforeField = input.find("rootBefore");
    if (beforeField == input.end() || beforeField->is_null()) reject("rotation", "metadata");
    Bytes previousBytes = decodeBase64(*beforeField, kMaxRootBytes, "rotation");
    const Json& bundle = input.at("bundle");
    Bytes nextBytes = decodeBase64(bundle.at("Root"), kMaxRootBytes, "rotation");
    Document previous = openRoot(previousBytes, enrolled, budget, "rotation");
    Document next = parseDocument(std::move(nextBytes), kMaxRootBytes, "root", "rotation", budget);
    const Json& previousRoot = previous.envelope.at("signed");
    const Json& nextRoot = next.envelope.at("signed");
    verifyRole(next, roleFor(previousRoot, "root", "rotation"),
        previousRoot.at("keys"), "rotation");
    if (next.version != previous.version + 1) reject("rotation", "rollback");
    verifyRole(next, roleFor(nextRoot, "root", "rotation"),
        nextRoot.at("keys"), "rotation");
    if (!validRootLayout(next, "rotation")) reject("rotation", "metadata");
    const MetadataIdentity nextIdentity = identity(next.bytes, next.version);
    if (!validIdentity(nextIdentity, kMaxRootBytes)) reject("rotation", "metadata");
    return RootRotation{enrolled, nextIdentity};
}

} // namespace

Json MetadataIdentity::toJson() const {
    return Json{{"version", version}, {"sha256", sha256}, {"length", length}};
}

MetadataIdentity MetadataIdentity::fromJson(const Json& value) {
    if (!value.is_object()) reject("identity", "metadata");
    MetadataIdentity result{integerField(value, "version", "identity"),
        stringField(value, "sha256", "identity"), integerField(value, "length", "identity")};
    if (!validIdentity(result, kMaxRootBytes)) reject("identity", "metadata");
    return result;
}

VerificationError::VerificationError(std::string phase, std::string category)
    : std::runtime_error(phase + "/" + category),
      phase_(std::move(phase)), category_(std::move(category)) {}

RootRotation rotateMetadata(const Json& input, const MetadataIdentity& enrolled,
                            SignatureWork* work) {
    ScopedSignatureWork active(work);
    Budget budget;
    try {
        return rotateMetadataCore(input, enrolled, budget);
    } catch (const VerificationError&) {
        throw;
    } catch (const std::exception&) {
        reject("rotation", "metadata");
    }
}

EffectiveTime parseEffectiveTime(const Json& value) {
    try {
        return parseTimeValue(value, "time").instant;
    } catch (const VerificationError&) {
        throw;
    } catch (const std::exception&) {
        reject("time", "metadata");
    }
}

VerifiedTarget verifyMetadata(const Json& input, const MetadataIdentity& enrolled,
                              EffectiveTime effectiveTime, SignatureWork* work) {
    ScopedSignatureWork active(work);
    Budget budget;
    try {
        return verifyMetadataCore(input, enrolled, effectiveTime, budget);
    } catch (const VerificationError&) {
        throw;
    } catch (const std::exception&) {
        reject("metadata", "metadata");
    }
}

Json measureAggregateWork(const Json& input, std::size_t requestBytesParsed) {
    SignatureWork work;
    MetadataIdentity enrolled;
    std::string stage = "rotation";
    try {
        enrolled = MetadataIdentity::fromJson(input.at("enrolled"));
        const Json& rotations = input.at("rotations");
        if (!rotations.is_array() || rotations.empty()) reject("rotation", "metadata");
        for (const Json& rotationInput : rotations) {
            const RootRotation rotation = rotateMetadata(rotationInput, enrolled, &work);
            enrolled = rotation.nextRoot;
        }
        stage = "metadata";
        const Json& finalInput = input.at("final");
        const EffectiveTime now = parseEffectiveTime(finalInput.at("now"));
        const VerifiedTarget verified = verifyMetadata(finalInput, enrolled, now, &work);
        Json byPhase = Json::object();
        for (const auto& [phase, count] : work.checksByPhase) byPhase[phase] = count;
        return Json{{"accepted", true}, {"stage", "accepted"}, {"error", ""},
            {"phase", "accepted"},
            {"activated", false}, {"requestBytesParsed", requestBytesParsed},
            {"metadataBytesParsed", work.metadataBytesParsed},
            {"canonicalBytesProduced", work.canonicalBytesProduced},
            {"signatureChecks", work.signatureChecks},
            {"signedBytesChecked", work.signedBytesChecked}, {"checksByPhase", byPhase},
            {"target", verified.goJson.at("identity")},
            {"assignment", verified.goJson.at("applicability").at("AssignmentTarget")}};
    } catch (const VerificationError& error) {
        Json byPhase = Json::object();
        for (const auto& [phase, count] : work.checksByPhase) byPhase[phase] = count;
        return Json{{"accepted", false}, {"stage", stage}, {"error", error.category()},
            {"phase", error.phase()},
            {"activated", false}, {"requestBytesParsed", requestBytesParsed},
            {"metadataBytesParsed", work.metadataBytesParsed},
            {"canonicalBytesProduced", work.canonicalBytesProduced},
            {"signatureChecks", work.signatureChecks},
            {"signedBytesChecked", work.signedBytesChecked}, {"checksByPhase", byPhase}};
    } catch (const std::exception&) {
        Json byPhase = Json::object();
        for (const auto& [phase, count] : work.checksByPhase) byPhase[phase] = count;
        return Json{{"accepted", false}, {"stage", stage}, {"error", "metadata"},
            {"phase", stage},
            {"activated", false}, {"requestBytesParsed", requestBytesParsed},
            {"metadataBytesParsed", work.metadataBytesParsed},
            {"canonicalBytesProduced", work.canonicalBytesProduced},
            {"signatureChecks", work.signatureChecks},
            {"signedBytesChecked", work.signedBytesChecked}, {"checksByPhase", byPhase}};
    }
}

void verifyBytes(std::string_view repoPath, std::span<const unsigned char> payload,
                const VerifiedTarget& verified) {
    if (repoPath != verified.repoPath || payload.size() != static_cast<std::size_t>(verified.length)) {
        reject("payload", "target");
    }
    const auto primaryHash = verified.hashes.find("sha256");
    if (primaryHash == verified.hashes.end() || primaryHash->second != verified.sha256) {
        reject("payload", "target");
    }
    const std::string actualSha256 = sha256(payload);
    if (actualSha256 != verified.sha256) reject("payload", "target");
    for (const auto& [algorithm, expected] : verified.hashes) {
        std::string actual;
        if (algorithm == "sha256") actual = actualSha256;
        else if (algorithm == "sha512") actual = sha512(payload);
        else reject("payload", "target");
        if (actual != expected) reject("payload", "target");
    }
}

void verifyParserBounds() {
    const auto rejectsMetadata = [](std::string_view raw, std::size_t maximum) {
        try {
            Budget budget;
            (void)parseStrict(raw, maximum, "metadata", budget);
        } catch (const VerificationError& error) {
            return error.category() == "metadata";
        }
        return false;
    };
    const std::string duplicate = R"({"same":1,"same":2})";
    const std::string tooDeep = R"({"bounded":)" + std::string(kMaxJsonDepth + 1U, '[') + "0"
        + std::string(kMaxJsonDepth + 1U, ']') + "}";
    const std::string tooLarge = R"({"pad":")" + std::string(kMaxTimestampBytes, 'x') + R"("})";
    std::string tooManyEvents;
    tooManyEvents.reserve(kMaxJsonEvents * 2U + 3U);
    tooManyEvents = R"({"bounded":[)";
    for (std::size_t i = 0; i <= kMaxJsonEvents; ++i) {
        if (i != 0U) tooManyEvents.push_back(',');
        tooManyEvents.push_back('0');
    }
    tooManyEvents += "]}";
    const std::string nulDocument = std::string("{\"x\":1}", 7U) + '\0' + "{}";
    if (!rejectsMetadata(duplicate, kMaxTimestampBytes)
        || !rejectsMetadata(tooDeep, kMaxTimestampBytes)
        || !rejectsMetadata(tooLarge, kMaxTimestampBytes)
        || !rejectsMetadata(tooManyEvents, kMaxTargetsBytes)
        || !rejectsMetadata(nulDocument, kMaxTimestampBytes)) {
        throw std::runtime_error("bounded metadata parser self-check failed");
    }
    const std::string unicodeKey{"\xC3\xA9", 2U};
    Json canonicalProbe = Json::object();
    canonicalProbe["z"] = "quote\"and\\slash";
    canonicalProbe["a"] = true;
    canonicalProbe[unicodeKey] = 1;
    const std::string expected = std::string("{\"a\":true,\"z\":\"quote\\\"and\\\\slash\",\"")
        + unicodeKey + "\":1}";
    if (canonical(canonicalProbe) != expected) {
        throw std::runtime_error("canonical signed-data string or key ordering self-check failed");
    }
}

void verifyPayloadHashChecks() {
    const std::string payloadText = "Motchi native target hash check";
    const auto payload = std::span<const unsigned char>(
        reinterpret_cast<const unsigned char*>(payloadText.data()), payloadText.size());
    const std::string sha256Digest = sha256(payload);
    const std::string sha512Digest = sha512(payload);
    const VerifiedTarget verified{Json::object(), "dev/fixture.exe", sha256Digest,
        {{"sha256", sha256Digest}, {"sha512", sha512Digest}},
        static_cast<std::int64_t>(payload.size())};
    verifyBytes("dev/fixture.exe", payload, verified);
    const VerifiedTarget sha256Only{Json::object(), "dev/fixture.exe", sha256Digest,
        {{"sha256", sha256Digest}}, static_cast<std::int64_t>(payload.size())};
    verifyBytes("dev/fixture.exe", payload, sha256Only);

    const auto rejectsTarget = [&](const VerifiedTarget& candidate) {
        try {
            verifyBytes("dev/fixture.exe", payload, candidate);
        } catch (const VerificationError& error) {
            return error.phase() == "payload" && error.category() == "target";
        }
        return false;
    };
    VerifiedTarget wrongSha512 = verified;
    wrongSha512.hashes["sha512"] = std::string(crypto_hash_sha512_BYTES * 2U, '0');
    VerifiedTarget unknownHash = verified;
    unknownHash.hashes["sha3"] = "00";
    if (!rejectsTarget(wrongSha512) || !rejectsTarget(unknownHash)) {
        throw std::runtime_error("target hash algorithm self-check failed");
    }
}

void measureRoleWork(std::ostream& out) {
    constexpr std::size_t keyCount = 64;
    constexpr std::string_view phase = "workload";
    Document document;
    document.signedPart = Json{{"payload", std::string(4U * 1024U * 1024U, 'x')}};
    const std::string message = canonical(document.signedPart);
    const auto* messageBytes = reinterpret_cast<const unsigned char*>(message.data());
    Json keys = Json::object();
    Json ids = Json::array();
    for (std::size_t i = 0; i < keyCount; ++i) {
        std::array<unsigned char, crypto_sign_ed25519_PUBLICKEYBYTES> publicKey{};
        std::array<unsigned char, crypto_sign_ed25519_SECRETKEYBYTES> privateKey{};
        std::array<unsigned char, crypto_sign_ed25519_SEEDBYTES> seed{};
        seed[0] = static_cast<unsigned char>(i);
        if (crypto_sign_ed25519_seed_keypair(publicKey.data(), privateKey.data(), seed.data()) != 0) {
            throw std::runtime_error("fixture key generation failed");
        }
        const Json key{{"keytype", "ed25519"}, {"scheme", "ed25519"},
            {"keyval", {{"public", encodeHex(publicKey)}}}};
        const std::string keyBytes = canonical(key);
        const auto id = sha256(std::span<const unsigned char>(
            reinterpret_cast<const unsigned char*>(keyBytes.data()), keyBytes.size()));
        Bytes signature(crypto_sign_ed25519_BYTES);
        const int signedOk = crypto_sign_ed25519_detached(signature.data(), nullptr, messageBytes,
            message.size(), privateKey.data());
        sodium_memzero(privateKey.data(), privateKey.size());
        if (signedOk != 0) throw std::runtime_error("fixture signing failed");
        document.signatureByKeyId.emplace(id, document.signatures.size());
        document.signatures.push_back(SignatureEntry{id, std::move(signature)});
        keys[id] = key;
        ids.push_back(id);
    }

    for (const std::size_t threshold : {std::size_t{1}, keyCount}) {
        const Json role{{"keyids", ids}, {"threshold", threshold}};
        for (int sample = 0; sample < 5; ++sample) {
            const auto start = std::chrono::steady_clock::now();
            const RoleWork work = verifyRole(document, role, keys, phase);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            if (work.signatureChecks != threshold || work.signedBytesChecked != threshold * message.size()) {
                throw std::runtime_error("unexpected authorized signature workload");
            }
            out << "keys=" << keyCount << " threshold=" << threshold << " checks=" << work.signatureChecks
                << " signed-bytes=" << work.signedBytesChecked << " elapsed-ms="
                << std::chrono::duration<double, std::milli>(elapsed).count() << '\n';
        }
    }

    const auto expectRejection = [&](const Json& role, std::string_view category) {
        try {
            (void)verifyRole(document, role, keys, phase);
        } catch (const VerificationError& error) {
            if (error.phase() == phase && error.category() == category) return;
            throw;
        }
        throw std::runtime_error("authorized role unexpectedly accepted");
    };
    Json duplicate = ids;
    duplicate.back() = duplicate.front();
    expectRejection(Json{{"keyids", duplicate}, {"threshold", 1}}, "metadata");
    Json unknown = ids;
    unknown.back() = std::string(64, '0');
    expectRejection(Json{{"keyids", unknown}, {"threshold", 1}}, "metadata");
    document.signatureByKeyId.erase(ids.front().get_ref<const std::string&>());
    expectRejection(Json{{"keyids", ids}, {"threshold", keyCount}}, "signature");
    out << "PASS: duplicate and unknown key IDs reject after threshold; missing signature rejects at full threshold\n";
}

} // namespace motchi::native_tuf
