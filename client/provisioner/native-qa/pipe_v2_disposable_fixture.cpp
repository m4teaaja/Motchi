#if !defined(MOTCHI_NATIVE_QA_DISPOSABLE_FIXTURE)
#error This source is restricted to the explicitly enabled native QA fixture target.
#endif

#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include "motchi/startup_pipe_v2.h"

namespace {
using Byte = std::uint8_t;
constexpr std::size_t H = MOTCHI_SP_V2_HEADER_SIZE;
using Frame = std::array<Byte, H>;

template<class T> T get(const Byte* p) { T v{}; std::memcpy(&v, p, sizeof(v)); return v; }
template<class T> void put(Byte* p, T v) { std::memcpy(p, &v, sizeof(v)); }
bool transfer(HANDLE h, std::span<Byte> b, bool write) {
    while (!b.empty()) {
        DWORD n{};
        const auto want = static_cast<DWORD>(b.size());
        const BOOL ok = write ? WriteFile(h, b.data(), want, &n, nullptr) : ReadFile(h, b.data(), want, &n, nullptr);
        if (!ok || !n || n > want) return false;
        b = b.subspan(n);
    }
    return true;
}
bool transferUntil(HANDLE h, std::span<Byte> b, ULONGLONG deadline) {
    while (!b.empty()) {
        DWORD available{};
        if (GetTickCount64() >= deadline || !PeekNamedPipe(h, nullptr, 0, nullptr, &available, nullptr)) return false;
        if (!available) { Sleep(1); continue; }
        DWORD done{};
        const DWORD want = static_cast<DWORD>((std::min)(b.size(), static_cast<std::size_t>(available)));
        if (!ReadFile(h, b.data(), want, &done, nullptr) || !done || done > want) return false;
        b = b.subspan(done);
    }
    return GetTickCount64() < deadline;
}
Frame make(WORD type, DWORD seq, DWORD gen, DWORD length) {
    Frame f{'M','T','S','P',2,0};
    put<WORD>(&f[6], type); put<DWORD>(&f[12], seq); put<DWORD>(&f[16], gen); put<DWORD>(&f[20], length);
    return f;
}
bool sendFrame(HANDLE h, WORD type, DWORD seq, DWORD gen, std::span<const Byte> payload) {
    auto f = make(type, seq, gen, static_cast<DWORD>(payload.size()));
    std::array<Byte, MOTCHI_SP_V2_MAX_PAYLOAD> copy{};
    if (payload.size() > copy.size()) return false;
    if (!payload.empty()) std::memcpy(copy.data(), payload.data(), payload.size());
    return transfer(h, f, true) && (payload.empty() || transfer(h, std::span<Byte>(copy).first(payload.size()), true));
}
// Generation class is checked after the header and before any payload byte is read:
// HELLO and SHUTDOWN carry generation 0, every other frame carries a nonzero generation.
bool generationClassOk(WORD type, DWORD generation) {
    const bool zeroClass = type == MOTCHI_SP_V2_HELLO || type == MOTCHI_SP_V2_SHUTDOWN;
    return zeroClass ? generation == 0 : generation != 0;
}
bool receive(HANDLE h, DWORD expectedSeq, Frame& f, std::array<Byte, MOTCHI_SP_V2_MAX_PAYLOAD>& p, DWORD& n) {
    if (!transfer(h, f, false)) return false;
    n = get<DWORD>(&f[20]);
    if (std::memcmp(f.data(), "MTSP", 4) || f[4] != 2 || f[5] != 0 || f[8] || f[9] || f[10] || f[11] ||
        get<DWORD>(&f[12]) != expectedSeq || n > p.size()) return false;
    if (!generationClassOk(get<WORD>(&f[6]), get<DWORD>(&f[16]))) return false;
    if (n && !transfer(h, std::span<Byte>(p).first(n), false)) return false;
    return true;
}
bool receiveUntil(HANDLE h, DWORD expectedSeq, Frame& f, std::array<Byte, MOTCHI_SP_V2_MAX_PAYLOAD>& p,
                  DWORD& n, ULONGLONG deadline) {
    if (!transferUntil(h, f, deadline)) return false;
    n = get<DWORD>(&f[20]);
    if (std::memcmp(f.data(), "MTSP", 4) || f[4] != 2 || f[5] != 0 || f[8] || f[9] || f[10] || f[11] ||
        get<DWORD>(&f[12]) != expectedSeq || n > p.size()) return false;
    if (!generationClassOk(get<WORD>(&f[6]), get<DWORD>(&f[16]))) return false;
    return !n || transferUntil(h, std::span<Byte>(p).first(n), deadline);
}
bool pair(HANDLE in, HANDLE out) {
    std::array<Byte, 60> c{};
    if (!transfer(in, c, false)) return false;
    const auto start = get<ULONGLONG>(&c[8]), deadline = get<ULONGLONG>(&c[16]);
    if (std::memcmp(c.data(), "MTSC", 4) || get<WORD>(&c[4]) != 1 || get<WORD>(&c[6]) != 60 ||
        !start || deadline <= start || deadline - start > 120000 || GetTickCount64() < start || GetTickCount64() >= deadline ||
        !get<ULONGLONG>(&c[24]) || !get<DWORD>(&c[32]) || get<DWORD>(&c[36]) != 1 ||
        !get<ULONGLONG>(&c[40]) || !get<ULONGLONG>(&c[48]) || get<DWORD>(&c[56])) return false;
    std::array<Byte, 68> ack{}; std::memcpy(ack.data(), c.data(), c.size());
    std::memcpy(ack.data(), "MTHA", 4); put<WORD>(&ack[6], 68); put<DWORD>(&ack[56], GetCurrentProcessId());
    const bool ok = transfer(out, ack, true); SecureZeroMemory(c.data(), c.size()); SecureZeroMemory(ack.data(), ack.size());
    return ok;
}
bool is(const Frame& f, WORD type, DWORD gen, DWORD len) {
    return get<WORD>(&f[6]) == type && get<DWORD>(&f[16]) == gen && get<DWORD>(&f[20]) == len;
}
bool lifecycle(HANDLE in, HANDLE out, std::string_view scenario) {
    bool backendStopped = false;
    unsigned backendStopCount = 0;
    const auto stopOnce = [&] { if (!backendStopped) { backendStopped = true; ++backendStopCount; } };
    Frame f{}; std::array<Byte, MOTCHI_SP_V2_MAX_PAYLOAD> p{}; DWORD n{};
    if (!pair(in, out) || !receive(in, 1, f, p, n) || !is(f, MOTCHI_SP_V2_HELLO, 0, 4) || get<DWORD>(p.data()) != 0) return false;
    const std::array<Byte,8> caps{};
    if (!sendFrame(out, 0x8001, 1, 0, caps)) return false;
    if (!receive(in, 2, f, p, n) || !is(f, 7, 1, 4) || (p[0] != 1 && p[0] != 2) || p[1] > 1 || (p[0] == 2 && p[1]) || p[2] || p[3]) return false;
    // Result mode 2 (browser flow completed) answers auth mode 1; mode 1 (existing session) answers auth mode 2.
    const std::array<Byte,5> grants{static_cast<Byte>(p[0] == 1 ? 2 : 1),3,1,2,3};
    if (!sendFrame(out, 0x8008, 2, 1, grants)) return false;
    if (!receive(in, 3, f, p, n)) return false;
    if (is(f, 6, 0, 0)) { stopOnce(); return backendStopCount == 1; }
    if (!is(f, 3, 2, 4) || p[0] < 1 || p[0] > 3 || p[1] || p[2] || p[3]) return false;
    if (scenario == "failure") {
        // Golden unavailable-602 payload: code 602, retryable 1, stage 2, zero fill. Exact bytes are checked by the Python side.
        const std::array<Byte,24> error{0x5a,0x02,1,2};
        if (!sendFrame(out, 0x8005, 3, 2, error)) return false;
        stopOnce();
    } else {
        const std::array<Byte,4> verifyMetadata{4,0,0,0}, download{5,0,0,0}, verifyArtifact{6,0,0,0};
        const std::array<Byte,24> progress{5,0,0,0,0,0,0,0,0xc7,0,0,0,0,0,0,0,0xc8,0,0,0,0,0,0,0};
        // Download progress is stage-local, so it precedes the VERIFY_ARTIFACT state and the offer.
        if (!sendFrame(out, 0x8002, 3, 2, verifyMetadata) || !sendFrame(out, 0x8002, 4, 2, download) ||
            !sendFrame(out, 0x8004, 5, 2, progress) || !sendFrame(out, 0x8002, 6, 2, verifyArtifact)) return false;
        if (scenario == "cancel") {
            const auto deadline = GetTickCount64() + 2000;
            if (!receiveUntil(in, 4, f, p, n, deadline) || !is(f, 4, 2, 0)) return false;
            // Cleanup is observable before the ACK: the stop must be counted here, before CANCELLED is written.
            stopOnce();
            if (backendStopCount != 1 || GetTickCount64() >= deadline || !sendFrame(out, 0x8007, 7, 2, {})) return false;
        } else {
            constexpr char offerHex[] = "0100000002000000c800000000000000232323232323232323232323232323232323232323232323232323232323232345454545454545454545454545454545881300000000000080451d2ea2010000ec130000000000006400000000000000";
            std::array<Byte,96> offer{};
            for (std::size_t i=0;i<offer.size();++i) { unsigned v{}; if (sscanf_s(offerHex+i*2,"%2x",&v)!=1) return false; offer[i]=static_cast<Byte>(v); }
            // The offer's signed monotonic deadline is 5100 ms of system uptime. The golden match proves wire bytes only;
            // it does not show that the offer is still live when the launch is consumed.
            if (!sendFrame(out, 0x8006, 7, 2, offer)) return false;
            // CONSUME_READY (sequence 4) must bind the single offer before READY_CONSUMED (0x8009, sequence 8) is written.
            if (!receive(in, 4, f, p, n) || !is(f, MOTCHI_SP_V2_CONSUME_READY, 2, 16) ||
                std::memcmp(p.data(), offer.data() + MOTCHI_SP_V2_OFFER_OFFSET_NONCE, 16) != 0) return false;
            if (!sendFrame(out, 0x8009, 8, 2, std::span<const Byte>(p.data(), 16))) return false;
            // The success trace reports a failed launch (2); a started outcome needs Runtime V1 readiness, which this fixture lacks.
            if (!receive(in, 5, f, p, n) || !is(f, 5, 2, 4) || (p[0] != 2 && p[0] != 3)) return false;
            stopOnce();
        }
    }
    if (!receive(in, scenario == "cancel" ? 5 : scenario == "failure" ? 4 : 6, f, p, n)) return false;
    if (!is(f, 6, 0, 0)) return false;
    stopOnce();
    return backendStopped && backendStopCount == 1;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string_view scenario(argv[1]);
    if (scenario != "success" && scenario != "failure" && scenario != "cancel") return 2;
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE), out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetFileType(in) != FILE_TYPE_PIPE || GetFileType(out) != FILE_TYPE_PIPE) return 1;
    return lifecycle(in, out, scenario) ? 0 : 1;
}
