// Test-only C++ reference codec for the startup pipe binding V1. See pipe_v1_reference.h.
#include "pipe_v1_reference.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <sstream>

#include "motchi/startup_pipe_v1.h"
#include "motchi/startup_v1.h"

namespace motchi::contract::pipe {
namespace {

struct TypeInfo {
    const char* name;
    Direction dir;
    uint32_t min, max;
    bool genZero;
};

const std::map<uint16_t, TypeInfo>& types() {
    using D = Direction;
    static const std::map<uint16_t, TypeInfo> t = {
        {MOTCHI_SP_HELLO, {"HELLO", D::ControllerToProvider, MOTCHI_SP_PAYLOAD_HELLO, MOTCHI_SP_PAYLOAD_HELLO, true}},
        {MOTCHI_SP_SIGN_IN,
         {"SIGN_IN", D::ControllerToProvider, MOTCHI_SP_PAYLOAD_SIGN_IN_MIN, MOTCHI_SP_PAYLOAD_SIGN_IN_MAX, false}},
        {MOTCHI_SP_SELECT_BUILD,
         {"SELECT_BUILD", D::ControllerToProvider, MOTCHI_SP_PAYLOAD_SELECT_BUILD, MOTCHI_SP_PAYLOAD_SELECT_BUILD, false}},
        {MOTCHI_SP_CANCEL, {"CANCEL", D::ControllerToProvider, MOTCHI_SP_PAYLOAD_CANCEL, MOTCHI_SP_PAYLOAD_CANCEL, false}},
        {MOTCHI_SP_LAUNCH_OUTCOME,
         {"LAUNCH_OUTCOME", D::ControllerToProvider, MOTCHI_SP_PAYLOAD_LAUNCH_OUTCOME, MOTCHI_SP_PAYLOAD_LAUNCH_OUTCOME,
          false}},
        {MOTCHI_SP_SHUTDOWN,
         {"SHUTDOWN", D::ControllerToProvider, MOTCHI_SP_PAYLOAD_SHUTDOWN, MOTCHI_SP_PAYLOAD_SHUTDOWN, true}},
        {MOTCHI_SP_HELLO_ACK,
         {"HELLO_ACK", D::ProviderToController, MOTCHI_SP_PAYLOAD_HELLO_ACK, MOTCHI_SP_PAYLOAD_HELLO_ACK, true}},
        {MOTCHI_SP_STATE, {"STATE", D::ProviderToController, MOTCHI_SP_PAYLOAD_STATE, MOTCHI_SP_PAYLOAD_STATE, false}},
        {MOTCHI_SP_ENTITLEMENTS,
         {"ENTITLEMENTS", D::ProviderToController, MOTCHI_SP_PAYLOAD_ENTITLEMENTS_MIN, MOTCHI_SP_PAYLOAD_ENTITLEMENTS_MAX,
          false}},
        {MOTCHI_SP_PROGRESS,
         {"PROGRESS", D::ProviderToController, MOTCHI_SP_PAYLOAD_PROGRESS, MOTCHI_SP_PAYLOAD_PROGRESS, false}},
        {MOTCHI_SP_ERROR, {"ERROR", D::ProviderToController, MOTCHI_SP_PAYLOAD_ERROR, MOTCHI_SP_PAYLOAD_ERROR, false}},
        {MOTCHI_SP_ARTIFACT_READY,
         {"ARTIFACT_READY", D::ProviderToController, MOTCHI_SP_PAYLOAD_ARTIFACT_READY, MOTCHI_SP_PAYLOAD_ARTIFACT_READY,
          false}},
        {MOTCHI_SP_CANCELLED,
         {"CANCELLED", D::ProviderToController, MOTCHI_SP_PAYLOAD_CANCELLED, MOTCHI_SP_PAYLOAD_CANCELLED, false}},
    };
    return t;
}

struct ErrorInfo {
    const char* name;
    bool retryable;
};

const std::map<uint16_t, ErrorInfo>& errors() {
    static const std::map<uint16_t, ErrorInfo> e = {
        {MOTCHI_STARTUP_ERR_PROTOCOL_VIOLATION, {"protocol_violation", false}},
        {MOTCHI_STARTUP_ERR_VERSION_UNSUPPORTED, {"version_unsupported", false}},
        {MOTCHI_STARTUP_ERR_INVALID_INPUT, {"invalid_input", false}},
        {MOTCHI_STARTUP_ERR_AUTHENTICATION_FAILED, {"authentication_failed", true}},
        {MOTCHI_STARTUP_ERR_SESSION_EXPIRED, {"session_expired", true}},
        {MOTCHI_STARTUP_ERR_NOT_ENTITLED, {"not_entitled", false}},
        {MOTCHI_STARTUP_ERR_ENTITLEMENT_WITHDRAWN, {"entitlement_withdrawn", false}},
        {MOTCHI_STARTUP_ERR_NETWORK_UNREACHABLE, {"network_unreachable", true}},
        {MOTCHI_STARTUP_ERR_TLS_IDENTITY, {"tls_identity", false}},
        {MOTCHI_STARTUP_ERR_NETWORK_TIMEOUT, {"network_timeout", true}},
        {MOTCHI_STARTUP_ERR_REDIRECT_REFUSED, {"redirect_refused", false}},
        {MOTCHI_STARTUP_ERR_RESPONSE_TOO_LARGE, {"response_too_large", false}},
        {MOTCHI_STARTUP_ERR_TRUNCATED_RESPONSE, {"truncated_response", true}},
        {MOTCHI_STARTUP_ERR_RATE_LIMITED, {"rate_limited", true}},
        {MOTCHI_STARTUP_ERR_SERVICE_UNAVAILABLE, {"service_unavailable", true}},
        {MOTCHI_STARTUP_ERR_UNEXPECTED_STATUS, {"unexpected_status", false}},
        {MOTCHI_STARTUP_ERR_METADATA_INVALID, {"metadata_invalid", false}},
        {MOTCHI_STARTUP_ERR_METADATA_EXPIRED, {"metadata_expired", false}},
        {MOTCHI_STARTUP_ERR_ROLLBACK_DETECTED, {"rollback_detected", false}},
        {MOTCHI_STARTUP_ERR_NO_COMPATIBLE_TARGET, {"no_compatible_target", false}},
        {MOTCHI_STARTUP_ERR_ARTIFACT_SIZE_MISMATCH, {"artifact_size_mismatch", true}},
        {MOTCHI_STARTUP_ERR_ARTIFACT_DIGEST_MISMATCH, {"artifact_digest_mismatch", true}},
        {MOTCHI_STARTUP_ERR_STAGING_FAILED, {"staging_failed", true}},
        {MOTCHI_STARTUP_ERR_CANCELLED, {"cancelled", true}},
        {MOTCHI_STARTUP_ERR_ALREADY_RUNNING, {"already_running", false}},
        {MOTCHI_STARTUP_ERR_START_FAILED, {"start_failed", true}},
        {MOTCHI_STARTUP_ERR_READINESS_TIMEOUT, {"readiness_timeout", true}},
        {MOTCHI_STARTUP_ERR_INTERNAL, {"internal", false}},
    };
    return e;
}

const char* stateName(uint8_t s) {
    static const char* const names[] = {"",         "SignedOut", "Authenticating", "SelectBuild", "VerifyMetadata", "Download",
                                        "VerifyArtifact", "Starting",  "Ready",          "Cancelling",  "Failed"};
    return s >= 1 && s <= 10 ? names[s] : "unknown";
}

const char* channelName(uint8_t c) {
    switch (c) {
    case MOTCHI_STARTUP_CHANNEL_STABLE: return "stable";
    case MOTCHI_STARTUP_CHANNEL_BETA: return "beta";
    case MOTCHI_STARTUP_CHANNEL_DEV: return "dev";
    default: return "unknown";
    }
}

const char* outcomeName(uint8_t o) {
    switch (o) {
    case MOTCHI_SP_OUTCOME_STARTED: return "started";
    case MOTCHI_SP_OUTCOME_FAILED: return "failed";
    case MOTCHI_SP_OUTCOME_ABANDONED: return "abandoned";
    default: return "unknown";
    }
}

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}
uint64_t rd64(const uint8_t* p) { return static_cast<uint64_t>(rd32(p)) | (static_cast<uint64_t>(rd32(p + 4)) << 32); }

void wr16(std::vector<uint8_t>& o, uint16_t v) {
    o.push_back(static_cast<uint8_t>(v));
    o.push_back(static_cast<uint8_t>(v >> 8));
}
void wr32(std::vector<uint8_t>& o, uint32_t v) {
    for (int i = 0; i < 4; ++i) o.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
void wr64(std::vector<uint8_t>& o, uint64_t v) {
    for (int i = 0; i < 8; ++i) o.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

bool allZero(const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (p[i] != 0) return false;
    return true;
}

bool validUsername(const uint8_t* p, size_t n) {
    if (n < 1 || n > MOTCHI_STARTUP_MAX_USERNAME_BYTES) return false;
    for (size_t i = 0; i < n; ++i) {
        const uint8_t c = p[i];
        const bool lower = c >= 'a' && c <= 'z';
        const bool digit = c >= '0' && c <= '9';
        if (i == 0) {
            if (!lower && !digit) return false;
        } else if (!lower && !digit && c != '.' && c != '_' && c != '-') {
            return false;
        }
    }
    return true;
}

// Strict UTF-8 without U+0000 (matches Go utf8.Valid plus the NUL rule).
bool validUtf8NoNul(const uint8_t* p, size_t n) {
    size_t i = 0;
    while (i < n) {
        const uint32_t b0 = p[i];
        if (b0 == 0) return false;
        if (b0 < 0x80) {
            ++i;
            continue;
        }
        size_t need;
        uint32_t cp;
        if (b0 >= 0xC2 && b0 <= 0xDF) {
            need = 1;
            cp = b0 & 0x1F;
        } else if (b0 >= 0xE0 && b0 <= 0xEF) {
            need = 2;
            cp = b0 & 0x0F;
        } else if (b0 >= 0xF0 && b0 <= 0xF4) {
            need = 3;
            cp = b0 & 0x07;
        } else {
            return false;
        }
        if (n - i <= need) return false;
        for (size_t k = 1; k <= need; ++k) {
            if ((p[i + k] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (p[i + k] & 0x3Fu);
        }
        if ((need == 2 && cp < 0x800) || (need == 3 && (cp < 0x10000 || cp > 0x10FFFF))) return false;
        if (cp >= 0xD800 && cp <= 0xDFFF) return false;
        i += need + 1;
    }
    return true;
}

DecodeResult failure(const char* name) {
    DecodeResult r;
    r.error = name;
    return r;
}

const char* decodePayload(Frame& f, const uint8_t* p, size_t n) {
    switch (f.type) {
    case MOTCHI_SP_HELLO:
        f.capabilities = rd32(p);
        return nullptr;
    case MOTCHI_SP_SIGN_IN: {
        const size_t ulen = p[0];
        if (1 + ulen + 2 > n) return "bad_length";
        const size_t plen = rd16(p + 1 + ulen);
        if (3 + ulen + plen != n) return "bad_length";
        const uint8_t* pw = p + 3 + ulen;
        if (!validUsername(p + 1, ulen) || plen < 1 || plen > MOTCHI_STARTUP_MAX_PASSWORD_BYTES ||
            !validUtf8NoNul(pw, plen))
            return "invalid_field";
        f.username.assign(reinterpret_cast<const char*>(p + 1), ulen);
        f.password.assign(pw, pw + plen);
        return nullptr;
    }
    case MOTCHI_SP_SELECT_BUILD:
        if (!allZero(p + 1, 3)) return "reserved_nonzero";
        if (p[0] < 1 || p[0] > 3) return "invalid_field";
        f.channel = p[0];
        return nullptr;
    case MOTCHI_SP_LAUNCH_OUTCOME:
        if (!allZero(p + 1, 3)) return "reserved_nonzero";
        if (p[0] < 1 || p[0] > 3) return "invalid_field";
        f.outcome = p[0];
        return nullptr;
    case MOTCHI_SP_HELLO_ACK:
        if (!allZero(p + 1, 3)) return "reserved_nonzero";
        f.selectedMinor = p[0];
        f.capabilities = rd32(p + 4);
        return nullptr;
    case MOTCHI_SP_STATE:
        if (!allZero(p + 1, 3)) return "reserved_nonzero";
        if (p[0] < MOTCHI_STARTUP_STATE_VERIFY_METADATA || p[0] > MOTCHI_STARTUP_STATE_VERIFY_ARTIFACT)
            return "invalid_field";
        f.state = p[0];
        return nullptr;
    case MOTCHI_SP_ENTITLEMENTS: {
        const size_t count = p[0];
        if (count > MOTCHI_STARTUP_MAX_CHANNELS) return "invalid_field";
        if (n != 1 + count) return "bad_length";
        uint8_t prev = 0;
        for (size_t i = 1; i < n; ++i) {
            if (p[i] < 1 || p[i] > 3 || p[i] <= prev) return "invalid_field";
            prev = p[i];
        }
        f.channels.assign(p + 1, p + n);
        return nullptr;
    }
    case MOTCHI_SP_PROGRESS:
        if (!allZero(p + 1, 7)) return "reserved_nonzero";
        f.stage = p[0];
        f.done = rd64(p + 8);
        f.total = rd64(p + 16);
        if (f.stage < MOTCHI_STARTUP_STATE_VERIFY_METADATA || f.stage > MOTCHI_STARTUP_STATE_VERIFY_ARTIFACT ||
            (f.total != 0 && f.done > f.total))
            return "invalid_field";
        return nullptr;
    case MOTCHI_SP_ERROR: {
        if (!allZero(p + 4, 4)) return "reserved_nonzero";
        f.code = rd16(p);
        f.retryable = p[2];
        f.stage = p[3];
        std::copy(p + 8, p + 24, f.correlation.begin());
        const auto it = errors().find(f.code);
        const bool stageOk = f.stage == MOTCHI_STARTUP_STATE_AUTHENTICATING ||
                             (f.stage >= MOTCHI_STARTUP_STATE_VERIFY_METADATA &&
                              f.stage <= MOTCHI_STARTUP_STATE_VERIFY_ARTIFACT) ||
                             f.stage == MOTCHI_STARTUP_STATE_CANCELLING;
        if (it == errors().end() || f.retryable > 1 || (f.retryable == 1) != it->second.retryable || !stageOk)
            return "invalid_field";
        return nullptr;
    }
    case MOTCHI_SP_ARTIFACT_READY:
        if (!allZero(p + 5, 3) || !allZero(p + 68, 4)) return "reserved_nonzero";
        f.profile = rd32(p);
        f.channel = p[4];
        f.size = rd64(p + 8);
        std::copy(p + 16, p + 48, f.sha256.begin());
        std::copy(p + 48, p + 64, f.nonce.begin());
        f.validForMs = rd32(p + 64);
        if (f.profile != MOTCHI_STARTUP_PROFILE_STANDALONE_DEV || f.channel < 1 || f.channel > 3 || f.size < 1 ||
            f.size > MOTCHI_STARTUP_MAX_ARTIFACT_BYTES || allZero(f.sha256.data(), f.sha256.size()) ||
            allZero(f.nonce.data(), f.nonce.size()) || f.validForMs < 1 ||
            f.validForMs > MOTCHI_STARTUP_MAX_HANDOFF_VALIDITY_MS)
            return "invalid_field";
        return nullptr;
    default:
        return nullptr;  // CANCEL, SHUTDOWN, CANCELLED carry no payload
    }
}

std::string hex(const uint8_t* p, size_t n) {
    static const char* digits = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        s.push_back(digits[p[i] >> 4]);
        s.push_back(digits[p[i] & 15]);
    }
    return s;
}

}  // namespace

DecodeResult decode(std::span<const uint8_t> buf, Direction dir, bool single) {
    if (buf.size() < MOTCHI_SP_HEADER_SIZE) return failure("truncated_header");
    const uint8_t* b = buf.data();
    if (b[0] != MOTCHI_SP_MAGIC_0 || b[1] != MOTCHI_SP_MAGIC_1 || b[2] != MOTCHI_SP_MAGIC_2 || b[3] != MOTCHI_SP_MAGIC_3)
        return failure("bad_magic");
    if (b[MOTCHI_SP_OFFSET_MAJOR] != MOTCHI_SP_MAJOR) return failure("unsupported_major");
    DecodeResult r;
    Frame& f = r.frame;
    f.minor = b[MOTCHI_SP_OFFSET_MINOR];
    f.type = rd16(b + MOTCHI_SP_OFFSET_TYPE);
    f.sequence = rd32(b + MOTCHI_SP_OFFSET_SEQUENCE);
    f.generation = rd32(b + MOTCHI_SP_OFFSET_GENERATION);
    if (rd16(b + MOTCHI_SP_OFFSET_FLAGS) != 0 || rd16(b + MOTCHI_SP_OFFSET_RESERVED) != 0)
        return failure("reserved_nonzero");
    if (f.sequence == 0) return failure("bad_sequence");
    const uint32_t n = rd32(b + MOTCHI_SP_OFFSET_PAYLOAD_LENGTH);
    if (n > MOTCHI_SP_MAX_PAYLOAD) return failure("payload_too_large");
    const auto it = types().find(f.type);
    if (it == types().end()) return failure("unknown_type");
    const TypeInfo& ti = it->second;
    if (ti.dir != dir) return failure("wrong_direction");
    if (ti.genZero != (f.generation == 0)) return failure("bad_generation");
    if (n > ti.max) return failure("payload_too_large");
    if (n < ti.min || (ti.min == ti.max && n != ti.min)) return failure("bad_length");
    const size_t total = MOTCHI_SP_HEADER_SIZE + static_cast<size_t>(n);
    if (buf.size() < total) return failure("truncated_payload");
    if (single && buf.size() != total) return failure("trailing_bytes");
    if (const char* e = decodePayload(f, b + MOTCHI_SP_HEADER_SIZE, n)) return failure(e);
    r.ok = true;
    r.consumed = total;
    return r;
}

std::vector<uint8_t> encode(const Frame& f) {
    std::vector<uint8_t> p;
    switch (f.type) {
    case MOTCHI_SP_HELLO: wr32(p, f.capabilities); break;
    case MOTCHI_SP_SIGN_IN:
        p.push_back(static_cast<uint8_t>(f.username.size()));
        p.insert(p.end(), f.username.begin(), f.username.end());
        wr16(p, static_cast<uint16_t>(f.password.size()));
        p.insert(p.end(), f.password.begin(), f.password.end());
        break;
    case MOTCHI_SP_SELECT_BUILD: p = {f.channel, 0, 0, 0}; break;
    case MOTCHI_SP_LAUNCH_OUTCOME: p = {f.outcome, 0, 0, 0}; break;
    case MOTCHI_SP_HELLO_ACK:
        p = {f.selectedMinor, 0, 0, 0};
        wr32(p, f.capabilities);
        break;
    case MOTCHI_SP_STATE: p = {f.state, 0, 0, 0}; break;
    case MOTCHI_SP_ENTITLEMENTS:
        p.push_back(static_cast<uint8_t>(f.channels.size()));
        p.insert(p.end(), f.channels.begin(), f.channels.end());
        break;
    case MOTCHI_SP_PROGRESS:
        p = {f.stage, 0, 0, 0, 0, 0, 0, 0};
        wr64(p, f.done);
        wr64(p, f.total);
        break;
    case MOTCHI_SP_ERROR:
        wr16(p, f.code);
        p.insert(p.end(), {f.retryable, f.stage, 0, 0, 0, 0});
        p.insert(p.end(), f.correlation.begin(), f.correlation.end());
        break;
    case MOTCHI_SP_ARTIFACT_READY:
        wr32(p, f.profile);
        p.insert(p.end(), {f.channel, 0, 0, 0});
        wr64(p, f.size);
        p.insert(p.end(), f.sha256.begin(), f.sha256.end());
        p.insert(p.end(), f.nonce.begin(), f.nonce.end());
        wr32(p, f.validForMs);
        p.insert(p.end(), {0, 0, 0, 0});
        break;
    default: break;
    }
    std::vector<uint8_t> out = {MOTCHI_SP_MAGIC_0, MOTCHI_SP_MAGIC_1, MOTCHI_SP_MAGIC_2, MOTCHI_SP_MAGIC_3,
                                MOTCHI_SP_MAJOR, f.minor};
    wr16(out, f.type);
    wr16(out, 0);
    wr16(out, 0);
    wr32(out, f.sequence);
    wr32(out, f.generation);
    wr32(out, static_cast<uint32_t>(p.size()));
    out.insert(out.end(), p.begin(), p.end());
    return out;
}

std::string render(const Frame& f) {
    std::ostringstream o;
    const auto it = types().find(f.type);
    o << "ok " << (it == types().end() ? "" : it->second.name) << " seq=" << f.sequence << " gen=" << f.generation
      << " minor=" << static_cast<unsigned>(f.minor);
    char caps[16];
    switch (f.type) {
    case MOTCHI_SP_HELLO:
        std::snprintf(caps, sizeof caps, "0x%08x", static_cast<unsigned>(f.capabilities));
        o << " caps=" << caps;
        break;
    case MOTCHI_SP_SIGN_IN: o << " username=" << f.username << " password_len=" << f.password.size(); break;
    case MOTCHI_SP_SELECT_BUILD: o << " channel=" << channelName(f.channel); break;
    case MOTCHI_SP_LAUNCH_OUTCOME: o << " outcome=" << outcomeName(f.outcome); break;
    case MOTCHI_SP_HELLO_ACK:
        std::snprintf(caps, sizeof caps, "0x%08x", static_cast<unsigned>(f.capabilities));
        o << " selected_minor=" << static_cast<unsigned>(f.selectedMinor) << " caps=" << caps;
        break;
    case MOTCHI_SP_STATE: o << " state=" << stateName(f.state); break;
    case MOTCHI_SP_ENTITLEMENTS: {
        o << " channels=";
        if (f.channels.empty()) o << "none";
        for (size_t i = 0; i < f.channels.size(); ++i) o << (i ? "," : "") << channelName(f.channels[i]);
        break;
    }
    case MOTCHI_SP_PROGRESS:
        o << " stage=" << stateName(f.stage) << " done=" << f.done << " total=" << f.total;
        break;
    case MOTCHI_SP_ERROR: {
        const auto e = errors().find(f.code);
        o << " code=" << (e == errors().end() ? "unknown" : e->second.name)
          << " retryable=" << static_cast<unsigned>(f.retryable) << " stage=" << stateName(f.stage)
          << " correlation=" << hex(f.correlation.data(), f.correlation.size());
        break;
    }
    case MOTCHI_SP_ARTIFACT_READY:
        o << " profile=" << f.profile << " channel=" << channelName(f.channel) << " size=" << f.size
          << " sha256=" << hex(f.sha256.data(), f.sha256.size()) << " nonce=" << hex(f.nonce.data(), f.nonce.size())
          << " valid_for_ms=" << f.validForMs;
        break;
    default: break;
    }
    return o.str();
}

std::string renderResult(const DecodeResult& r) { return r.ok ? render(r.frame) : "error " + r.error; }

// ------------------------------------------------------------------------------------------------
// Controller session (PIPE_V1.md "Session rules")
// ------------------------------------------------------------------------------------------------
namespace {

enum class OpKind { None, Auth, Provision };
enum class OpStatus { Idle, Active, Cancelling, Done };

struct Outcome {
    enum Kind { Accept, Drop, Error } kind = Accept;
    std::string error;
    uint16_t type = 0;
    uint32_t gen = 0;

    std::string text() const {
        const auto it = types().find(type);
        const std::string name = it == types().end() ? "" : it->second.name;
        if (kind == Error) return "error " + error;
        return std::string(kind == Drop ? "drop " : "accept ") + name + " gen=" + std::to_string(gen);
    }
};

class Session {
public:
    uint8_t offered = 0;
    bool offerSent = false;
    bool terminated = false;
    OpStatus status = OpStatus::Idle;
    uint32_t gen = 0;

    bool start(uint32_t g, OpKind kind, uint8_t channel) {
        if (g <= gen) return false;
        gen = g;
        kind_ = kind;
        status = OpStatus::Active;
        channel_ = channel;
        phase_ = 0;
        ready_ = false;
        frames_ = 0;
        progStage_ = 0;
        progDone_ = 0;
        progTotal_ = 0;
        return true;
    }

    Outcome receive(std::span<const uint8_t> buf, size_t& consumed) {
        const DecodeResult r = decode(buf, Direction::ProviderToController, false);
        if (!r.ok) {
            consumed = buf.size();
            const bool trunc = r.error == "truncated_header" || r.error == "truncated_payload";
            return terminate(trunc ? "truncated" : r.error, 0, 0);
        }
        consumed = r.consumed;
        return frame(r.frame);
    }

    std::string eof(size_t remaining) const {
        if (remaining > 0) return "truncated";
        if (status == OpStatus::Active || status == OpStatus::Cancelling) return "provider_lost";
        return "clean";
    }

private:
    bool negotiated_ = false;
    uint8_t minor_ = 0;
    uint32_t lastSeq_ = 0;
    OpKind kind_ = OpKind::None;
    uint8_t channel_ = 0;
    uint8_t phase_ = 0;
    bool ready_ = false;
    int frames_ = 0;
    uint8_t progStage_ = 0;
    uint64_t progDone_ = 0, progTotal_ = 0;

    Outcome terminate(const std::string& name, uint16_t type, uint32_t g) {
        terminated = true;
        Outcome o;
        o.kind = Outcome::Error;
        o.error = name;
        o.type = type;
        o.gen = g;
        return o;
    }

    static Outcome make(Outcome::Kind k, const Frame& f) {
        Outcome o;
        o.kind = k;
        o.type = f.type;
        o.gen = f.generation;
        return o;
    }

    Outcome frame(const Frame& f) {
        if (f.sequence != lastSeq_ + 1) return terminate("bad_sequence", f.type, f.generation);
        lastSeq_ = f.sequence;
        if (!negotiated_) {
            if (f.type != MOTCHI_SP_HELLO_ACK) return terminate("handshake_required", f.type, f.generation);
            if (f.selectedMinor > offered || f.minor != f.selectedMinor)
                return terminate("unexpected_minor", f.type, f.generation);
            negotiated_ = true;
            minor_ = f.selectedMinor;
            return make(Outcome::Accept, f);
        }
        if (f.type == MOTCHI_SP_HELLO_ACK) return terminate("unexpected_type", f.type, f.generation);
        if (f.minor != minor_) return terminate("unexpected_minor", f.type, f.generation);
        if (f.generation > gen) return terminate("bad_generation", f.type, f.generation);
        if (++frames_ > MOTCHI_SP_MAX_FRAMES_PER_GENERATION) return terminate("flood", f.type, f.generation);
        if (f.generation < gen) return make(Outcome::Drop, f);
        if (status == OpStatus::Done) {
            if (f.type == MOTCHI_SP_ARTIFACT_READY && ready_) return terminate("duplicate_ready", f.type, f.generation);
            return make(Outcome::Drop, f);
        }
        if (status == OpStatus::Cancelling) {
            if (f.type == MOTCHI_SP_CANCELLED || f.type == MOTCHI_SP_ERROR) {
                status = OpStatus::Done;
                return make(Outcome::Accept, f);
            }
            return make(Outcome::Drop, f);
        }
        if (kind_ == OpKind::Auth) {
            if (f.type == MOTCHI_SP_ENTITLEMENTS || f.type == MOTCHI_SP_ERROR) {
                status = OpStatus::Done;
                return make(Outcome::Accept, f);
            }
            return terminate("unexpected_type", f.type, f.generation);
        }
        if (kind_ == OpKind::Provision) {
            switch (f.type) {
            case MOTCHI_SP_STATE: {
                const uint8_t want = phase_ == 0 ? static_cast<uint8_t>(MOTCHI_STARTUP_STATE_VERIFY_METADATA)
                                                 : static_cast<uint8_t>(phase_ + 1);
                if (f.state != want) return terminate("invalid_transition", f.type, f.generation);
                phase_ = f.state;
                progStage_ = 0;
                progDone_ = 0;
                progTotal_ = 0;
                return make(Outcome::Accept, f);
            }
            case MOTCHI_SP_PROGRESS:
                if (f.stage != phase_) return terminate("invalid_progress", f.type, f.generation);
                if (progStage_ == f.stage && (f.done < progDone_ || (progTotal_ != 0 && f.total != progTotal_)))
                    return terminate("invalid_progress", f.type, f.generation);
                progStage_ = f.stage;
                progDone_ = f.done;
                progTotal_ = f.total;
                return make(Outcome::Accept, f);
            case MOTCHI_SP_ARTIFACT_READY:
                if (phase_ != MOTCHI_STARTUP_STATE_VERIFY_ARTIFACT)
                    return terminate("invalid_transition", f.type, f.generation);
                if (f.channel != channel_) return terminate("channel_mismatch", f.type, f.generation);
                ready_ = true;
                status = OpStatus::Done;
                return make(Outcome::Accept, f);
            case MOTCHI_SP_ERROR:
                status = OpStatus::Done;
                return make(Outcome::Accept, f);
            default:
                return terminate("unexpected_type", f.type, f.generation);
            }
        }
        return terminate("bad_generation", f.type, f.generation);
    }
};

bool parseUint(const std::string& s, uint32_t& out) {
    if (s.empty() || s.size() > 10) return false;
    uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<uint64_t>(c - '0');
    }
    if (v > 0xFFFFFFFFull) return false;
    out = static_cast<uint32_t>(v);
    return true;
}

}  // namespace

bool runScript(std::string_view script, std::span<const uint8_t> stream, std::string& transcript, std::string& error) {
    Session s;
    size_t pos = 0;
    unsigned recvIndex = 0;
    std::ostringstream out;
    std::istringstream lines{std::string(script)};
    std::string line;
    while (std::getline(lines, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        size_t first = line.find_first_not_of(' ');
        if (first == std::string::npos || line[first] == '#') continue;
        if (s.terminated) {
            out << "stop\n";
            transcript = out.str();
            return true;
        }
        std::istringstream words(line);
        std::string cmd, a1, a2;
        words >> cmd >> a1 >> a2;
        uint32_t v1 = 0, v2 = 0;
        if (cmd == "offer") {
            if (!parseUint(a1, v1)) return (error = "bad offer", false);
            s.offered = static_cast<uint8_t>(v1);
            s.offerSent = true;
        } else if (cmd == "sign_in") {
            if (!parseUint(a1, v1) || !s.start(v1, OpKind::Auth, 0)) return (error = "bad sign_in", false);
        } else if (cmd == "select") {
            if (!parseUint(a1, v1) || !parseUint(a2, v2) || !s.start(v1, OpKind::Provision, static_cast<uint8_t>(v2)))
                return (error = "bad select", false);
        } else if (cmd == "cancel") {
            if (s.status != OpStatus::Active) return (error = "cancel without active generation", false);
            s.status = OpStatus::Cancelling;
        } else if (cmd == "recv") {
            if (pos >= stream.size()) return (error = "recv past end of stream", false);
            ++recvIndex;
            size_t n = 0;
            const Outcome o = s.receive(stream.subspan(pos), n);
            pos += n;
            out << "recv " << recvIndex << ": " << o.text() << "\n";
        } else if (cmd == "recv_quiet") {
            if (!parseUint(a1, v1)) return (error = "bad recv_quiet", false);
            unsigned accepted = 0, dropped = 0;
            bool failed = false;
            for (uint32_t i = 0; i < v1; ++i) {
                if (pos >= stream.size()) return (error = "recv_quiet past end of stream", false);
                ++recvIndex;
                size_t n = 0;
                const Outcome o = s.receive(stream.subspan(pos), n);
                pos += n;
                if (o.kind == Outcome::Error) {
                    out << "recv " << recvIndex << ": " << o.text() << "\n";
                    failed = true;
                    break;
                }
                (o.kind == Outcome::Drop ? dropped : accepted)++;
            }
            if (!failed) out << "recv_quiet " << v1 << ": accepted=" << accepted << " dropped=" << dropped << "\n";
        } else if (cmd == "eof") {
            out << "eof: " << s.eof(stream.size() - pos) << "\n";
            pos = stream.size();
        } else {
            return (error = "unknown command " + cmd, false);
        }
    }
    std::string t = out.str();
    if (s.terminated && (t.size() < 5 || t.compare(t.size() - 5, 5, "stop\n") != 0)) t += "stop\n";
    if (!s.offerSent) return (error = "missing offer", false);
    if (pos != stream.size()) return (error = "stream bytes not consumed", false);
    transcript = t;
    return true;
}

}  // namespace motchi::contract::pipe
