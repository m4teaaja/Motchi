#include <sodium.h>
#include <nlohmann/json.hpp>

#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <regex>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

using Json = nlohmann::json;
using Bytes = std::vector<unsigned char>;
using TimePoint = std::chrono::time_point<std::chrono::system_clock, std::chrono::seconds>;

constexpr std::size_t kMaxCorpusBytes = 16U * 1024U * 1024U;
constexpr std::size_t kMaxRootBytes = 512'000U;
constexpr std::size_t kMaxTimestampBytes = 16'384U;
constexpr std::size_t kMaxSnapshotBytes = 2'000'000U;
constexpr std::size_t kMaxJsonDepth = 24U;
constexpr std::size_t kMaxJsonEvents = 1'000'000U;

struct Failure final : std::runtime_error {
    Failure(std::string stageValue, std::string errorValue)
        : std::runtime_error(stageValue + "/" + errorValue),
          stage(std::move(stageValue)), error(std::move(errorValue)) {}
    std::string stage;
    std::string error;
};

struct Identity {
    std::int64_t version;
    std::string digest;
    std::int64_t length;
};

class DuplicateCheckingSax final : public nlohmann::json_sax<Json> {
public:
    bool null() override { return countEvent(); }
    bool boolean(bool) override { return countEvent(); }
    bool number_integer(number_integer_t) override { return countEvent(); }
    bool number_unsigned(number_unsigned_t) override { return countEvent(); }
    bool number_float(number_float_t, const string_t&) override { failed_ = true; return false; }
    bool string(string_t&) override { return countEvent(); }
    bool binary(binary_t&) override { failed_ = true; return false; }
    bool start_object(std::size_t) override { return start(true); }
    bool key(string_t& keyValue) override {
        if (!countEvent() || frames_.empty() || !frames_.back().object) {
            failed_ = true;
            return false;
        }
        if (!frames_.back().keys.insert(keyValue).second) {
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

    bool countEvent() {
        if (++events_ > kMaxJsonEvents) {
            failed_ = true;
            return false;
        }
        return true;
    }
    bool start(bool object) {
        if (!countEvent() || frames_.size() + 1U > kMaxJsonDepth) {
            failed_ = true;
            return false;
        }
        frames_.push_back(Frame{object, {}});
        return true;
    }
    bool end(bool object) {
        if (!countEvent() || frames_.empty() || frames_.back().object != object) {
            failed_ = true;
            return false;
        }
        frames_.pop_back();
        return true;
    }

    std::vector<Frame> frames_;
    std::size_t events_ = 0;
    bool duplicate_ = false;
    bool failed_ = false;
};

[[noreturn]] void reject(std::string_view stage, std::string_view error) {
    throw Failure(std::string(stage), std::string(error));
}

Json parseStrict(std::string_view raw, std::size_t maximum, std::string_view stage,
                 bool requireObject) {
    if (raw.empty() || raw.size() > maximum) reject(stage, "metadata");
    DuplicateCheckingSax sax;
    if (!Json::sax_parse(raw, &sax, Json::input_format_t::json, true, false)
        || sax.failed() || sax.duplicate()) reject(stage, "metadata");
    try {
        Json parsed = Json::parse(raw);
        if (requireObject && !parsed.is_object()) reject(stage, "metadata");
        return parsed;
    } catch (const Failure&) {
        throw;
    } catch (const std::exception&) {
        reject(stage, "metadata");
    }
}

std::string canonicalString(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 2U);
    out.push_back('"');
    for (const unsigned char ch : value) {
        if (ch < 0x20U) throw std::runtime_error("control character in canonical JSON string");
        if (ch == '"' || ch == '\\') out.push_back('\\');
        out.push_back(static_cast<char>(ch));
    }
    out.push_back('"');
    return out;
}

void appendCanonical(const Json& value, std::string& out) {
    if (value.is_object()) {
        out.push_back('{');
        bool first = true;
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!first) out.push_back(',');
            first = false;
            out += canonicalString(it.key());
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
        out += canonicalString(value.get_ref<const std::string&>());
    } else if (value.is_number_integer() || value.is_number_unsigned()) {
        out += value.dump();
    } else if (value.is_boolean()) {
        out += value.get<bool>() ? "true" : "false";
    } else if (value.is_null()) {
        out += "null";
    } else {
        throw std::runtime_error("unsupported canonical JSON value");
    }
}

std::string canonical(const Json& value) {
    std::string result;
    result.reserve(4096U);
    appendCanonical(value, result);
    return result;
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

Bytes decodeBase64(const Json& value) {
    if (!value.is_string()) throw std::runtime_error("expected base64 string");
    const std::string text = value.get<std::string>();
    Bytes result(text.size());
    std::size_t size = 0;
    if (sodium_base642bin(result.data(), result.size(), text.data(), text.size(),
                          nullptr, &size, nullptr, sodium_base64_VARIANT_ORIGINAL) != 0) {
        throw std::runtime_error("invalid base64");
    }
    result.resize(size);
    return result;
}

Bytes decodeHexPublicKey(const Json& value) {
    if (!value.is_string()) throw std::runtime_error("expected public key hex");
    const std::string text = value.get<std::string>();
    if (text.size() != crypto_sign_ed25519_PUBLICKEYBYTES * 2U
        || text.find_first_not_of("0123456789abcdef") != std::string::npos) {
        throw std::runtime_error("invalid public key hex");
    }
    Bytes result(crypto_sign_ed25519_PUBLICKEYBYTES);
    std::size_t size = 0;
    if (sodium_hex2bin(result.data(), result.size(), text.data(), text.size(),
                       nullptr, &size, nullptr) != 0 || size != result.size()) {
        throw std::runtime_error("invalid public key hex");
    }
    return result;
}

Bytes decodeHexSignature(const Json& value) {
    if (!value.is_string()) throw std::runtime_error("expected signature hex");
    const std::string text = value.get<std::string>();
    if (text.size() != crypto_sign_ed25519_BYTES * 2U
        || text.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
        throw std::runtime_error("invalid signature hex");
    }
    Bytes result(crypto_sign_ed25519_BYTES);
    std::size_t size = 0;
    if (sodium_hex2bin(result.data(), result.size(), text.data(), text.size(),
                       nullptr, &size, nullptr) != 0 || size != result.size()) {
        throw std::runtime_error("invalid signature hex");
    }
    return result;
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

std::int64_t integer(const Json& value) {
    if (value.is_number_integer()) return value.get<std::int64_t>();
    if (value.is_number_unsigned()) {
        const auto n = value.get<std::uint64_t>();
        if (n <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return static_cast<std::int64_t>(n);
        }
    }
    throw std::runtime_error("expected bounded integer");
}

std::string stringField(const Json& object, std::string_view name) {
    const auto found = object.find(std::string(name));
    if (found == object.end() || !found->is_string()) throw std::runtime_error("missing string");
    return found->get<std::string>();
}

bool parseTime(std::string_view text, TimePoint& result) {
    if (text.size() != 20U || text[4] != '-' || text[7] != '-' || text[10] != 'T'
        || text[13] != ':' || text[16] != ':' || text[19] != 'Z') return false;
    const auto parsePart = [&](std::size_t start, std::size_t length, int& value) {
        const auto begin = text.data() + start;
        const auto end = begin + length;
        const auto parsed = std::from_chars(begin, end, value);
        return parsed.ec == std::errc{} && parsed.ptr == end;
    };
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (!parsePart(0, 4, year) || !parsePart(5, 2, month) || !parsePart(8, 2, day)
        || !parsePart(11, 2, hour) || !parsePart(14, 2, minute) || !parsePart(17, 2, second)) {
        return false;
    }
    const std::chrono::year_month_day calendar{std::chrono::year{year},
        std::chrono::month{static_cast<unsigned>(month)}, std::chrono::day{static_cast<unsigned>(day)}};
    if (!calendar.ok() || hour > 23 || minute > 59 || second > 59) return false;
    result = TimePoint{std::chrono::sys_days{calendar}.time_since_epoch()
        + std::chrono::hours{hour} + std::chrono::minutes{minute} + std::chrono::seconds{second}};
    return true;
}

void requireNotExpired(const Json& signedPart, TimePoint now) {
    TimePoint expires{};
    if (!parseTime(stringField(signedPart, "expires"), expires)) reject("metadata", "metadata");
    if (now >= expires) reject("metadata", "expired");
}

std::map<std::string, Bytes> parseKeys(const Json& keys) {
    if (!keys.is_object()) throw std::runtime_error("keys are not an object");
    std::map<std::string, Bytes> result;
    for (auto it = keys.begin(); it != keys.end(); ++it) {
        const Json& value = it.value();
        if (stringField(value, "keytype") != "ed25519"
            || stringField(value, "scheme") != "ed25519") {
            throw std::runtime_error("unsupported key type");
        }
        const Bytes publicKey = decodeHexPublicKey(value.at("keyval").at("public"));
        const std::string encoded = canonical(value);
        if (!admitsPoint(publicKey) || sha256(std::span<const unsigned char>(
                reinterpret_cast<const unsigned char*>(encoded.data()), encoded.size())) != it.key()) {
            throw std::runtime_error("invalid key admission or key id");
        }
        result.emplace(it.key(), publicKey);
    }
    return result;
}

bool validRootLayout(const Json& root, const std::map<std::string, Bytes>& keys) {
    const Json& signedRoot = root.at("signed");
    if (!signedRoot.value("consistent_snapshot", false)) return false;
    const Json& roles = signedRoot.at("roles");
    if (!roles.is_object() || roles.size() != 4U) return false;
    const std::array<std::string_view, 4> names{"root", "timestamp", "snapshot", "targets"};
    std::set<std::string> seenKeys;
    for (const auto name : names) {
        const Json& role = roles.at(std::string(name));
        if (!role.at("keyids").is_array()) return false;
        const auto threshold = integer(role.at("threshold"));
        if (threshold < 1 || static_cast<std::uint64_t>(threshold) > role.at("keyids").size()) return false;
        std::set<std::string> seenIds;
        for (const Json& value : role.at("keyids")) {
            if (!value.is_string()) return false;
            const std::string id = value.get<std::string>();
            if (!keys.contains(id) || !seenIds.insert(id).second) return false;
            std::array<char, crypto_sign_ed25519_PUBLICKEYBYTES * 2U + 1U> encoded{};
            sodium_bin2hex(encoded.data(), encoded.size(), keys.at(id).data(), keys.at(id).size());
            if (!seenKeys.insert(encoded.data()).second) return false;
        }
    }
    return true;
}

bool verifyRole(const Json& envelope, const Json& role,
               const std::map<std::string, Bytes>& keys) {
    if (!envelope.at("signatures").is_array() || !role.at("keyids").is_array()) return false;
    const auto threshold = integer(role.at("threshold"));
    if (threshold < 1 || static_cast<std::uint64_t>(threshold) > role.at("keyids").size()) return false;
    std::set<std::string> allowed;
    for (const Json& id : role.at("keyids")) {
        if (!id.is_string() || !allowed.insert(id.get<std::string>()).second) return false;
    }
    const std::string message = canonical(envelope.at("signed"));
    std::set<std::string> verified;
    for (const Json& signature : envelope.at("signatures")) {
        if (!signature.is_object()) continue;
        const auto idValue = signature.find("keyid");
        const auto sigValue = signature.find("sig");
        if (idValue == signature.end() || sigValue == signature.end()
            || !idValue->is_string() || !sigValue->is_string()) continue;
        const std::string id = idValue->get<std::string>();
        if (!allowed.contains(id) || verified.contains(id) || !keys.contains(id)) continue;
        const Bytes sig = decodeHexSignature(*sigValue);
        const bool admitted = admitsSignature(sig);
        const int verification = admitted ? crypto_sign_ed25519_verify_detached(sig.data(),
                reinterpret_cast<const unsigned char*>(message.data()),
                static_cast<unsigned long long>(message.size()), keys.at(id).data()) : -99;
        (void)admitted;
        if (verification == 0) {
            verified.insert(id);
        }
    }
    return verified.size() >= static_cast<std::size_t>(threshold);
}

void validateSignatureEnvelope(const Json& envelope) {
    const auto signatures = envelope.find("signatures");
    if (signatures == envelope.end() || signatures->is_null()) return;
    if (!signatures->is_array()) reject("metadata", "metadata");
    std::set<std::string> seen;
    for (const Json& signature : *signatures) {
        if (signature.is_null()) {
            if (!seen.insert("").second) reject("metadata", "metadata");
            continue;
        }
        if (!signature.is_object()) reject("metadata", "metadata");
        const auto idValue = signature.find("keyid");
        const auto sigValue = signature.find("sig");
        if ((idValue != signature.end() && !idValue->is_string())
            || (sigValue != signature.end() && !sigValue->is_string())) {
            reject("metadata", "metadata");
        }
        const std::string id = idValue == signature.end() ? "" : idValue->get<std::string>();
        if (!seen.insert(id).second) reject("metadata", "metadata");
        if (sigValue != signature.end()) {
            const std::string sig = sigValue->get<std::string>();
            if (sig.size() % 2U != 0U
                || sig.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
                reject("metadata", "metadata");
            }
        }
    }
}

void validateSpecVersion(const Json& envelope) {
    const std::string specVersion = stringField(envelope.at("signed"), "spec_version");
    static const std::regex supportedSpecVersion(R"(^1\.[0-9]+(\.[0-9]+)?$)", std::regex::ECMAScript);
    if (!std::regex_match(specVersion, supportedSpecVersion)) reject("metadata", "metadata");
}

void requireRole(const Json& envelope, const Json& role,
                const std::map<std::string, Bytes>& keys) {
    try {
        if (verifyRole(envelope, role, keys)) return;
    } catch (const std::exception&) {
        reject("metadata", "metadata");
    }
    reject("metadata", "signature");
}

Identity identity(std::span<const unsigned char> bytes, std::int64_t version) {
    return Identity{version, sha256(bytes), static_cast<std::int64_t>(bytes.size())};
}

bool equalsIdentity(const Json& expected, const Identity& actual) {
    return integer(expected.at("version")) == actual.version
        && stringField(expected, "sha256") == actual.digest
        && integer(expected.at("length")) == actual.length;
}

void checkMetaLink(const Json& references, std::string_view name,
                   std::span<const unsigned char> bytes, const Json& target) {
    const auto found = references.find(std::string(name));
    if (found == references.end() || !found->is_object()
        || integer(found->at("length")) != static_cast<std::int64_t>(bytes.size())
        || stringField(found->at("hashes"), "sha256") != sha256(bytes)
        || integer(found->at("version")) != integer(target.at("signed").at("version"))) {
        reject("metadata", "binding");
    }
}

std::string versionType(const Json& metadata, std::string_view expectedType) {
    const Json& signedPart = metadata.at("signed");
    if (stringField(signedPart, "_type") != expectedType) reject("metadata", "metadata");
    validateSpecVersion(metadata);
    const auto version = integer(signedPart.at("version"));
    if (version < 1) reject("metadata", "metadata");
    return std::to_string(version);
}

Bytes bundleBytes(const Json& bundle, std::string_view field) {
    return decodeBase64(bundle.at(std::string(field)));
}

struct PrefixResult {
    std::string stage;
    std::string error;
    Identity root;
    Identity timestamp;
    Identity snapshot;
};

PrefixResult verifyRootTimestampSnapshot(const Json& input) {
    const Json& state = input.at("state");
    const Json& bundle = input.at("bundle");
    const Bytes rootBytes = bundleBytes(bundle, "Root");
    const Bytes timestampBytes = bundleBytes(bundle, "Timestamp");
    const Bytes snapshotBytes = bundleBytes(bundle, "Snapshot");
    const std::string nowText = stringField(input, "now");
    TimePoint now{};
    if (!parseTime(nowText, now)) reject("metadata", "metadata");

    const Json& enrolled = state.at("root");
    if (integer(enrolled.at("length")) != static_cast<std::int64_t>(rootBytes.size())
        || stringField(enrolled, "sha256") != sha256(rootBytes)) reject("metadata", "binding");
    Json root = parseStrict(std::string_view(reinterpret_cast<const char*>(rootBytes.data()), rootBytes.size()),
                            kMaxRootBytes, "metadata", true);
    validateSignatureEnvelope(root);
    validateSpecVersion(root);
    const auto rootVersion = integer(root.at("signed").at("version"));
    if (versionType(root, "root") != std::to_string(integer(enrolled.at("version")))) {
        reject("metadata", "metadata");
    }
    const auto rootKeys = parseKeys(root.at("signed").at("keys"));
    if (!validRootLayout(root, rootKeys)) reject("metadata", "metadata");
    const Json& rootRoles = root.at("signed").at("roles");
    requireRole(root, rootRoles.at("root"), rootKeys);
    requireNotExpired(root.at("signed"), now);

    Json timestamp = parseStrict(std::string_view(reinterpret_cast<const char*>(timestampBytes.data()),
        timestampBytes.size()), kMaxTimestampBytes, "metadata", true);
    validateSignatureEnvelope(timestamp);
    validateSpecVersion(timestamp);
    (void)versionType(timestamp, "timestamp");
    requireRole(timestamp, rootRoles.at("timestamp"), rootKeys);
    requireNotExpired(timestamp.at("signed"), now);

    Json snapshot = parseStrict(std::string_view(reinterpret_cast<const char*>(snapshotBytes.data()),
        snapshotBytes.size()), kMaxSnapshotBytes, "metadata", true);
    validateSignatureEnvelope(snapshot);
    validateSpecVersion(snapshot);
    checkMetaLink(timestamp.at("signed").at("meta"), "snapshot.json", snapshotBytes, snapshot);
    (void)versionType(snapshot, "snapshot");
    requireRole(snapshot, rootRoles.at("snapshot"), rootKeys);
    requireNotExpired(snapshot.at("signed"), now);

    return PrefixResult{"prefix_verified", "", identity(rootBytes, rootVersion),
        identity(timestampBytes, integer(timestamp.at("signed").at("version"))),
        identity(snapshotBytes, integer(snapshot.at("signed").at("version")))};
}

std::string readBoundedFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open Go parity corpus");
    file.seekg(0, std::ios::end);
    const auto size = file.tellg();
    if (size <= 0 || static_cast<std::uint64_t>(size) > kMaxCorpusBytes) {
        throw std::runtime_error("Go parity corpus exceeds byte bound");
    }
    file.seekg(0, std::ios::beg);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

bool rejects(const std::string& raw, std::size_t maximum, bool requireObject) {
    try {
        (void)parseStrict(raw, maximum, "metadata", requireObject);
    } catch (const Failure& error) {
        return error.error == "metadata";
    }
    return false;
}

void checkParserBounds() {
    const std::string duplicate = R"({"same":1,"same":2})";
    const std::string tooDeep = std::string(kMaxJsonDepth + 1U, '[') + "0"
        + std::string(kMaxJsonDepth + 1U, ']');
    const std::string tooLarge = R"({"pad":")" + std::string(kMaxTimestampBytes, 'x') + R"("})";
    if (!rejects(duplicate, kMaxTimestampBytes, true)
        || !rejects(tooDeep, kMaxTimestampBytes, false)
        || !rejects(tooLarge, kMaxTimestampBytes, true)) {
        throw std::runtime_error("bounded JSON parser self-check failed");
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2 || sodium_init() < 0 || std::string_view(sodium_version_string()) != "1.0.22") {
        std::cerr << "usage: native_tuf_profile_test <Go parity corpus>; expected libsodium 1.0.22\n";
        return 2;
    }
    try {
        checkParserBounds();
        const std::string raw = readBoundedFile(argv[1]);
        Json vectors = parseStrict(raw, kMaxCorpusBytes, "corpus", false);
        if (!vectors.is_array() || vectors.size() != 31U) {
            throw std::runtime_error("Go parity corpus case count changed");
        }
        const std::set<std::string> selected{
            "accepted", "reencoded-canonical-json-signature", "wrong-root-bytes",
            "wrong-timestamp-key", "mixed-snapshot", "malformed-json", "duplicate-member",
            "expired-timestamp", "timestamp-expiry-equality", "unsupported-spec-version-major",
            "invalid-spec-version-components", "duplicate-signature-keyid",
            "malformed-unauthorized-signature"};
        std::size_t compared = 0;
        std::size_t positive = 0;
        for (const Json& vector : vectors) {
            const std::string name = stringField(vector, "name");
            if (!selected.contains(name)) continue;
            const Json& expected = vector.at("expected");
            try {
                const PrefixResult actual = verifyRootTimestampSnapshot(vector.at("input"));
                if (name != "accepted" && name != "reencoded-canonical-json-signature") {
                    std::cerr << name << ": native accepted a vector Go rejected at the prefix\n";
                    return 1;
                }
                if (stringField(expected, "stage") != "accepted" || !expected.at("verified").is_object()
                    || !equalsIdentity(expected.at("verified").at("roles").at("root"), actual.root)
                    || !equalsIdentity(expected.at("verified").at("roles").at("timestamp"), actual.timestamp)
                    || !equalsIdentity(expected.at("verified").at("roles").at("snapshot"), actual.snapshot)) {
                    std::cerr << name << ": root/timestamp/snapshot identities differ from Go oracle\n";
                    return 1;
                }
                ++positive;
            } catch (const Failure& error) {
                if (name == "accepted" || name == "reencoded-canonical-json-signature"
                    || stringField(expected, "stage") != error.stage
                    || stringField(expected, "error") != error.error) {
                    std::cerr << name << ": Go oracle expected " << stringField(expected, "stage")
                              << '/' << stringField(expected, "error") << ", native observed "
                              << error.stage << '/' << error.error << '\n';
                    return 1;
                }
            }
            ++compared;
        }
        if (compared != selected.size() || positive != 2U) {
            throw std::runtime_error("native prefix comparison inventory changed");
        }
        std::cout << "PASS: " << compared << " selected cases matched the Go prefix oracle\n";
        std::cout << "PASS: " << positive << " valid vectors matched exact root/timestamp/snapshot identities\n";
        std::cout << "PASS: bounded parser rejected duplicate, depth >24, and oversize inputs\n";
        std::cout << "NOT_RUN: target, channel, applicability, payload, rotation, and durable-floor semantics\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
