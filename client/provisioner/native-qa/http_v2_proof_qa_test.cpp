#include "credential_store.hpp"
#include "http_v2_proof_qa.hpp"

#include <nlohmann/json.hpp>
#include <sodium.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

using json = nlohmann::json;
using motchi::credential_qa::DeviceKey;
using motchi::credential_qa::Status;
using motchi::credential_qa::Store;
using motchi::http_v2_proof_qa::Fields;

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

class TestRootCleanup {
public:
    TestRootCleanup(std::filesystem::path root, std::filesystem::path parent, bool owned)
        : root_(std::move(root)), parent_(std::move(parent)), owned_(owned) {}
    ~TestRootCleanup() { remove(); }
    bool remove() noexcept {
        if (!owned_) return true;
        std::error_code ec;
        if (root_.parent_path() != parent_ || root_ != root_.lexically_normal()
            || !std::filesystem::is_directory(root_, ec) || ec
            || std::filesystem::is_symlink(root_, ec) || ec) return false;
        const auto count = std::filesystem::remove_all(root_, ec);
        if (ec || count == 0 || std::filesystem::exists(root_, ec) || ec) return false;
        owned_ = false;
        return true;
    }
private:
    std::filesystem::path root_;
    std::filesystem::path parent_;
    bool owned_ = false;
};

template <std::size_t N>
bool decode_array(const std::string& encoded, std::array<unsigned char, N>& output) {
    std::vector<unsigned char> decoded;
    if (!motchi::http_v2_proof_qa::decode_base64url_exact(encoded, N, decoded)) return false;
    std::copy(decoded.begin(), decoded.end(), output.begin());
    sodium_memzero(decoded.data(), decoded.size());
    return true;
}

Fields golden_fields(const json& value) {
    Fields fields;
    fields.issuer = value.at("issuer").get<std::string>();
    fields.audience = value.at("audience").get<std::string>();
    fields.operation = value.at("operation").get<std::string>();
    fields.expiry_text = value.at("expiry").get<std::string>();
    check(decode_array(value.at("id").get<std::string>(), fields.challenge_id), "golden challenge ID is canonical 16-byte base64url");
    check(decode_array(value.at("nonce").get<std::string>(), fields.nonce), "golden nonce is canonical 32-byte base64url");
    check(decode_array(value.at("state").get<std::string>(), fields.state), "golden state is canonical 32-byte base64url");
    check(decode_array(value.at("ed25519Public").get<std::string>(), fields.public_key), "golden public key is canonical 32-byte base64url");
    check(decode_array(value.at("context").get<std::string>(), fields.context_hash), "golden context is canonical 32-byte base64url");
    return fields;
}

std::string encode_base64url(const unsigned char* bytes, std::size_t length) {
    std::vector<char> encoded(sodium_base64_ENCODED_LEN(length, sodium_base64_VARIANT_URLSAFE_NO_PADDING));
    sodium_bin2base64(encoded.data(), encoded.size(), bytes, length, sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    return std::string(encoded.data());
}

void check_context_parity(const json& value, const Fields& fields) {
    const auto verifier = value.value("verifier", std::string{});
    const auto predecessor = value.value("predecessor", std::string{});
    std::array<unsigned char, 32> derived{};
    check(motchi::http_v2_proof_qa::derive_operation_context(fields.operation, verifier, predecessor, derived),
          "derive " + fields.operation + " operation context from source input");
    check(derived == fields.context_hash, "derived " + fields.operation + " context matches golden context bytes");

    if (fields.operation == "discord") {
        auto changed_verifier = verifier;
        if (!changed_verifier.empty()) changed_verifier[0] = changed_verifier[0] == 'a' ? 'b' : 'a';
        std::array<unsigned char, 32> changed{};
        check(motchi::http_v2_proof_qa::derive_operation_context("discord", changed_verifier, "", changed),
              "derive Discord context after verifier change");
        check(changed != derived, "Discord context hashes exact verifier bytes");
    } else {
        std::vector<unsigned char> token;
        check(motchi::http_v2_proof_qa::decode_base64url_exact(predecessor, 32, token),
              "decode golden refresh predecessor canonically");
        if (token.size() == 32) {
            token[0] ^= 1;
            const auto changed_predecessor = encode_base64url(token.data(), token.size());
            std::array<unsigned char, 32> changed{};
            check(motchi::http_v2_proof_qa::derive_operation_context("refresh", "", changed_predecessor, changed),
                  "derive refresh context after predecessor change");
            check(changed != derived, "refresh context hashes decoded predecessor bytes");
            sodium_memzero(token.data(), token.size());
        }
    }
}

bool verify(const std::vector<unsigned char>& message,
            const std::array<unsigned char, 64>& signature,
            const std::array<unsigned char, 32>& public_key) {
    return crypto_sign_verify_detached(signature.data(), message.data(), message.size(), public_key.data()) == 0;
}

void check_mutations(const Fields& original, const std::array<unsigned char, 64>& signature) {
    std::vector<unsigned char> baseline;
    check(motchi::http_v2_proof_qa::build_transcript(original, baseline), "build original signed transcript");
    auto reject = [&](Fields changed, const std::string& field) {
        std::vector<unsigned char> mutated;
        check(motchi::http_v2_proof_qa::build_transcript(changed, mutated), "build transcript with mutated " + field);
        check(!verify(mutated, signature, original.public_key), "original signature rejects mutated " + field);
    };
    auto changed = original; changed.issuer.push_back('x'); reject(changed, "issuer");
    changed = original; changed.audience.push_back('x'); reject(changed, "audience");
    changed = original; changed.operation = changed.operation == "discord" ? "refresh" : "discord"; reject(changed, "operation");
    changed = original; changed.challenge_id[0] ^= 1; reject(changed, "challenge ID");
    changed = original; changed.nonce[0] ^= 1; reject(changed, "nonce");
    changed = original; changed.state[0] ^= 1; reject(changed, "state");
    changed = original; changed.expiry_text.push_back('x'); reject(changed, "expiry");
    changed = original; changed.public_key[0] ^= 1; reject(changed, "public key");
    changed = original; changed.context_hash[0] ^= 1; reject(changed, "context");
}

bool run_goldens(const std::filesystem::path& fixture_path) {
    std::ifstream input(fixture_path, std::ios::binary);
    if (!input) {
        check(false, "open existing HTTP V2 proof goldens");
        return false;
    }
    json fixture;
    try { input >> fixture; } catch (...) {
        check(false, "parse HTTP V2 proof goldens");
        return false;
    }
    check(fixture.contains("golden") && fixture["golden"].size() == 2, "fixture contains both Discord and refresh proof goldens");
    for (const auto& value : fixture.at("golden")) {
        auto fields = golden_fields(value);
        check_context_parity(value, fields);
        std::vector<unsigned char> transcript;
        check(motchi::http_v2_proof_qa::build_transcript(fields, transcript), "build golden " + fields.operation + " transcript");
        check(motchi::http_v2_proof_qa::lowercase_hex(transcript) == value.at("transcript").get<std::string>(),
              "native bytes exactly match " + fields.operation + " golden transcript hex");
        std::array<unsigned char, 64> signature{};
        std::vector<unsigned char> decoded_signature;
        check(motchi::http_v2_proof_qa::decode_base64url_exact(value.at("signature").get<std::string>(),
              signature.size(), decoded_signature), "decode canonical " + fields.operation + " golden signature");
        if (decoded_signature.size() == signature.size()) {
            std::copy(decoded_signature.begin(), decoded_signature.end(), signature.begin());
            check(verify(transcript, signature, fields.public_key), "verify " + fields.operation + " golden signature under its public key");
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3 || sodium_init() < 0) {
        std::cerr << "usage: native_http_v2_proof_qa_test <fixture.json> <existing-build-directory>\n";
        return 2;
    }
    run_goldens(argv[1]);

    const std::filesystem::path build_root = argv[2];
    const auto absolute_build = std::filesystem::absolute(build_root).lexically_normal();
    const bool build_root_valid = build_root.is_absolute() && build_root == build_root.lexically_normal()
        && std::filesystem::is_directory(absolute_build);
    check(build_root_valid, "provided build root is an existing absolute normalized directory");
    std::filesystem::path output_root;
    if (build_root_valid) {
        std::array<unsigned char, 16> random_leaf{};
        randombytes_buf(random_leaf.data(), random_leaf.size());
        std::array<char, 33> random_hex{};
        sodium_bin2hex(random_hex.data(), random_hex.size(), random_leaf.data(), random_leaf.size());
        output_root = absolute_build / ("httpv2-proof-disposable-" + std::string(random_hex.data()));
    }
    const bool output_path_valid = build_root_valid && output_root.parent_path() == absolute_build
        && output_root.is_absolute() && output_root == output_root.lexically_normal()
        && output_root.wstring().size() <= 180;
    check(output_path_valid, "disposable root is an immediate build child within the Store path bound");
    std::error_code ec;
    const bool absent_before_create = output_path_valid && !std::filesystem::exists(output_root, ec) && !ec;
    check(absent_before_create, "runtime-generated disposable output root does not already exist");
    const bool created_by_this_run = absent_before_create && std::filesystem::create_directory(output_root, ec) && !ec;
    check(created_by_this_run, "atomically create fresh disposable output root");
    const bool root_is_safe = output_path_valid && created_by_this_run
        && std::filesystem::is_directory(output_root, ec) && !ec
        && !std::filesystem::is_symlink(output_root, ec) && !ec
        && output_root.parent_path() == absolute_build;
    check(root_is_safe, "new disposable root remains the exact test-owned directory");

    TestRootCleanup root_cleanup(output_root, absolute_build, created_by_this_run);
    std::cout << "disposable test root=" << output_root.string() << '\n';
    std::unique_ptr<Store> store;
    if (root_is_safe) {
        check(Store::open_for_test(output_root, L"http-v2-proof", store) == Status::ok,
              "open explicit disposable DPAPI store");
    }
    if (store) {
        DeviceKey created;
        check(store->create_device_key(created) == Status::ok, "create DPAPI-backed device signing key");
        DeviceKey loaded;
        check(store->load_device_key(loaded) == Status::ok, "load DPAPI-backed device signing key");
        check(created.public_key() == loaded.public_key(), "loaded key matches newly created key");
        for (const std::string operation : {"discord", "refresh"}) {
            Fields fields;
            fields.issuer = "qa.issuer";
            fields.audience = "qa.audience";
            fields.operation = operation;
            fields.expiry_text = "2026-12-07T12:02:00Z";
            randombytes_buf(fields.challenge_id.data(), fields.challenge_id.size());
            randombytes_buf(fields.nonce.data(), fields.nonce.size());
            randombytes_buf(fields.state.data(), fields.state.size());
            fields.public_key = loaded.public_key();
            randombytes_buf(fields.context_hash.data(), fields.context_hash.size());
            std::vector<unsigned char> transcript;
            check(motchi::http_v2_proof_qa::build_transcript(fields, transcript), "build stored-key " + operation + " proof transcript");
            std::array<unsigned char, 64> signature{};
            check(loaded.sign(transcript, signature) == Status::ok, "sign stored-key " + operation + " proof");
            check(verify(transcript, signature, fields.public_key), "verify stored-key " + operation + " proof");
            check_mutations(fields, signature);
        }
    }
    store.reset();
    const bool removed_root = root_cleanup.remove();
    check(removed_root, "remove only the test-owned disposable root after Store destruction");
    std::cout << "disposable root cleanup=" << (removed_root ? "removed" : "failed") << '\n';

    std::vector<unsigned char> decoded;
    check(!motchi::http_v2_proof_qa::decode_base64url_exact("ISEh", 16, decoded), "reject base64url with wrong decoded length");
    check(!motchi::http_v2_proof_qa::decode_base64url_exact("ISEhISEhISEhISEhISEhIQ==", 16, decoded), "reject padded base64url as noncanonical");
    check(!motchi::http_v2_proof_qa::decode_base64url_exact("ISEhISEhISEhISEhISEhI!", 16, decoded), "reject invalid base64url alphabet");
    std::array<unsigned char, 32> invalid_context{};
    check(!motchi::http_v2_proof_qa::derive_operation_context("refresh", "", "bad==", invalid_context),
          "reject padded invalid refresh predecessor");
    check(!motchi::http_v2_proof_qa::derive_operation_context("refresh", "", "ISEh", invalid_context),
          "reject refresh predecessor with wrong decoded length");
    check(!motchi::http_v2_proof_qa::derive_operation_context("other", "verifier", "", invalid_context),
          "reject unsupported operation context derivation");
    Fields oversized;
    oversized.issuer.assign(65536, 'i');
    check(!motchi::http_v2_proof_qa::build_transcript(oversized, decoded), "reject field exceeding u16 length");

    std::cout << (failures == 0 ? "PASS" : "FAIL") << ": HTTP V2 native proof QA failed assertions=" << failures << '\n';
    return failures == 0 ? 0 : 1;
}
