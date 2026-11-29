// Provenance: reference A native/src/core/platform.h (SHA-256 4f3f99c9c30c7ded72720ddda318851515a38eb2da7a88bd4d687556a2e238d6),
// adapted: UniqueHandle unchanged apart from release().
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <utility>

#include "motchi/platform/win32.h"

namespace motchi {

// RAII owner for kernel HANDLEs. Treats both NULL and INVALID_HANDLE_VALUE as empty.
class UniqueHandle {
public:
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE h) noexcept : h_(h) {}
    ~UniqueHandle() { reset(); }
    UniqueHandle(UniqueHandle&& o) noexcept : h_(std::exchange(o.h_, nullptr)) {}
    UniqueHandle& operator=(UniqueHandle&& o) noexcept {
        if (this != &o) {
            reset();
            h_ = std::exchange(o.h_, nullptr);
        }
        return *this;
    }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    void reset(HANDLE h = nullptr) noexcept {
        if (h_ && h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
        h_ = h;
    }
    // Gives up ownership without closing.
    [[nodiscard]] HANDLE release() noexcept { return std::exchange(h_, nullptr); }
    [[nodiscard]] HANDLE get() const noexcept { return h_; }
    explicit operator bool() const noexcept { return h_ && h_ != INVALID_HANDLE_VALUE; }

private:
    HANDLE h_ = nullptr;
};

}  // namespace motchi
