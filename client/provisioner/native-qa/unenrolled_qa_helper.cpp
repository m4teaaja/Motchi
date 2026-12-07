// Standalone QA endpoint for an unenrolled host. It has no enrollment or staging backend.
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <sodium.h>
#include <nlohmann/json.hpp>
#include "motchi/startup_pipe_v2.h"
#include "pipe_v2_lifecycle.hpp"
#include "synthetic_verifier.hpp"

namespace {
using Byte = std::uint8_t;
struct SecretKeyWiper {
    std::array<Byte,crypto_sign_SECRETKEYBYTES>& bytes;
    ~SecretKeyWiper() { sodium_memzero(bytes.data(), bytes.size()); }
};

template<class T>
T little(const Byte* bytes) {
    T value{};
    std::memcpy(&value, bytes, sizeof(value)); // Windows x64 is little endian.
    return value;
}

bool transfer(HANDLE pipe, std::span<Byte> bytes, bool writing) {
    while (!bytes.empty()) {
        DWORD done{};
        const DWORD size = static_cast<DWORD>(bytes.size());
        const BOOL ok = writing ? WriteFile(pipe, bytes.data(), size, &done, nullptr)
                                : ReadFile(pipe, bytes.data(), size, &done, nullptr);
        if (!ok || done == 0 || done > size) return false;
        bytes = bytes.subspan(done);
    }
    return true;
}

enum class ReadResult { complete, expired, failed };

ReadResult readBefore(HANDLE pipe, std::span<Byte> bytes, std::uint64_t deadlineMs) {
    while (!bytes.empty()) {
        if (GetTickCount64() >= deadlineMs) return ReadResult::expired;
        DWORD available{};
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) return ReadResult::failed;
        if (available == 0) {
            Sleep(2);
            continue;
        }
        if (GetTickCount64() >= deadlineMs) return ReadResult::expired;
        const DWORD wanted = static_cast<DWORD>(std::min<std::size_t>(bytes.size(), available));
        DWORD done{};
        if (!ReadFile(pipe, bytes.data(), wanted, &done, nullptr) || done == 0 || done > wanted)
            return ReadResult::failed;
        bytes = bytes.subspan(done);
    }
    return GetTickCount64() < deadlineMs ? ReadResult::complete : ReadResult::expired;
}

using Header = std::array<Byte, MOTCHI_SP_V2_HEADER_SIZE>;
Header header(std::uint16_t type, Byte sequence, Byte generation, Byte size) {
    return {'M','T','S','P', MOTCHI_SP_V2_MAJOR, MOTCHI_SP_V2_MINOR,
            static_cast<Byte>(type), static_cast<Byte>(type >> 8), 0,0,0,0,
            sequence,0,0,0, generation,0,0,0, size,0,0,0};
}

bool pair(HANDLE in, HANDLE out, std::uint64_t& expiresAtMs) {
    std::array<Byte,68> ack{};
    const auto pairingDeadline = GetTickCount64() + 120000;
    if (readBefore(in, std::span(ack).first<60>(), pairingDeadline) != ReadResult::complete) return false;
    const auto start = little<ULONGLONG>(&ack[8]);
    const auto deadline = little<ULONGLONG>(&ack[16]);
    const auto now = GetTickCount64();
    if (std::memcmp(ack.data(), "MTSC", 4) || little<WORD>(&ack[4]) != 1 ||
        little<WORD>(&ack[6]) != 60 || !start || deadline <= start ||
        deadline-start > 120000 || now < start || now >= deadline ||
        !little<ULONGLONG>(&ack[24]) || !little<DWORD>(&ack[32]) ||
        little<DWORD>(&ack[36]) != 1 || little<DWORD>(&ack[56]) ||
        std::all_of(ack.begin()+40, ack.begin()+56, [](Byte b){return b == 0;})) return false;
    expiresAtMs = deadline;
    std::memcpy(ack.data(), "MTHA", 4);
    ack[6] = static_cast<Byte>(ack.size());
    const DWORD pid = GetCurrentProcessId();
    std::memcpy(&ack[56], &pid, sizeof(pid));
    const bool sent = transfer(out, ack, true);
    SecureZeroMemory(ack.data(), ack.size());
    return sent;
}

class PipeRequestBackend final : public motchi::provisioner::qa::PipeV2Backend {
public:
    PipeRequestBackend(HANDLE input, HANDLE output, std::uint64_t deadlineMs)
        : input_(input), output_(output), deadlineMs_(deadlineMs) {}

    bool cleanup() override {
        retired_ = true;
        SecureZeroMemory(payload_.data(), payload_.size());
        if (input_ != INVALID_HANDLE_VALUE && CloseHandle(input_)) input_ = INVALID_HANDLE_VALUE;
        if (output_ != INVALID_HANDLE_VALUE && CloseHandle(output_)) output_ = INVALID_HANDLE_VALUE;
        return input_ == INVALID_HANDLE_VALUE && output_ == INVALID_HANDLE_VALUE;
    }

    bool readPayload() override {
        if (retired_) return false;
        lastRead_ = readBefore(input_, payload_, deadlineMs_);
        return lastRead_ == ReadResult::complete;
    }

    const std::array<Byte,4>& payload() const noexcept { return payload_; }
    bool payloadExpired() const noexcept { return lastRead_ == ReadResult::expired; }

private:
    HANDLE input_;
    HANDLE output_;
    std::uint64_t deadlineMs_;
    std::array<Byte,4> payload_{};
    ReadResult lastRead_{ReadResult::failed};
    bool retired_{};
};

enum class ServeResult : int { success = 0, protocol_error = 1, expired = 5, payload_expired = 6 };

ServeResult serve(HANDLE in, HANDLE out) {
    Header frame{};
    std::uint64_t expiresAtMs{};
    if (!pair(in,out,expiresAtMs)) return ServeResult::protocol_error;
    PipeRequestBackend backend(in, out, expiresAtMs);
    using namespace motchi::provisioner::qa;
    PipeV2Lifecycle lifecycle([] { return static_cast<std::int64_t>(GetTickCount64()); }, backend);
    std::array<Byte,4> helloPayload{};
    if (lifecycle.begin(1) != LifecycleResult::accepted) return ServeResult::protocol_error;
    const auto cancelOnExit = [&](ServeResult result) {
        return lifecycle.cancel(1) == LifecycleResult::accepted ? result : ServeResult::protocol_error;
    };
    const auto helloRead = readBefore(in, frame, expiresAtMs);
    if (helloRead != ReadResult::complete) return cancelOnExit(helloRead == ReadResult::expired
        ? ServeResult::expired : ServeResult::protocol_error);
    if (frame != header(MOTCHI_SP_V2_HELLO,1,0,4)) return cancelOnExit(ServeResult::protocol_error);
    const auto helloPayloadRead = readBefore(in, helloPayload, expiresAtMs);
    if (helloPayloadRead != ReadResult::complete) return cancelOnExit(helloPayloadRead == ReadResult::expired
        ? ServeResult::expired : ServeResult::protocol_error);
    if (helloPayload != std::array<Byte,4>{}) return cancelOnExit(ServeResult::protocol_error);
    const auto offerResult = lifecycle.offer(1, static_cast<std::int64_t>(expiresAtMs));
    if (offerResult != LifecycleResult::accepted) return offerResult == LifecycleResult::expired
        ? ServeResult::expired : ServeResult::protocol_error;
    frame = header(MOTCHI_SP_V2_HELLO_ACK,1,0,8);
    std::array<Byte,8> caps{};
    if (!transfer(out,frame,true) || !transfer(out,caps,true)) return cancelOnExit(ServeResult::protocol_error);
    const auto requestRead = readBefore(in, frame, expiresAtMs);
    if (requestRead != ReadResult::complete) return cancelOnExit(requestRead == ReadResult::expired
        ? ServeResult::expired : ServeResult::protocol_error);
    if (frame == header(MOTCHI_SP_V2_SHUTDOWN,2,0,0))
        return lifecycle.cancel(1) == LifecycleResult::accepted ? ServeResult::success : ServeResult::protocol_error;
    if (frame != header(MOTCHI_SP_V2_DEVICE_AUTH,2,1,4)) return cancelOnExit(ServeResult::protocol_error);
    const auto consumeResult = lifecycle.consume(1);
    if (consumeResult != LifecycleResult::accepted) {
        if (backend.payloadExpired()) return ServeResult::payload_expired;
        if (consumeResult == LifecycleResult::expired) return ServeResult::expired;
        return ServeResult::protocol_error;
    }
    const auto& payload = backend.payload();
    if ((payload[0] != 1 && payload[0] != 2) || payload[1] > 1 ||
        (payload[0] == 2 && payload[1]) || payload[2] || payload[3]) return ServeResult::protocol_error;
    frame = header(MOTCHI_SP_V2_ERROR,2,1,MOTCHI_SP_V2_PAYLOAD_ERROR);
    constexpr WORD unavailable = 602;
    std::array<Byte,MOTCHI_SP_V2_PAYLOAD_ERROR> error{static_cast<Byte>(unavailable & 255),
        static_cast<Byte>(unavailable >> 8),1,2};
    return transfer(out,frame,true) && transfer(out,error,true) ? ServeResult::success : ServeResult::protocol_error;
}

bool syntheticVerifierSelfTest() {
    using motchi::provisioner::qa::verifySyntheticTarget;
    constexpr std::array<Byte,32> seed{
        0x4d,0x6f,0x74,0x63,0x68,0x69,0x20,0x53,0x30,0x36,0x20,0x51,0x41,0x20,0x73,0x65,
        0x65,0x64,0x20,0x6f,0x6e,0x6c,0x79,0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07};
    constexpr std::array<Byte,21> payload{
        's','y','n','t','h','e','t','i','c',' ','M','o','t','c','h','i',' ','t','a','r','g'};
    std::array<Byte,crypto_sign_PUBLICKEYBYTES> publicKey{};
    std::array<Byte,crypto_sign_SECRETKEYBYTES> secretKey{};
    const SecretKeyWiper wipe{secretKey};
    if (sodium_init() < 0 || std::string_view(sodium_version_string()) != "1.0.22"
        || crypto_sign_seed_keypair(publicKey.data(), secretKey.data(), seed.data()) != 0) return false;
    std::array<Byte,crypto_hash_sha256_BYTES> digest{};
    if (crypto_hash_sha256(digest.data(), payload.data(), payload.size()) != 0) return false;
    std::array<char,crypto_hash_sha256_BYTES * 2 + 1> digestText{};
    sodium_bin2hex(digestText.data(), digestText.size(), digest.data(), digest.size());
    const std::string statement = std::string("motchi-native-qa-target-v1\n")
        + digestText.data() + "\n" + std::to_string(payload.size()) + "\n";
    std::array<Byte,crypto_sign_BYTES> signature{};
    unsigned long long signatureLength = 0;
    if (crypto_sign_detached(signature.data(), &signatureLength,
            reinterpret_cast<const Byte*>(statement.data()), statement.size(), secretKey.data()) != 0
        || signatureLength != signature.size()) return false;
    std::array<char,crypto_sign_BYTES * 2> encoded{};
    sodium_bin2base64(encoded.data(), encoded.size(), signature.data(), signature.size(),
        sodium_base64_VARIANT_ORIGINAL);
    const auto descriptor = nlohmann::json{{"schema","motchi-native-qa-target-v1"},
        {"target",{{"sha256",digestText.data()},{"length",payload.size()}}},
        {"signature",{{"method","ed25519"},{"value",encoded.data()}}}}.dump();
    auto mutated = payload;
    mutated[0] ^= 0x01;
    const bool positive = verifySyntheticTarget(descriptor, payload, publicKey);
    const bool rejectedMutation = !verifySyntheticTarget(descriptor, mutated, publicKey);
    return positive && rejectedMutation;
}

class SelfTestBackend final : public motchi::provisioner::qa::PipeV2Backend {
public:
    bool cleanup() override {
        ++cleanupCalls;
        return true;
    }
    bool readPayload() override {
        ++readCalls;
        return true;
    }

    unsigned cleanupCalls{};
    unsigned readCalls{};
};

bool pipeV2LifecycleSelfTest() {
    using namespace motchi::provisioner::qa;
    std::int64_t now = 100;
    SelfTestBackend consumeBackend;
    PipeV2Lifecycle consume([&] { return now; }, consumeBackend);
    if (consume.begin(1) != LifecycleResult::accepted ||
        consume.offer(1, 200) != LifecycleResult::accepted ||
        consume.consume(1) != LifecycleResult::accepted ||
        consume.state() != LifecycleState::consumed || consumeBackend.readCalls != 1 ||
        consumeBackend.cleanupCalls != 0) return false;

    SelfTestBackend expiredBackend;
    PipeV2Lifecycle expired([&] { return now; }, expiredBackend);
    if (expired.begin(2) != LifecycleResult::accepted ||
        expired.offer(2, now) != LifecycleResult::expired ||
        expired.offer(2, now + 100) != LifecycleResult::wrong_state ||
        expired.state() != LifecycleState::failed || expiredBackend.readCalls != 0 ||
        expiredBackend.cleanupCalls != 1) return false;

    SelfTestBackend cancelBackend;
    PipeV2Lifecycle cancel([&] { return now; }, cancelBackend);
    return cancel.begin(3) == LifecycleResult::accepted &&
        cancel.cancel(3) == LifecycleResult::accepted &&
        cancel.state() == LifecycleState::cancelled && cancelBackend.cleanupCalls == 1 &&
        cancelBackend.readCalls == 0;
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--synthetic-verifier-self-test")
        return syntheticVerifierSelfTest() ? 0 : 3;
    if (argc == 2 && std::string_view(argv[1]) == "--pipe-v2-lifecycle-self-test")
        return pipeV2LifecycleSelfTest() ? 0 : 4;
    if (argc != 1) return 2;
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetFileType(in) != FILE_TYPE_PIPE || GetFileType(out) != FILE_TYPE_PIPE) return 1;
    return static_cast<int>(serve(in,out));
}
