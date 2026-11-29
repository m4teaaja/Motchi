// Minimal dependency-free test harness for the S03 model/config tests (unit and integration). Independently
// authored; A's tests/test.h was the shape reference only.
// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <cstdio>
#include <exception>
#include <vector>

namespace motchi::test {

struct Case {
    const char* name;
    void (*fn)();
};

inline std::vector<Case>& cases() {
    static std::vector<Case> c;
    return c;
}
inline int& checks() {
    static int n = 0;
    return n;
}
inline int& failures() {
    static int n = 0;
    return n;
}
inline void fail(const char* file, int line, const char* expr) {
    ++failures();
    std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", file, line, expr);
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) { cases().push_back({name, fn}); }
};

inline int runAll() {
    int ran = 0;
    for (const Case& c : cases()) {
        const int before = failures();
        try {
            c.fn();
        } catch (const std::exception& e) {
            ++failures();
            std::fprintf(stderr, "case '%s' threw: %s\n", c.name, e.what());
        } catch (...) {
            ++failures();
            std::fprintf(stderr, "case '%s' threw an unknown exception\n", c.name);
        }
        ++ran;
        std::printf("[%s] %s\n", failures() == before ? " ok " : "FAIL", c.name);
    }
    std::printf("%d cases, %d checks, %d failures\n", ran, checks(), failures());
    return failures() == 0 && ran > 0 ? 0 : 1;
}

}  // namespace motchi::test

#define MOTCHI_CAT2(a, b) a##b
#define MOTCHI_CAT(a, b) MOTCHI_CAT2(a, b)
#define TEST_CASE(name)                                                                                   \
    static void MOTCHI_CAT(motchi_test_fn_, __LINE__)();                                                  \
    static ::motchi::test::Registrar MOTCHI_CAT(motchi_test_reg_, __LINE__)(name, &MOTCHI_CAT(motchi_test_fn_, __LINE__)); \
    static void MOTCHI_CAT(motchi_test_fn_, __LINE__)()
#define CHECK(expr)                                                      \
    do {                                                                 \
        ++::motchi::test::checks();                                      \
        if (!(expr)) ::motchi::test::fail(__FILE__, __LINE__, #expr);    \
    } while (0)
// Defines main(); use in exactly one translation unit of each test executable.
#define MOTCHI_TEST_MAIN() \
    int main() { return ::motchi::test::runAll(); }
