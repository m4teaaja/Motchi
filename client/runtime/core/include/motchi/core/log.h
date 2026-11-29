// Provenance: reference A native/src/core/log.h (SHA-256 73f6c52b44bc57e630710548ec34382fcf48eb6fc622158ece007bdb3da807bb)
// and log.cpp (SHA-256 73f76eecbd40c0b8e13aba39e9b644d3bbbf987b72c380922d9c17222676323a), adapted (S02, steward grant LD-07):
// the process-global file logger became an instance-owned, bounded, redacting diagnostic sink whose
// records map onto Runtime V1 motchi_rt_diagnostic. Kept from A: the level set, quiet production (debug and
// info only with diagnostics opted in), the 16-slot rate limiter and the per-session size cap. Removed: the
// log file, its directory handling and every Windows dependency. Portable C++20.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>

#include "motchi/runtime_v1.h"

namespace motchi::log {

// Notice: a status line that is always written and is not a problem (lifecycle milestones).
enum class Level : uint8_t { Debug, Info, Warn, Error, Notice };

// Runtime V1 severity of a level: Debug, Info and Notice are INFO, Warn is WARNING, Error is ERROR.
[[nodiscard]] uint32_t severityOf(Level level) noexcept;
[[nodiscard]] std::string_view levelName(Level level) noexcept;

constexpr size_t kMaxContextBytes = MOTCHI_RT_MAX_DIAGNOSTIC_CONTEXT_BYTES;

struct SanitizeResult {
    size_t size = 0;         // bytes written to the output buffer
    bool redacted = false;   // a credential marker was found: the whole context was replaced
    bool truncated = false;  // input was longer than the bound
    bool replaced = false;   // invalid UTF-8 or control characters were replaced
    bool pathMasked = false; // a path-like token was replaced with "<path>"
};

// Makes `in` safe for a diagnostic context: valid UTF-8 without control characters, at most
// kMaxContextBytes, no absolute or UNC path tokens, and no text at all when it contains a credential marker
// (password, token, secret, credential, bearer, apikey, authorization, cookie, session key). Never allocates.
SanitizeResult sanitize(std::string_view in, char (&out)[kMaxContextBytes]) noexcept;

// Bounded, allocation-free builder for diagnostic context text ("CreateSwapChain hr=0x887A0005 1920x1080").
class Context {
public:
    Context& text(std::string_view s) noexcept;
    Context& number(uint64_t v) noexcept;
    Context& signedNumber(int64_t v) noexcept;
    Context& hex(uint64_t v, int digits = 8) noexcept;  // "0x" + zero-padded upper-case hex
    Context& fixed(double v, int decimals) noexcept;
    [[nodiscard]] std::string_view view() const noexcept { return {buf_.data(), size_}; }
    [[nodiscard]] bool truncated() const noexcept { return truncated_; }

private:
    void append(const char* s, size_t n) noexcept;
    std::array<char, kMaxContextBytes> buf_{};
    size_t size_ = 0;
    bool truncated_ = false;
};

struct Record {
    uint64_t sequence = 0;            // 1-based, per sink
    uint64_t timeNs = 0;              // steady clock, nanoseconds since the sink was created
    uint64_t instanceGeneration = 0;  // Runtime V1 instance generation in force (0 before initialize)
    motchi_rt_status code = MOTCHI_RT_OK;
    uint32_t stage = 0;  // MOTCHI_RT_STAGE_*
    Level level = Level::Info;
    bool redacted = false;
    bool truncated = false;
    uint16_t contextSize = 0;
    std::array<char, kMaxContextBytes> context{};
    [[nodiscard]] std::string_view contextView() const noexcept { return {context.data(), contextSize}; }
};

struct Counters {
    uint64_t written = 0;      // records accepted (ring and forwarder)
    uint64_t suppressed = 0;   // debug/info lines dropped because diagnostics are off
    uint64_t rateLimited = 0;  // lines dropped by shouldLog/warnEvery
    uint64_t redacted = 0;
    uint64_t truncated = 0;
    uint64_t forwarded = 0;    // records handed to the host sink
    uint64_t capped = 0;       // records not forwarded because the size cap was reached
};

struct Options {
    bool diagnostics = false;                 // opt-in for debug and info records (A: quiet production)
    motchi_rt_diagnostic_fn forward = nullptr;  // optional host sink (Runtime V1 diagnostic callback)
    void* forwardContext = nullptr;
    uint64_t maxForwardBytes = uint64_t{1} << 20;  // A: 1 MiB per session, then one cap notice
};

// Instance-owned diagnostic sink. Thread-safe; every call is bounded and never allocates. The forwarder is
// called synchronously on the writing thread, outside the internal lock, with a record that is valid only
// for the duration of the call (Runtime V1: the host copies what it keeps).
class Log {
public:
    static constexpr size_t kRingSize = 64;
    static constexpr size_t kRateSlots = 16;

    explicit Log(Options options = {}) noexcept;
    Log(const Log&) = delete;
    Log& operator=(const Log&) = delete;

    void setInstanceGeneration(uint64_t generation) noexcept;
    [[nodiscard]] bool diagnostics() const noexcept { return options_.diagnostics; }

    void write(Level level, uint32_t stage, motchi_rt_status code, std::string_view context) noexcept;
    void debug(uint32_t stage, std::string_view context) noexcept { write(Level::Debug, stage, MOTCHI_RT_OK, context); }
    void info(uint32_t stage, std::string_view context) noexcept { write(Level::Info, stage, MOTCHI_RT_OK, context); }
    void notice(uint32_t stage, std::string_view context) noexcept { write(Level::Notice, stage, MOTCHI_RT_OK, context); }
    void warn(uint32_t stage, motchi_rt_status code, std::string_view context) noexcept {
        write(Level::Warn, stage, code, context);
    }
    void error(uint32_t stage, motchi_rt_status code, std::string_view context) noexcept {
        write(Level::Error, stage, code, context);
    }

    // True at most once per `seconds` for `key` (A semantics: a fixed 16-slot table, oldest slot reused).
    [[nodiscard]] bool shouldLog(std::string_view key, double seconds) noexcept;
    void warnEvery(std::string_view key, double seconds, uint32_t stage, motchi_rt_status code,
                   std::string_view context) noexcept;

    // Copies up to `max` of the most recent records, oldest first. Returns the number copied.
    size_t recent(Record* out, size_t max) const noexcept;
    [[nodiscard]] Counters counters() const noexcept;

private:
    struct RateSlot {
        uint64_t key = 0;
        uint64_t atMs = 0;
        bool used = false;
    };
    [[nodiscard]] uint64_t nowNs() const noexcept;

    Options options_;
    uint64_t epochNs_ = 0;
    mutable std::mutex mutex_;
    std::array<Record, kRingSize> ring_{};
    size_t ringHead_ = 0;
    size_t ringCount_ = 0;
    std::array<RateSlot, kRateSlots> rates_{};
    uint64_t sequence_ = 0;
    uint64_t generation_ = 0;
    uint64_t forwardedBytes_ = 0;
    bool capNoticeSent_ = false;
    Counters counters_{};
};

}  // namespace motchi::log
