// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include "motchi/platform/win32.h"
#include "motchi/ui/platform.h"

namespace motchi::host {
class Clipboard final : public ui::Clipboard {
public:
    void setOwner(HWND owner) noexcept { owner_ = owner; }

private:
    size_t readUtf8(std::span<char> buffer) override;
    bool writeUtf8(std::string_view text) override;
    HWND owner_ = nullptr;  // The overlay-owned window, on the render thread.
};
}  // namespace motchi::host
