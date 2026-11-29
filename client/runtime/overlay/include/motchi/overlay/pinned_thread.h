// Provenance: reference A native/src/core/thread.h (SHA-256 205a0da470dfa62b963745121c3781273c7ca379090307800e00df08c94b82c6),
// adapted (S02): the Windows half of A's startPinnedThread on top of the portable motchi::core::ThreadStart.
// Kept here because runtime.core may not include windows.h; proposed for client/platform/windows in the S02
// handoff.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>

#include "motchi/platform/unique_handle.h"
#include "motchi/platform/win32.h"

namespace motchi::overlay {

// A thread that pins the module (DLL) containing this code until `fn` and everything it captured have been
// destroyed; the thread then ends with FreeLibraryAndExitThread. An owner may therefore stop waiting for a
// stuck thread without the code being unloaded underneath it (Runtime V1 "no unload while active"). In an
// executable no pin is needed and none is taken. Exceptions never escape `fn`.
class PinnedThread {
public:
    PinnedThread() = default;
    PinnedThread(PinnedThread&&) noexcept = default;
    PinnedThread& operator=(PinnedThread&&) noexcept = default;
    PinnedThread(const PinnedThread&) = delete;
    PinnedThread& operator=(const PinnedThread&) = delete;
    // Never joins: closing the handle does not stop or detach anything the thread still owns.
    ~PinnedThread() = default;

    // Empty (valid() == false) on failure; `fn` is then destroyed on the calling thread.
    [[nodiscard]] static PinnedThread start(std::function<void()> fn, std::string_view name,
                                            size_t stackBytes = 256 * 1024);

    [[nodiscard]] bool valid() const { return static_cast<bool>(handle_); }
    // True once the thread has terminated (immediately true for an empty object).
    [[nodiscard]] bool exited() const;
    // Waits at most `timeoutMs` for the thread to terminate.
    [[nodiscard]] bool join(uint32_t timeoutMs) const;
    [[nodiscard]] DWORD id() const { return id_; }
    // True when the code runs from a DLL that this thread pinned.
    [[nodiscard]] bool pinnedModule() const { return pinned_; }
    [[nodiscard]] HANDLE handle() const { return handle_.get(); }

private:
    UniqueHandle handle_;
    DWORD id_ = 0;
    bool pinned_ = false;
};

}  // namespace motchi::overlay
