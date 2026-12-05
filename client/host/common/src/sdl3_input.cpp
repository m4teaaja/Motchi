// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/host/sdl3_input.h"

#include <algorithm>
#include <cmath>

namespace motchi::host::sdl3 {
namespace {

struct UsageToSet1 {
    uint8_t usage;   // USB HID keyboard usage (equal to SDL_Scancode for these keys)
    uint16_t code;   // PS/2 scan code set 1 make code; 0xE0xx for extended keys
};

// Standard USB HID keyboard usage to set-1 make codes, taken from the PS/2 set-1 table.
// Pause (0x48) and PrintScreen (0x46) are multi-byte in set 1 and are left out. So are the keys that have no
// standard set-1 code: Keypad =, Keypad comma, F13 to F24, Power and International/Lang keys.
constexpr UsageToSet1 kPairs[] = {
    // letters
    {0x04, 0x1E}, {0x05, 0x30}, {0x06, 0x2E}, {0x07, 0x20}, {0x08, 0x12}, {0x09, 0x21}, {0x0A, 0x22},
    {0x0B, 0x23}, {0x0C, 0x17}, {0x0D, 0x24}, {0x0E, 0x25}, {0x0F, 0x26}, {0x10, 0x32}, {0x11, 0x31},
    {0x12, 0x18}, {0x13, 0x19}, {0x14, 0x10}, {0x15, 0x13}, {0x16, 0x1F}, {0x17, 0x14}, {0x18, 0x16},
    {0x19, 0x2F}, {0x1A, 0x11}, {0x1B, 0x2D}, {0x1C, 0x15}, {0x1D, 0x2C},
    // digit row
    {0x1E, 0x02}, {0x1F, 0x03}, {0x20, 0x04}, {0x21, 0x05}, {0x22, 0x06}, {0x23, 0x07}, {0x24, 0x08},
    {0x25, 0x09}, {0x26, 0x0A}, {0x27, 0x0B},
    // main block
    {0x28, 0x1C}, {0x29, 0x01}, {0x2A, 0x0E}, {0x2B, 0x0F}, {0x2C, 0x39}, {0x2D, 0x0C}, {0x2E, 0x0D},
    {0x2F, 0x1A}, {0x30, 0x1B}, {0x31, 0x2B}, {0x33, 0x27}, {0x34, 0x28}, {0x35, 0x29}, {0x36, 0x33},
    {0x37, 0x34}, {0x38, 0x35}, {0x39, 0x3A}, {0x64, 0x56},
    // function keys
    {0x3A, 0x3B}, {0x3B, 0x3C}, {0x3C, 0x3D}, {0x3D, 0x3E}, {0x3E, 0x3F}, {0x3F, 0x40}, {0x40, 0x41},
    {0x41, 0x42}, {0x42, 0x43}, {0x43, 0x44}, {0x44, 0x57}, {0x45, 0x58},
    // lock and navigation (navigation is extended)
    {0x47, 0x46}, {0x49, 0xE052}, {0x4A, 0xE047}, {0x4B, 0xE049}, {0x4C, 0xE053}, {0x4D, 0xE04F},
    {0x4E, 0xE051}, {0x4F, 0xE04D}, {0x50, 0xE04B}, {0x51, 0xE050}, {0x52, 0xE048},
    // keypad (the plain forms of the keys above, without the extended prefix where set 1 has one)
    {0x53, 0x45}, {0x54, 0xE035}, {0x55, 0x37}, {0x56, 0x4A}, {0x57, 0x4E}, {0x58, 0xE01C}, {0x59, 0x4F},
    {0x5A, 0x50}, {0x5B, 0x51}, {0x5C, 0x4B}, {0x5D, 0x4C}, {0x5E, 0x4D}, {0x5F, 0x47}, {0x60, 0x48},
    {0x61, 0x49}, {0x62, 0x52}, {0x63, 0x53},
    // application key
    {0x65, 0xE05D},
    // modifiers: left and right keys have distinct codes
    {0xE0, 0x1D}, {0xE1, 0x2A}, {0xE2, 0x38}, {0xE3, 0xE05B}, {0xE4, 0xE01D}, {0xE5, 0x36}, {0xE6, 0xE038},
    {0xE7, 0xE05C},
};

constexpr std::array<uint16_t, 256> buildSet1Table() noexcept {
    std::array<uint16_t, 256> table{};
    for (const auto& pair : kPairs) table[pair.usage] = pair.code;
    return table;
}

// Index is the SDL scancode (HID usage). Zero means unmapped; set-1 never uses 0x00.
constexpr std::array<uint16_t, 256> kSet1 = buildSet1Table();

uint16_t mapModifiers(uint16_t mod) noexcept {
    uint16_t out = 0;
    if (mod & (kKmodLShift | kKmodRShift)) out |= MOTCHI_RT_MOD_SHIFT;
    if (mod & (kKmodLCtrl | kKmodRCtrl)) out |= MOTCHI_RT_MOD_CTRL;
    if (mod & (kKmodLAlt | kKmodRAlt)) out |= MOTCHI_RT_MOD_ALT;
    if (mod & (kKmodLGui | kKmodRGui)) out |= MOTCHI_RT_MOD_SUPER;
    return out;
}

// Maps SDL's button number to the Runtime V1 numbering (1 left, 2 right, 3 middle, 4, 5). 0 means unmapped.
uint32_t mapButton(uint8_t button) noexcept {
    switch (button) {
    case kSdlButtonLeft: return 1;
    case kSdlButtonRight: return 2;
    case kSdlButtonMiddle: return 3;
    case kSdlButtonX1: return 4;
    case kSdlButtonX2: return 5;
    default: return 0;
    }
}

// Normalizes one client-area coordinate to [0, 1]. Non-finite values and non-positive sizes are invalid.
bool normalize(float coordinate, int32_t size, float& out) noexcept {
    if (!std::isfinite(coordinate) || size <= 0) return false;
    out = std::clamp(coordinate / static_cast<float>(size), 0.0f, 1.0f);
    return true;
}

bool normalizePosition(const PointerFact& pointer, motchi_rt_input_event& event) noexcept {
    return normalize(pointer.x, pointer.windowWidth, event.x) &&
           normalize(pointer.y, pointer.windowHeight, event.y);
}

Translation emitOne(const motchi_rt_input_event& event) noexcept {
    Translation result;
    result.outcome = Outcome::Emitted;
    result.count = 1;
    result.events[0] = event;
    return result;
}

Translation invalid() noexcept {
    Translation result;
    result.outcome = Outcome::Invalid;
    return result;
}

// Strict decoder for one scalar at index i. Rejects overlong forms, surrogates, values above U+10FFFF,
// U+0000, stray or truncated continuation bytes. On success advances i past the scalar.
bool decodeScalar(std::string_view text, size_t& i, uint32_t& scalar) noexcept {
    const auto lead = static_cast<uint8_t>(text[i]);
    if (lead < 0x80) {
        if (lead == 0) return false;
        scalar = lead;
        i += 1;
        return true;
    }
    size_t length = 0;
    uint32_t minimum = 0;
    if ((lead & 0xE0) == 0xC0) {
        length = 2;
        scalar = lead & 0x1Fu;
        minimum = 0x80;
    } else if ((lead & 0xF0) == 0xE0) {
        length = 3;
        scalar = lead & 0x0Fu;
        minimum = 0x800;
    } else if ((lead & 0xF8) == 0xF0) {
        length = 4;
        scalar = lead & 0x07u;
        minimum = 0x10000;
    } else {
        return false;
    }
    if (text.size() - i < length) return false;
    for (size_t k = 1; k < length; ++k) {
        const auto continuation = static_cast<uint8_t>(text[i + k]);
        if ((continuation & 0xC0) != 0x80) return false;
        scalar = (scalar << 6) | (continuation & 0x3Fu);
    }
    if (scalar < minimum || scalar > 0x10FFFF || (scalar >= 0xD800 && scalar <= 0xDFFF)) return false;
    i += length;
    return true;
}

}  // namespace

int32_t WheelAccumulator::add(uint32_t axis, double notches) noexcept {
    // An axis with no input stays silent and keeps its residue. It never emits against a zero delta.
    if (notches == 0.0) return 0;
    const double total = residual_[axis] + notches * static_cast<double>(kWheelUnitsPerNotch);
    // Round to nearest, ties to even (the default FE_TONEAREST mode), so 7.5 and -7.5 are symmetric.
    const double whole = std::nearbyint(total);
    residual_[axis] = total - whole;
    return static_cast<int32_t>(whole);
}

void WheelAccumulator::reset() noexcept { residual_ = {}; }

Translation translateKey(const KeyFact& fact) noexcept {
    if (fact.scancode >= kSet1.size() || kSet1[fact.scancode] == 0) return {};
    motchi_rt_input_event event{};
    event.kind = MOTCHI_RT_INPUT_KEY;
    event.modifiers = mapModifiers(fact.mod);
    event.code = kSet1[fact.scancode];
    event.value = !fact.down ? 0 : fact.repeat ? 2 : 1;
    event.timestamp_ns = fact.timestampNs;
    return emitOne(event);
}

Translation translateMotion(const MotionFact& fact) noexcept {
    motchi_rt_input_event event{};
    event.kind = MOTCHI_RT_INPUT_MOUSE_MOVE;
    event.modifiers = mapModifiers(fact.mod);
    event.timestamp_ns = fact.timestampNs;
    if (!normalizePosition(fact.pointer, event)) return invalid();
    return emitOne(event);
}

Translation translateButton(const ButtonFact& fact) noexcept {
    const uint32_t code = mapButton(fact.button);
    if (code == 0) return {};
    motchi_rt_input_event event{};
    event.kind = MOTCHI_RT_INPUT_MOUSE_BUTTON;
    event.modifiers = mapModifiers(fact.mod);
    event.code = code;
    event.value = fact.down ? 1 : 0;
    event.timestamp_ns = fact.timestampNs;
    if (!normalizePosition(fact.pointer, event)) {
        // A release must reach the runtime so a consumed make gets its break (CE-10). Like desktop.cpp, unusable
        // geometry falls back to (0, 0). A make with unusable geometry is still rejected.
        if (fact.down) return invalid();
        event.x = 0.0f;
        event.y = 0.0f;
    }
    return emitOne(event);
}

Translation translateWheel(const WheelFact& fact, WheelAccumulator& accumulator) noexcept {
    if (!std::isfinite(fact.x) || !std::isfinite(fact.y)) return invalid();
    if (std::fabs(static_cast<double>(fact.x)) > kMaxWheelNotches ||
        std::fabs(static_cast<double>(fact.y)) > kMaxWheelNotches)
        return invalid();
    motchi_rt_input_event position{};
    if (!normalizePosition(fact.pointer, position)) return invalid();

    // Undo SDL's natural-scrolling inversion, then accumulate. Vertical is emitted before horizontal.
    const double sign = fact.flipped ? -1.0 : 1.0;
    const int32_t vertical = accumulator.add(WheelAccumulator::kVertical, sign * static_cast<double>(fact.y));
    const int32_t horizontal = accumulator.add(WheelAccumulator::kHorizontal, sign * static_cast<double>(fact.x));

    Translation result;
    result.outcome = Outcome::Pending;
    const int32_t values[2] = {vertical, horizontal};
    for (uint32_t axis = 0; axis < 2; ++axis) {
        if (values[axis] == 0) continue;
        motchi_rt_input_event event = position;
        event.kind = MOTCHI_RT_INPUT_WHEEL;
        event.modifiers = mapModifiers(fact.mod);
        event.code = axis;
        event.value = values[axis];
        event.timestamp_ns = fact.timestampNs;
        result.events[result.count++] = event;
    }
    if (result.count > 0) result.outcome = Outcome::Emitted;
    return result;
}

TextTranslation translateText(const TextFact& fact, std::array<motchi_rt_input_event, kMaxTextEvents>& out) noexcept {
    if (fact.utf8.empty()) return {};
    if (fact.utf8.size() > kMaxTextBytes) return {Outcome::Invalid, 0};
    // Validate the whole fact first, so a bad byte later in the string rejects everything.
    size_t count = 0;
    size_t i = 0;
    std::array<motchi_rt_input_event, kMaxTextEvents> staged{};
    while (i < fact.utf8.size()) {
        uint32_t scalar = 0;
        if (!decodeScalar(fact.utf8, i, scalar)) return {Outcome::Invalid, 0};
        motchi_rt_input_event event{};
        event.kind = MOTCHI_RT_INPUT_TEXT;
        event.modifiers = mapModifiers(fact.mod);
        event.code = scalar;
        event.timestamp_ns = fact.timestampNs;
        staged[count++] = event;  // count <= bytes <= kMaxTextEvents
    }
    for (size_t k = 0; k < count; ++k) out[k] = staged[k];
    return {Outcome::Emitted, count};
}

}  // namespace motchi::host::sdl3
