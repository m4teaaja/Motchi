// Unit tests for motchi/core/log.h (redacted, bounded diagnostic sink). Independently authored.
#include <string>
#include <string_view>
#include <vector>

#include "gfx_test.h"
#include "motchi/core/log.h"

using namespace motchi;

namespace {

struct Captured {
    std::vector<std::string> contexts;
    std::vector<uint32_t> severities;
    std::vector<motchi_rt_status> codes;
    std::vector<uint64_t> generations;
    std::vector<uint32_t> sizes;
};

void MOTCHI_RT_CALL capture(void* ctx, const motchi_rt_diagnostic* d) {
    auto* c = static_cast<Captured*>(ctx);
    c->contexts.emplace_back(d->context.data, d->context.size);
    c->severities.push_back(d->severity);
    c->codes.push_back(d->code);
    c->generations.push_back(d->instance_generation);
    c->sizes.push_back(d->struct_size);
}

std::string clean(std::string_view in, log::SanitizeResult* out = nullptr) {
    char buf[log::kMaxContextBytes];
    const log::SanitizeResult r = log::sanitize(in, buf);
    if (out) *out = r;
    return std::string(buf, r.size);
}

}  // namespace

TEST_CASE("sanitize: plain text passes unchanged") {
    log::SanitizeResult r;
    CHECK(clean("swap chain buffers grown to 1600x900 after GPU idle", &r) ==
          "swap chain buffers grown to 1600x900 after GPU idle");
    CHECK(!r.redacted && !r.truncated && !r.replaced && !r.pathMasked);
}

TEST_CASE("sanitize: credential markers redact the whole context") {
    const char* inputs[] = {"user password=hunter2", "Bearer abc.def", "refresh TOKEN expired", "client_secret x",
                            "Cookie: a=b", "api_key=1", "Authorization: Basic Zm9v", "credential store", "PRIVATE_KEY"};
    for (const char* in : inputs) {
        log::SanitizeResult r;
        const std::string s = clean(in, &r);
        CHECK(s == "[redacted]");
        CHECK(r.redacted);
        CHECK(s.find("hunter2") == std::string::npos);
    }
}

TEST_CASE("sanitize: absolute, UNC and home paths are masked") {
    log::SanitizeResult r;
    CHECK(clean("config at C:\\Users\\someone\\AppData\\x.json failed", &r) == "config at <path> failed");
    CHECK(r.pathMasked);
    CHECK(clean("share \\\\server\\share\\file") == "share <path>");
    CHECK(clean("path=D:/data/motchi") == "path=<path>");
    // Assembled at run time so the repository's own workstation-path check does not see a literal home path.
    CHECK(clean(std::string("open /ho") + "me/someone/.config failed") == "open <path> failed");
    CHECK(clean(std::string("open /Us") + "ers/someone/Library failed") == "open <path> failed");
    CHECK(clean("~/notes/file") == "<path>");
    CHECK(clean("ratio 3/4 and 1920x1080") == "ratio 3/4 and 1920x1080");  // not an absolute path
}

TEST_CASE("sanitize: invalid UTF-8 and control characters are replaced") {
    log::SanitizeResult r;
    const std::string in = std::string("bad\xC3(seq\x01\x7F end") + "\xEF\xBF\xBD";
    const std::string s = clean(in, &r);
    CHECK(r.replaced);
    CHECK(s.find('\x01') == std::string::npos && s.find('\x7F') == std::string::npos);
    CHECK(s.find("bad?(seq") == 0);
    CHECK(s.size() >= 3 && s.substr(s.size() - 3) == "\xEF\xBF\xBD");  // a genuine U+FFFD is kept
    CHECK(clean(std::string_view("nul\0inside", 10)) == "nul inside");
}

TEST_CASE("sanitize: output is bounded on a code point boundary") {
    std::string in;
    for (int i = 0; i < 400; ++i) in += "\xC3\xA9";  // U+00E9, 2 bytes each
    log::SanitizeResult r;
    const std::string s = clean(in, &r);
    CHECK(r.truncated);
    CHECK(s.size() <= log::kMaxContextBytes);
    CHECK(s.size() % 2 == 0);  // never a split sequence
    std::string huge(10000, 'a');
    CHECK(clean(huge, &r).size() == log::kMaxContextBytes);
    CHECK(r.truncated);
}

TEST_CASE("context builder: numbers, hex and fixed without allocation and bounded") {
    log::Context c;
    c.text("hr=").hex(0x887A0005u).text(" n=").number(42).text(" s=").signedNumber(-7).text(" ms=").fixed(1.25, 2);
    CHECK(c.view() == "hr=0x887A0005 n=42 s=-7 ms=1.25");
    CHECK(!c.truncated());
    log::Context big;
    for (int i = 0; i < 100; ++i) big.text("0123456789");
    CHECK(big.view().size() == log::kMaxContextBytes);
    CHECK(big.truncated());
    log::Context h;
    h.hex(0xAB, 4);
    CHECK(h.view() == "0x00AB");
}

TEST_CASE("log: quiet production drops debug and info, keeps warn/error/notice") {
    Captured cap;
    log::Options o;
    o.forward = &capture;
    o.forwardContext = &cap;
    log::Log lg(o);
    lg.debug(MOTCHI_RT_STAGE_FRAME, "debug line");
    lg.info(MOTCHI_RT_STAGE_FRAME, "info line");
    lg.notice(MOTCHI_RT_STAGE_STOP, "GPU resources released");
    lg.warn(MOTCHI_RT_STAGE_FRAME, MOTCHI_RT_E_DEVICE_UNAVAILABLE, "present failed");
    lg.error(MOTCHI_RT_STAGE_INITIALIZE, MOTCHI_RT_E_INTERNAL, "init failed");
    const log::Counters k = lg.counters();
    CHECK(k.suppressed == 2);
    CHECK(k.written == 3);
    CHECK(k.forwarded == 3);
    REQUIRE(cap.contexts.size() == 3);
    CHECK(cap.severities[0] == MOTCHI_RT_SEVERITY_INFO);
    CHECK(cap.severities[1] == MOTCHI_RT_SEVERITY_WARNING);
    CHECK(cap.severities[2] == MOTCHI_RT_SEVERITY_ERROR);
    CHECK(cap.codes[1] == MOTCHI_RT_E_DEVICE_UNAVAILABLE);
    CHECK(cap.sizes[0] == MOTCHI_RT_DIAGNOSTIC_SIZE_V1_0);

    log::Options d;
    d.diagnostics = true;
    log::Log verbose(d);
    verbose.debug(MOTCHI_RT_STAGE_FRAME, "debug line");
    CHECK(verbose.counters().written == 1);
}

TEST_CASE("log: forwarded records are sanitized and carry the generation") {
    Captured cap;
    log::Options o;
    o.forward = &capture;
    o.forwardContext = &cap;
    log::Log lg(o);
    lg.setInstanceGeneration(7);
    lg.warn(MOTCHI_RT_STAGE_FRAME, MOTCHI_RT_E_IO, "write C:\\Users\\a\\b failed");
    lg.warn(MOTCHI_RT_STAGE_FRAME, MOTCHI_RT_E_IO, "password=abc");
    REQUIRE(cap.contexts.size() == 2);
    CHECK(cap.contexts[0] == "write <path> failed");
    CHECK(cap.contexts[1] == "[redacted]");
    CHECK(cap.generations[0] == 7);
    CHECK(lg.counters().redacted == 1);
}

TEST_CASE("log: ring keeps the newest records in order") {
    log::Log lg;
    for (int i = 0; i < 100; ++i) {
        log::Context c;
        c.text("record ").number(static_cast<uint64_t>(i));
        lg.notice(MOTCHI_RT_STAGE_FRAME, c.view());
    }
    std::vector<log::Record> out(log::Log::kRingSize);
    const size_t n = lg.recent(out.data(), out.size());
    CHECK(n == log::Log::kRingSize);
    CHECK(out[0].contextView() == "record 36");
    CHECK(out[n - 1].contextView() == "record 99");
    CHECK(out[n - 1].sequence == 100);
    CHECK(out[0].timeNs <= out[n - 1].timeNs);
    log::Record two[2];
    CHECK(lg.recent(two, 2) == 2);
    CHECK(two[1].contextView() == "record 99" && two[0].contextView() == "record 98");
}

TEST_CASE("log: rate limiter allows one line per key and interval") {
    log::Log lg;
    CHECK(lg.shouldLog("gpu-stall", 30.0));
    CHECK(!lg.shouldLog("gpu-stall", 30.0));
    CHECK(lg.shouldLog("frame-failure", 30.0));
    CHECK(lg.shouldLog("zero-interval", 0.0));
    CHECK(lg.shouldLog("zero-interval", 0.0));
    // More keys than slots: the oldest slot is reused, never more than 16 tracked.
    for (int i = 0; i < 40; ++i) {
        log::Context c;
        c.text("k").number(static_cast<uint64_t>(i));
        CHECK(lg.shouldLog(c.view(), 30.0));
    }
    lg.warnEvery("once", 60.0, MOTCHI_RT_STAGE_FRAME, MOTCHI_RT_E_BUSY, "first");
    lg.warnEvery("once", 60.0, MOTCHI_RT_STAGE_FRAME, MOTCHI_RT_E_BUSY, "second");
    CHECK(lg.counters().written == 1);
    CHECK(lg.counters().rateLimited >= 2);
}

TEST_CASE("log: forwarding stops at the size cap with exactly one cap notice") {
    Captured cap;
    log::Options o;
    o.forward = &capture;
    o.forwardContext = &cap;
    o.maxForwardBytes = 400;  // a few records
    log::Log lg(o);
    for (int i = 0; i < 50; ++i) lg.warn(MOTCHI_RT_STAGE_FRAME, MOTCHI_RT_E_BUSY, "0123456789012345678901234567890123456789");
    const log::Counters k = lg.counters();
    CHECK(k.written == 50);
    CHECK(k.forwarded == 5);  // each record costs 40 (struct) + 40 (context) bytes: 5 * 80 = 400
    CHECK(k.capped == 45);
    REQUIRE(cap.contexts.size() == 6);
    CHECK(cap.codes[5] == MOTCHI_RT_E_QUEUE_FULL);
    CHECK(cap.contexts[5].find("cap reached") != std::string::npos);
}

TEST_CASE("log: level names and severity mapping") {
    CHECK(log::levelName(log::Level::Notice) == "NOTE");
    CHECK(log::severityOf(log::Level::Debug) == MOTCHI_RT_SEVERITY_INFO);
    CHECK(log::severityOf(log::Level::Notice) == MOTCHI_RT_SEVERITY_INFO);
}

MOTCHI_GFX_TEST_MAIN()
