// Minimal dependency-free test harness for the S02 renderer/overlay tests (unit, integration, visual).
// Independently authored. Usage: TEST_CASE("name") { CHECK(...); REQUIRE(...); }, MOTCHI_GFX_TEST_MAIN() once
// per executable. Command line: no argument runs every case; `--case <name>` runs one case (CTest registers
// scenarios individually); `--list` prints the case names. A case may call skipBlocked("reason") to report
// BLOCKED explicitly: the executable then exits with kBlockedExitCode, which is never treated as a pass.
// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

namespace motchi::gfxtest {

constexpr int kBlockedExitCode = 3;

struct Case {
    const char* name;
    void (*fn)();
};

inline std::vector<Case>& cases() {
    static std::vector<Case> c;
    return c;
}
inline long long& checks() {
    static long long n = 0;
    return n;
}
inline int& failures() {
    static int n = 0;
    return n;
}
inline std::string& blockedReason() {
    static std::string r;
    return r;
}

struct RequireFailed {};

inline void fail(const char* file, int line, const char* expr) {
    ++failures();
    std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", file, line, expr);
    std::fflush(stderr);
}

// Marks the running case BLOCKED (missing prerequisite) and ends it.
[[noreturn]] inline void skipBlocked(const char* reason) {
    blockedReason() = reason;
    throw RequireFailed{};
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) { cases().push_back({name, fn}); }
};

inline int runAll(int argc, char** argv) {
    const char* only = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--list") == 0) {
            for (const Case& c : cases()) std::printf("%s\n", c.name);
            return 0;
        }
        if (std::strcmp(argv[i], "--case") == 0 && i + 1 < argc) only = argv[++i];
    }
    int ran = 0;
    bool blocked = false;
    for (const Case& c : cases()) {
        if (only && std::strcmp(only, c.name) != 0) continue;
        const int before = failures();
        blockedReason().clear();
        try {
            c.fn();
        } catch (const RequireFailed&) {
            // REQUIRE already counted the failure, or skipBlocked set the reason.
        } catch (const std::exception& e) {
            ++failures();
            std::fprintf(stderr, "case '%s' threw: %s\n", c.name, e.what());
        } catch (...) {
            ++failures();
            std::fprintf(stderr, "case '%s' threw an unknown exception\n", c.name);
        }
        ++ran;
        if (!blockedReason().empty()) {
            blocked = true;
            std::printf("[BLOCKED] %s: %s\n", c.name, blockedReason().c_str());
        } else {
            std::printf("[%s] %s\n", failures() == before ? "PASS" : "FAIL", c.name);
        }
        std::fflush(stdout);
    }
    std::printf("%d cases, %lld checks, %d failures%s\n", ran, checks(), failures(), blocked ? ", BLOCKED" : "");
    if (ran == 0) {
        std::fprintf(stderr, "no test case matched\n");
        return 1;
    }
    if (failures() != 0) return 1;
    return blocked ? kBlockedExitCode : 0;
}

}  // namespace motchi::gfxtest

#define MOTCHI_GFX_CAT2(a, b) a##b
#define MOTCHI_GFX_CAT(a, b) MOTCHI_GFX_CAT2(a, b)
#define TEST_CASE(name)                                                                                      \
    static void MOTCHI_GFX_CAT(motchi_gfx_test_fn_, __LINE__)();                                             \
    static ::motchi::gfxtest::Registrar MOTCHI_GFX_CAT(motchi_gfx_test_reg_, __LINE__)(                      \
        name, &MOTCHI_GFX_CAT(motchi_gfx_test_fn_, __LINE__));                                               \
    static void MOTCHI_GFX_CAT(motchi_gfx_test_fn_, __LINE__)()
#define CHECK(expr)                                                         \
    do {                                                                    \
        ++::motchi::gfxtest::checks();                                      \
        if (!(expr)) ::motchi::gfxtest::fail(__FILE__, __LINE__, #expr);    \
    } while (0)
#define REQUIRE(expr)                                                       \
    do {                                                                    \
        ++::motchi::gfxtest::checks();                                      \
        if (!(expr)) {                                                      \
            ::motchi::gfxtest::fail(__FILE__, __LINE__, #expr);             \
            throw ::motchi::gfxtest::RequireFailed{};                       \
        }                                                                   \
    } while (0)
#define MOTCHI_GFX_TEST_MAIN() \
    int main(int argc, char** argv) { return ::motchi::gfxtest::runAll(argc, argv); }
