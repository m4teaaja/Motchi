// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once

// Pure translation from SDL3 input facts to Runtime V1 input events.
//
// The facts below are plain values that mirror what SDL3 reports. This header does not include SDL, does not
// call any window or input API and keeps no global state. Every function is noexcept, does not throw and does
// not allocate. The caller fills a fact from an SDL event and submits the result through Session::input.
//
// SDL3 conventions mirrored here (public SDL3 headers):
//   - SDL_Scancode values are USB HID keyboard usage ids (page 0x07).
//   - SDL_Keymod is a 16-bit mask. The left and right bits are separate.
//   - Mouse buttons are 1 left, 2 middle, 3 right, 4 X1, 5 X2.
//   - Wheel deltas are in notches, positive x to the right and positive y away from the user. When the
//     direction is flipped (natural scrolling), SDL has already inverted both values.
//
// The capture epoch is not set here. Session::input stamps it.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "motchi/runtime_v1.h"

namespace motchi::host::sdl3 {

// SDL_Keymod bits, from SDL_keycode.h.
inline constexpr uint16_t kKmodLShift = 0x0001;
inline constexpr uint16_t kKmodRShift = 0x0002;
inline constexpr uint16_t kKmodLCtrl = 0x0040;
inline constexpr uint16_t kKmodRCtrl = 0x0080;
inline constexpr uint16_t kKmodLAlt = 0x0100;
inline constexpr uint16_t kKmodRAlt = 0x0200;
inline constexpr uint16_t kKmodLGui = 0x0400;
inline constexpr uint16_t kKmodRGui = 0x0800;

// SDL mouse button numbers.
inline constexpr uint8_t kSdlButtonLeft = 1;
inline constexpr uint8_t kSdlButtonMiddle = 2;
inline constexpr uint8_t kSdlButtonRight = 3;
inline constexpr uint8_t kSdlButtonX1 = 4;
inline constexpr uint8_t kSdlButtonX2 = 5;

// Maximum UTF-8 bytes accepted for one text fact. Each scalar takes at least one byte, so this is also the
// maximum number of TEXT events one fact can produce.
inline constexpr size_t kMaxTextBytes = 64;
inline constexpr size_t kMaxTextEvents = kMaxTextBytes;

// Largest wheel delta accepted in one fact, in notches. Larger values are Invalid, not clamped.
inline constexpr double kMaxWheelNotches = 1024.0;

// Runtime V1 wheel unit: 120 per notch.
inline constexpr int32_t kWheelUnitsPerNotch = 120;

struct KeyFact {
    uint32_t scancode = 0;  // SDL_Scancode (USB HID keyboard usage id)
    bool down = false;
    bool repeat = false;    // only meaningful while down
    uint16_t mod = 0;       // SDL_Keymod bits in effect
    uint64_t timestampNs = 0;
};

// Pointer position in window coordinates, with the window size those coordinates are relative to.
struct PointerFact {
    float x = 0.0f;
    float y = 0.0f;
    int32_t windowWidth = 0;
    int32_t windowHeight = 0;
};

struct MotionFact {
    PointerFact pointer;
    uint16_t mod = 0;
    uint64_t timestampNs = 0;
};

struct ButtonFact {
    PointerFact pointer;
    uint8_t button = 0;  // SDL button number, 1..5
    bool down = false;
    uint16_t mod = 0;
    uint64_t timestampNs = 0;
};

struct WheelFact {
    PointerFact pointer;  // mouse_x / mouse_y of the SDL wheel event
    float x = 0.0f;       // horizontal notches, positive to the right
    float y = 0.0f;       // vertical notches, positive away from the user
    bool flipped = false; // SDL_MOUSEWHEEL_FLIPPED: both deltas are already inverted
    uint16_t mod = 0;
    uint64_t timestampNs = 0;
};

struct TextFact {
    std::string_view utf8;  // UTF-8 as delivered by SDL; not NUL-terminated
    uint16_t mod = 0;
    uint64_t timestampNs = 0;
};

enum class Outcome : uint8_t {
    Emitted,   // one or more events were written
    Pending,   // a wheel delta was accumulated; no whole 1/120 unit is ready yet
    Unmapped,  // no Runtime V1 equivalent: unknown scancode or button, or empty text
    Invalid,   // non-finite coordinate, non-positive window size, bad UTF-8, U+0000, or oversized input
};

// Result of a single non-text translation. Events are valid only up to count. Only the wheel can produce two
// events (vertical first, then horizontal). Every other translation produces at most one.
struct Translation {
    Outcome outcome = Outcome::Unmapped;
    uint8_t count = 0;
    std::array<motchi_rt_input_event, 2> events{};
};

struct TextTranslation {
    Outcome outcome = Outcome::Unmapped;
    size_t count = 0;  // valid entries written to the caller's array
};

// Carries fractional wheel deltas between events, per axis, in 1/120 notch units. Each non-zero call rounds the
// total to the nearest unit, ties to even, and keeps the residual, which stays within [-0.5, 0.5]. The error
// therefore stays bounded and does not grow with the number of events. A zero delta emits nothing and leaves the
// residual untouched, so an idle axis never emits against its own zero input. Reset it when the wheel state is
// lost, such as on a focus change or a session restart.
class WheelAccumulator {
public:
    static constexpr uint32_t kVertical = 0;
    static constexpr uint32_t kHorizontal = 1;

    // Adds notches to the axis and returns the whole units to emit (may be 0). axis must be kVertical or
    // kHorizontal. The caller has already checked that notches is finite and within kMaxWheelNotches.
    [[nodiscard]] int32_t add(uint32_t axis, double notches) noexcept;
    void reset() noexcept;

private:
    std::array<double, 2> residual_{};
};

// Translates a key fact to a KEY event. Unmapped scancodes, including Pause and PrintScreen (multi-byte in
// set 1), produce no event.
[[nodiscard]] Translation translateKey(const KeyFact& fact) noexcept;

// Translates a pointer move to a MOUSE_MOVE event with normalized, clamped coordinates.
[[nodiscard]] Translation translateMotion(const MotionFact& fact) noexcept;

// Translates a button change to a MOUSE_BUTTON event. Buttons 2 and 3 are swapped to the Runtime V1 numbering.
// A release with unusable geometry (zero or negative window size, non-finite position) is still emitted, at
// (0, 0), so the runtime can pair it with its consumed make (CE-10). A make with unusable geometry is Invalid.
[[nodiscard]] Translation translateButton(const ButtonFact& fact) noexcept;

// Translates a wheel fact to up to two WHEEL events. The flipped flag is undone first, then the deltas are
// added to the accumulator.
[[nodiscard]] Translation translateWheel(const WheelFact& fact, WheelAccumulator& accumulator) noexcept;

// Translates UTF-8 text to one TEXT event per Unicode scalar value, in order. The whole fact is rejected
// (Invalid, count 0) if any byte is invalid, a scalar is U+0000, a surrogate or above U+10FFFF, or the text
// is longer than kMaxTextBytes.
[[nodiscard]] TextTranslation translateText(const TextFact& fact,
                                            std::array<motchi_rt_input_event, kMaxTextEvents>& out) noexcept;

}  // namespace motchi::host::sdl3
