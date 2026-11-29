// Reference A: native/src/ui/input.h (SHA-256 b5182649b27e187bc4c19c8e922a83e8e97cbc1c5c66cb99114ebf349db8d9a6).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
// UI key IDs retain the SDL physical-key numbering used by the settings model.
#include <cstdint>
#include <optional>
#include <string>

#include "motchi/core/geometry.h"
#include "motchi/runtime_v1.h"

namespace motchi::ui {

namespace mods {
constexpr uint16_t Shift = 0x0003;
constexpr uint16_t Ctrl = 0x00C0;
constexpr uint16_t Alt = 0x0300;
constexpr uint16_t Super = 0x0C00;
}  // namespace mods

namespace keys {
constexpr int None = 0;
constexpr int A = 4, C = 6, F = 9, V = 25, X = 27, Y = 28, Z = 29;
constexpr int Return = 40, Escape = 41, Backspace = 42, Tab = 43, Space = 44;
constexpr int F1 = 58, F12 = 69;
constexpr int Insert = 73, Home = 74, PageUp = 75, Delete = 76, End = 77, PageDown = 78;
constexpr int Right = 79, Left = 80, Down = 81, Up = 82;
constexpr int KpEnter = 88;
constexpr int LCtrl = 224, LShift = 225, LAlt = 226, LGui = 227, RCtrl = 228, RShift = 229, RAlt = 230, RGui = 231;
constexpr int Max = 512;
}  // namespace keys

enum class MouseButton : uint8_t { Left = 1, Middle = 2, Right = 3, X1 = 4, X2 = 5 };

struct MouseEvent {
    Vec2 pos;
    MouseButton button = MouseButton::Left;
    uint16_t mods = 0;
};

struct WheelEvent {
    float detents = 0;
    std::optional<Vec2> pos;  // Viewport pixels. Absent coordinates use the last pointer position.
};

struct KeyEvent {
    int key = 0;
    uint16_t mods = 0;
    bool repeat = false;
    [[nodiscard]] bool ctrl() const { return (mods & mods::Ctrl) != 0; }
    [[nodiscard]] bool shift() const { return (mods & mods::Shift) != 0; }
};

// Human readable key name ("R SHIFT", "F5", "A"); "NONE" for 0.
std::string keyName(int scancode);
[[nodiscard]] bool isModifierKey(int scancode);
[[nodiscard]] int keyFromSet1(uint32_t scan);
[[nodiscard]] uint16_t modifiersFromRuntime(uint16_t modifiers);

}  // namespace motchi::ui
