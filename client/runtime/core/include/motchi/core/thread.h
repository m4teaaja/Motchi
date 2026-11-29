// Provenance: reference A native/src/core/thread.h (SHA-256 205a0da470dfa62b963745121c3781273c7ca379090307800e00df08c94b82c6)
// and thread.cpp (SHA-256 dca7b2d997b3d4c4d4c6c4fbd42d9aad501e4294f48500d133395877a7aa17ca), adapted (S02, steward
// grant LD-07): only the portable half of A's pinned thread start lives here, the start record that owns
// the body, swallows exceptions and destroys every capture before the platform entry releases its module
// pin. The Windows entry (GetModuleHandleExW pin, CreateThread, FreeLibraryAndExitThread) is in
// client/runtime/overlay (motchi/overlay/pinned_thread.h) because runtime.core must not include windows.h.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace motchi::core {

class ThreadStart {
public:
    using Body = std::function<void()>;
    enum class Outcome { Completed, Threw };

    // nullptr when the record cannot be allocated; never throws.
    [[nodiscard]] static std::unique_ptr<ThreadStart> make(Body body, std::string_view name) noexcept;

    ThreadStart(const ThreadStart&) = delete;
    ThreadStart& operator=(const ThreadStart&) = delete;
    ~ThreadStart();

    [[nodiscard]] const std::string& name() const noexcept { return name_; }

    // Opaque platform value carried from the starter to the thread entry (A: the pinned HMODULE).
    void* platformToken = nullptr;

    // Runs the body exactly once on the calling thread. No exception escapes. The record, the body and
    // everything the body captured are destroyed before this returns, so the caller may release a module pin
    // immediately afterwards (no code or capture of the module runs after that point).
    static Outcome run(std::unique_ptr<ThreadStart> start) noexcept;

private:
    ThreadStart() = default;
    Body body_;
    std::string name_;
};

}  // namespace motchi::core
