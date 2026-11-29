// Reference A: native/tests/test_main.cpp (SHA-256 f427d2b7ff4545895393e32aa770bbeedb4ffc4cb27d1bfbd9533d45e76fd8bc).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include <cstdio>

#include "test.h"

namespace motchi::test {

namespace {
int g_failures = 0;
}

std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

void fail(const char* file, int line, const char* expr) {
    std::printf("  FAILED %s:%d: %s\n", file, line, expr);
    ++g_failures;
}

}  // namespace motchi::test

int main() {
    int failedCases = 0;
    for (const auto& c : motchi::test::registry()) {
        const int before = motchi::test::g_failures;
        c.fn();
        const bool ok = motchi::test::g_failures == before;
        std::printf("[%s] %s\n", ok ? " OK " : "FAIL", c.name);
        if (!ok) ++failedCases;
    }
    std::printf("%zu tests, %d failed\n", motchi::test::registry().size(), failedCases);
    return failedCases == 0 ? 0 : 1;
}
