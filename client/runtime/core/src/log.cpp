// Provenance: reference A native/src/core/log.cpp (SHA-256 73f76eecbd40c0b8e13aba39e9b644d3bbbf987b72c380922d9c17222676323a),
// adapted (S02): see motchi/core/log.h. The FNV-1a rate-limit key hash and the 16-slot table are A's; the
// sanitizer, ring and forwarder are new.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/core/log.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>

#include "motchi/core/utf8.h"

namespace motchi::log {
namespace {

constexpr size_t kScratchBytes = 4 * kMaxContextBytes;  // input considered before truncation

constexpr std::string_view kCredentialMarkers[] = {
    "password", "passwd",      "token",       "secret",     "credential", "bearer",
    "apikey",   "api_key",     "api-key",     "authorization", "cookie", "sessionkey",
    "session_key", "privatekey", "private_key",
};

constexpr std::string_view kRedacted = "[redacted]";
constexpr std::string_view kPathMask = "<path>";

uint64_t steadyNs() noexcept {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

uint64_t hashKey(std::string_view text) noexcept {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : text) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

char lowerAscii(char c) noexcept { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool containsMarker(std::string_view s) noexcept {
    for (std::string_view m : kCredentialMarkers) {
        if (m.size() > s.size()) continue;
        for (size_t i = 0; i + m.size() <= s.size(); ++i) {
            size_t k = 0;
            while (k < m.size() && lowerAscii(s[i + k]) == m[k]) ++k;
            if (k == m.size()) return true;
        }
    }
    return false;
}

bool isDelimiter(char c) noexcept {
    return c == ' ' || c == '"' || c == '\'' || c == '(' || c == ')' || c == ',' || c == ';' || c == '=' ||
           c == '[' || c == ']' || c == '<' || c == '>';
}

bool isAlpha(char c) noexcept { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

bool pathLike(std::string_view t) noexcept {
    if (t.size() >= 3 && isAlpha(t[0]) && t[1] == ':' && (t[2] == '\\' || t[2] == '/')) return true;
    if (t.size() >= 2 && ((t[0] == '\\' && t[1] == '\\') || (t[0] == '/' && t[1] == '/'))) return true;
    if (t.find('\\') != std::string_view::npos) return true;
    if (t.size() >= 2 && t[0] == '~' && t[1] == '/') return true;
    if (!t.empty() && t[0] == '/' && t.find('/', 1) != std::string_view::npos) return true;
    return false;
}

size_t sequenceLength(unsigned char lead) noexcept {
    if (lead < 0x80) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    return 4;
}

// Appends whole code points of `s` to out[0, kMaxContextBytes); returns false once the bound was hit.
bool appendBounded(char (&out)[kMaxContextBytes], size_t& n, std::string_view s) noexcept {
    for (size_t i = 0; i < s.size();) {
        const size_t len = std::min(sequenceLength(static_cast<unsigned char>(s[i])), s.size() - i);
        if (n + len > kMaxContextBytes) return false;
        std::memcpy(out + n, s.data() + i, len);
        n += len;
        i += len;
    }
    return true;
}

}  // namespace

uint32_t severityOf(Level level) noexcept {
    switch (level) {
        case Level::Warn: return MOTCHI_RT_SEVERITY_WARNING;
        case Level::Error: return MOTCHI_RT_SEVERITY_ERROR;
        case Level::Debug:
        case Level::Info:
        case Level::Notice: return MOTCHI_RT_SEVERITY_INFO;
    }
    return MOTCHI_RT_SEVERITY_ERROR;
}

std::string_view levelName(Level level) noexcept {
    switch (level) {
        case Level::Debug: return "DEBUG";
        case Level::Info: return "INFO";
        case Level::Warn: return "WARN";
        case Level::Error: return "ERROR";
        case Level::Notice: return "NOTE";
    }
    return "?";
}

SanitizeResult sanitize(std::string_view in, char (&out)[kMaxContextBytes]) noexcept {
    SanitizeResult r;
    // 1. Valid UTF-8 only; control characters become spaces.
    char scratch[kScratchBytes];
    size_t n = 0;
    size_t i = 0;
    while (i < in.size()) {
        const size_t before = i;
        const uint32_t cp = utf::next(in, i);
        if (i == before) ++i;  // defensive: never loop on a decoder that did not advance
        char enc[4];
        size_t len = 0;
        const bool invalid = cp == utf::kReplacement && !(i - before == 3 &&
                                                         static_cast<unsigned char>(in[before]) == 0xEF &&
                                                         static_cast<unsigned char>(in[before + 1]) == 0xBF &&
                                                         static_cast<unsigned char>(in[before + 2]) == 0xBD);
        if (invalid) {
            enc[len++] = '?';
            r.replaced = true;
        } else if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0)) {
            enc[len++] = ' ';
            r.replaced = true;
        } else if (cp < 0x80) {
            enc[len++] = static_cast<char>(cp);
        } else if (cp < 0x800) {
            enc[len++] = static_cast<char>(0xC0 | (cp >> 6));
            enc[len++] = static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            enc[len++] = static_cast<char>(0xE0 | (cp >> 12));
            enc[len++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            enc[len++] = static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            enc[len++] = static_cast<char>(0xF0 | (cp >> 18));
            enc[len++] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            enc[len++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            enc[len++] = static_cast<char>(0x80 | (cp & 0x3F));
        }
        if (n + len > sizeof scratch) {
            r.truncated = true;
            break;
        }
        std::memcpy(scratch + n, enc, len);
        n += len;
    }
    const std::string_view clean(scratch, n);

    // 2. Credential markers: drop the whole text, not only the matching word.
    if (containsMarker(clean)) {
        std::memcpy(out, kRedacted.data(), kRedacted.size());
        r.size = kRedacted.size();
        r.redacted = true;
        return r;
    }

    // 3. Mask path-like tokens, then bound to kMaxContextBytes on a code point boundary.
    size_t o = 0;
    size_t p = 0;
    bool full = false;
    while (p < clean.size() && !full) {
        if (isDelimiter(clean[p])) {
            full = !appendBounded(out, o, clean.substr(p, 1));
            ++p;
            continue;
        }
        size_t e = p;
        while (e < clean.size() && !isDelimiter(clean[e])) ++e;
        const std::string_view token = clean.substr(p, e - p);
        if (pathLike(token)) {
            r.pathMasked = true;
            full = !appendBounded(out, o, kPathMask);
        } else {
            full = !appendBounded(out, o, token);
        }
        p = e;
    }
    if (full) r.truncated = true;
    r.size = o;
    return r;
}

// ------------------------------------------------------------------------------------------ Context

void Context::append(const char* s, size_t n) noexcept {
    const size_t room = buf_.size() - size_;
    if (n > room) {
        n = room;
        truncated_ = true;
    }
    std::memcpy(buf_.data() + size_, s, n);
    size_ += n;
}

Context& Context::text(std::string_view s) noexcept {
    append(s.data(), s.size());
    return *this;
}

Context& Context::number(uint64_t v) noexcept {
    char tmp[24];
    const auto res = std::to_chars(tmp, tmp + sizeof tmp, v);
    append(tmp, static_cast<size_t>(res.ptr - tmp));
    return *this;
}

Context& Context::signedNumber(int64_t v) noexcept {
    char tmp[24];
    const auto res = std::to_chars(tmp, tmp + sizeof tmp, v);
    append(tmp, static_cast<size_t>(res.ptr - tmp));
    return *this;
}

Context& Context::hex(uint64_t v, int digits) noexcept {
    static constexpr char kDigits[] = "0123456789ABCDEF";
    char tmp[2 + 16];
    tmp[0] = '0';
    tmp[1] = 'x';
    const int d = std::clamp(digits, 1, 16);
    for (int k = 0; k < d; ++k) tmp[2 + d - 1 - k] = kDigits[(v >> (4 * k)) & 0xF];
    append(tmp, static_cast<size_t>(2 + d));
    return *this;
}

Context& Context::fixed(double v, int decimals) noexcept {
    char tmp[64];
    const auto res = std::to_chars(tmp, tmp + sizeof tmp, v, std::chars_format::fixed, std::clamp(decimals, 0, 9));
    if (res.ec == std::errc{}) append(tmp, static_cast<size_t>(res.ptr - tmp));
    else text("?");
    return *this;
}

// ------------------------------------------------------------------------------------------ Log

Log::Log(Options options) noexcept : options_(options), epochNs_(steadyNs()) {}

uint64_t Log::nowNs() const noexcept {
    const uint64_t t = steadyNs();
    return t >= epochNs_ ? t - epochNs_ : 0;
}

void Log::setInstanceGeneration(uint64_t generation) noexcept {
    std::lock_guard lock(mutex_);
    generation_ = generation;
}

void Log::write(Level level, uint32_t stage, motchi_rt_status code, std::string_view context) noexcept {
    if ((level == Level::Debug || level == Level::Info) && !options_.diagnostics) {
        std::lock_guard lock(mutex_);
        ++counters_.suppressed;
        return;
    }
    Record rec;
    char clean[kMaxContextBytes];
    const SanitizeResult s = sanitize(context, clean);
    std::memcpy(rec.context.data(), clean, s.size);
    rec.contextSize = static_cast<uint16_t>(s.size);
    rec.redacted = s.redacted;
    rec.truncated = s.truncated;
    rec.level = level;
    rec.stage = stage;
    rec.code = code;
    rec.timeNs = nowNs();

    bool forward = false;
    bool sendCapNotice = false;
    {
        std::lock_guard lock(mutex_);
        rec.sequence = ++sequence_;
        rec.instanceGeneration = generation_;
        ring_[ringHead_] = rec;
        ringHead_ = (ringHead_ + 1) % kRingSize;
        ringCount_ = std::min(ringCount_ + 1, kRingSize);
        ++counters_.written;
        if (s.redacted) ++counters_.redacted;
        if (s.truncated) ++counters_.truncated;
        if (options_.forward) {
            const uint64_t bytes = MOTCHI_RT_DIAGNOSTIC_SIZE_V1_0 + s.size;
            if (forwardedBytes_ + bytes <= options_.maxForwardBytes) {
                forwardedBytes_ += bytes;
                forward = true;
                ++counters_.forwarded;
            } else {
                ++counters_.capped;
                if (!capNoticeSent_) {
                    capNoticeSent_ = true;
                    sendCapNotice = true;
                }
            }
        }
    }
    if (forward || sendCapNotice) {
        static constexpr std::string_view kCap = "diagnostic size cap reached; further records are not forwarded";
        motchi_rt_diagnostic d{};
        d.struct_size = MOTCHI_RT_DIAGNOSTIC_SIZE_V1_0;
        d.severity = sendCapNotice ? MOTCHI_RT_SEVERITY_WARNING : severityOf(rec.level);
        d.stage = rec.stage;
        d.code = sendCapNotice ? MOTCHI_RT_E_QUEUE_FULL : rec.code;
        d.instance_generation = rec.instanceGeneration;
        d.context.data = sendCapNotice ? kCap.data() : rec.context.data();
        d.context.size = static_cast<uint32_t>(sendCapNotice ? kCap.size() : rec.contextSize);
        d.context.reserved0 = 0;
        options_.forward(options_.forwardContext, &d);
    }
}

bool Log::shouldLog(std::string_view key, double seconds) noexcept {
    using namespace std::chrono;
    const auto now =
        static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
    const uint64_t interval = static_cast<uint64_t>((seconds > 0.0 ? seconds : 0.0) * 1000.0);
    const uint64_t h = hashKey(key);
    std::lock_guard lock(mutex_);
    RateSlot* slot = nullptr;
    RateSlot* oldest = &rates_[0];
    for (RateSlot& s : rates_) {
        if (!s.used || s.key == h) {
            slot = &s;
            break;
        }
        if (s.atMs < oldest->atMs) oldest = &s;
    }
    if (!slot) slot = oldest;
    const bool allow = !slot->used || slot->key != h || now - slot->atMs >= interval;
    if (allow) {
        slot->used = true;
        slot->key = h;
        slot->atMs = now;
    } else {
        ++counters_.rateLimited;
    }
    return allow;
}

void Log::warnEvery(std::string_view key, double seconds, uint32_t stage, motchi_rt_status code,
                    std::string_view context) noexcept {
    if (shouldLog(key, seconds)) write(Level::Warn, stage, code, context);
}

size_t Log::recent(Record* out, size_t max) const noexcept {
    std::lock_guard lock(mutex_);
    const size_t n = std::min(max, ringCount_);
    const size_t first = (ringHead_ + kRingSize - ringCount_) % kRingSize;
    const size_t skip = ringCount_ - n;  // keep the newest n
    for (size_t k = 0; k < n; ++k) out[k] = ring_[(first + skip + k) % kRingSize];
    return n;
}

Counters Log::counters() const noexcept {
    std::lock_guard lock(mutex_);
    return counters_;
}

}  // namespace motchi::log
