// Reference A: native/tests/test.h (SHA-256 7b283f7a4dfcc3bc19d4c1d3ba8c4166d1b551e0345c2d952b786b3d6bb495aa).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
// Minimal dependency-free test framework.
#include <cstdio>
#include <functional>
#include <vector>

namespace motchi::test {

struct Case {
    const char* name;
    std::function<void()> fn;
};

std::vector<Case>& registry();
void fail(const char* file, int line, const char* expr);

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

}  // namespace motchi::test

#define MOTCHI_CONCAT2(a, b) a##b
#define MOTCHI_CONCAT(a, b) MOTCHI_CONCAT2(a, b)
#define TEST_CASE(name)                                                                         \
    static void MOTCHI_CONCAT(test_fn_, __LINE__)();                                            \
    static ::motchi::test::Registrar MOTCHI_CONCAT(test_reg_, __LINE__)(name, &MOTCHI_CONCAT(test_fn_, __LINE__)); \
    static void MOTCHI_CONCAT(test_fn_, __LINE__)()
#define CHECK(expr)                                                     \
    do {                                                                \
        if (!(expr)) ::motchi::test::fail(__FILE__, __LINE__, #expr);   \
    } while (0)
