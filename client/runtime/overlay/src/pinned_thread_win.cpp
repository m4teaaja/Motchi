// Provenance: reference A native/src/core/thread.cpp (SHA-256 dca7b2d997b3d4c4d4c6c4fbd42d9aad501e4294f48500d133395877a7aa17ca),
// adapted (S02): the module pin (GetModuleHandleExW from the entry's address, skipped for the executable),
// CreateThread and FreeLibraryAndExitThread are A's; the body handling moved to motchi::core::ThreadStart.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/overlay/pinned_thread.h"

#include <string>
#include <utility>

#include "motchi/core/thread.h"
#include "motchi/platform/utf16.h"

namespace motchi::overlay {
namespace {

DWORD WINAPI pinnedEntry(void* param) {
    std::unique_ptr<core::ThreadStart> start(static_cast<core::ThreadStart*>(param));
    const auto module = static_cast<HMODULE>(start->platformToken);
    if (!start->name().empty()) {
        const std::wstring wide = utf::toWide(start->name());
        SetThreadDescription(GetCurrentThread(), wide.c_str());
    }
    // The body and its captures (e.g. the owner's shared_ptr) are destroyed inside run(), while the code is
    // still loaded.
    core::ThreadStart::run(std::move(start));
    if (module) FreeLibraryAndExitThread(module, 0);
    return 0;
}

}  // namespace

PinnedThread PinnedThread::start(std::function<void()> fn, std::string_view name, size_t stackBytes) {
    PinnedThread t;
    std::unique_ptr<core::ThreadStart> start = core::ThreadStart::make(std::move(fn), name);
    if (!start) return t;
    // Pin the module that contains this code (a DLL; in an executable no pin is needed).
    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&pinnedEntry), &self) &&
        self == GetModuleHandleW(nullptr)) {
        FreeLibrary(self);
        self = nullptr;
    }
    start->platformToken = self;
    DWORD id = 0;
    HANDLE h = CreateThread(nullptr, stackBytes, &pinnedEntry, start.get(), 0, &id);
    if (!h) {
        if (self) FreeLibrary(self);
        return t;  // `start` (and the body) is destroyed here, on the caller's thread
    }
    (void)start.release();  // owned by the thread now
    t.handle_.reset(h);
    t.id_ = id;
    t.pinned_ = self != nullptr;
    return t;
}

bool PinnedThread::exited() const { return !handle_ || WaitForSingleObject(handle_.get(), 0) == WAIT_OBJECT_0; }

bool PinnedThread::join(uint32_t timeoutMs) const {
    return !handle_ || WaitForSingleObject(handle_.get(), timeoutMs) == WAIT_OBJECT_0;
}

}  // namespace motchi::overlay
