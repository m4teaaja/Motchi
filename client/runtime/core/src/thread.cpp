// Provenance: reference A native/src/core/thread.cpp (SHA-256 dca7b2d997b3d4c4d4c6c4fbd42d9aad501e4294f48500d133395877a7aa17ca),
// adapted (S02): the portable part of pinnedEntry (move the body out, destroy the start record, run, swallow
// exceptions, destroy captures before returning). See motchi/core/thread.h.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/core/thread.h"

#include <new>
#include <utility>

namespace motchi::core {

ThreadStart::~ThreadStart() = default;

std::unique_ptr<ThreadStart> ThreadStart::make(Body body, std::string_view name) noexcept {
    try {
        std::unique_ptr<ThreadStart> start(new (std::nothrow) ThreadStart());
        if (!start) return nullptr;
        start->body_ = std::move(body);
        start->name_.assign(name.data(), name.size());
        return start;
    } catch (...) {
        return nullptr;
    }
}

ThreadStart::Outcome ThreadStart::run(std::unique_ptr<ThreadStart> start) noexcept {
    if (!start) return Outcome::Completed;
    Outcome outcome = Outcome::Completed;
    {
        Body body = std::move(start->body_);
        start.reset();
        try {
            if (body) body();
        } catch (...) {
            // Nothing crosses the thread boundary; owners observe failure through their own state.
            outcome = Outcome::Threw;
        }
        try {
            body = nullptr;  // captures (e.g. the owner's shared_ptr) are released here, inside the module
        } catch (...) {
            outcome = Outcome::Threw;
        }
    }
    return outcome;
}

}  // namespace motchi::core
