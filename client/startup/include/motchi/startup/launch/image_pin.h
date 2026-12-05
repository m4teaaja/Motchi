// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "motchi/platform/win32.h"
#include "motchi/startup/controller.h"

namespace motchi::startup::launch {

namespace detail {
class Handle final {
public:
    Handle() = default;
    explicit Handle(HANDLE value) noexcept : value_(value) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value_(std::exchange(other.value_, INVALID_HANDLE_VALUE)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            reset();
            value_ = std::exchange(other.value_, INVALID_HANDLE_VALUE);
        }
        return *this;
    }
    [[nodiscard]] HANDLE get() const noexcept { return value_; }
    [[nodiscard]] HANDLE release() noexcept { return std::exchange(value_, INVALID_HANDLE_VALUE); }
    [[nodiscard]] explicit operator bool() const noexcept {
        return value_ != INVALID_HANDLE_VALUE && value_ != nullptr;
    }
private:
    void reset() noexcept {
        if (value_ != INVALID_HANDLE_VALUE && value_ != nullptr) CloseHandle(value_);
        value_ = INVALID_HANDLE_VALUE;
    }
    HANDLE value_ = INVALID_HANDLE_VALUE;
};
}  // namespace detail

// Retains the exact staging file and every pathname ancestor used to reach it.
// A caller must keep this object alive through suspended process creation and
// the bounded pre-resume identity check. The staging root is a shell-owned,
// fixed QA path; no path comes from service metadata.
class VerifiedImagePin final {
public:
    VerifiedImagePin() = default;
    VerifiedImagePin(const VerifiedImagePin&) = delete;
    VerifiedImagePin& operator=(const VerifiedImagePin&) = delete;
    VerifiedImagePin(VerifiedImagePin&&) noexcept = default;
    VerifiedImagePin& operator=(VerifiedImagePin&&) noexcept = default;

    [[nodiscard]] static bool open(std::wstring_view stagingRoot, const VerifiedHandoff& handoff,
                                   VerifiedImagePin& out) noexcept;
    // Pins an adjacent, fixed installed helper image by independently enrolled
    // digest and size. The caller derives imagePath from the shell module path.
    [[nodiscard]] static bool openFixedImage(std::wstring_view imagePath,
                                             const std::array<uint8_t, 32>& digest,
                                             uint64_t size, VerifiedImagePin& out) noexcept;
    [[nodiscard]] HANDLE imageHandle() const noexcept { return image_.get(); }
    [[nodiscard]] std::wstring_view imagePath() const noexcept { return imagePath_; }
    [[nodiscard]] std::wstring_view stagingRoot() const noexcept { return stagingRoot_; }
    // Called only after the exact staged runtime process has exited. Deletes
    // the pinned runtime.part and its digest directory, leaving the staging
    // root and all of its other entries untouched.
    [[nodiscard]] bool retireStagedImage() noexcept;

private:
    std::vector<detail::Handle> ancestors_;
    detail::Handle image_;
    std::wstring imagePath_;
    std::wstring stagingRoot_;
    // Identities recorded from the pinned handles before the first removal
    // attempt, so a failed attempt can be repeated after the pins are gone.
    BY_HANDLE_FILE_INFORMATION retiringImage_{};
    BY_HANDLE_FILE_INFORMATION retiringDirectory_{};
    bool retiring_ = false;
    bool imageRemoved_ = false;
    bool directoryReleased_ = false;
};

}  // namespace motchi::startup::launch
