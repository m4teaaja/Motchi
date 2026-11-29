// Provenance: reference A native/src/core/platform.h (SHA-256 4f3f99c9c30c7ded72720ddda318851515a38eb2da7a88bd4d687556a2e238d6),
// adapted: ScopeExit extracted without the Windows headers so portable code can use it.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <utility>

namespace motchi {

// Minimal scope guard for C-style cleanup.
template <class F>
class ScopeExit {
public:
    explicit ScopeExit(F f) : f_(std::move(f)) {}
    ~ScopeExit() { f_(); }
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;

private:
    F f_;
};

}  // namespace motchi
