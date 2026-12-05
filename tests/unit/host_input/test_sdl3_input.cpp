// Translation of SDL3 input facts to Runtime V1 events (client/host/common sdl3_input). Expected set-1 codes are
// written from the PS/2 set-1 table and the USB HID keyboard usage table, not from the implementation.
// Copyright (c) 2026 The Motchi authors. MIT License.
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "motchi/host/sdl3_input.h"
#include "../model/motchi_test.h"

using namespace motchi::host::sdl3;

namespace {

constexpr uint64_t kStamp = 987654321u;
constexpr float kTolerance = 1e-6f;
constexpr float kInf = std::numeric_limits<float>::infinity();
constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

// String literal with its exact byte length, so embedded NUL bytes are kept.
template <size_t N>
std::string_view lit(const char (&s)[N]) {
    return {s, N - 1};
}

Translation keyOf(uint32_t scancode, bool down = true, bool repeat = false, uint16_t mod = 0) {
    return translateKey(KeyFact{scancode, down, repeat, mod, kStamp});
}

PointerFact pointerAt(float x, float y, int32_t width = 800, int32_t height = 600) {
    return PointerFact{x, y, width, height};
}

bool isKey(const Translation& t, uint32_t code, int32_t value) {
    return t.outcome == Outcome::Emitted && t.count == 1 && t.events[0].kind == MOTCHI_RT_INPUT_KEY &&
           t.events[0].code == code && t.events[0].value == value;
}

// Ignored and rejected facts must produce no event and must say which way.
bool silent(const Translation& t, Outcome outcome) { return t.outcome == outcome && t.count == 0; }
bool silent(const TextTranslation& t, Outcome outcome) { return t.outcome == outcome && t.count == 0; }

bool nearly(float a, float b) { return std::fabs(a - b) <= kTolerance; }

struct KeyRow {
    uint32_t usage;
    uint32_t set1;
};

}  // namespace

// The translation is pure: noexcept, no throw, no allocation (no std containers in the public API).
static_assert(noexcept(translateKey(KeyFact{})));
static_assert(noexcept(translateMotion(MotionFact{})));
static_assert(noexcept(translateButton(ButtonFact{})));
static_assert(noexcept(translateWheel(WheelFact{}, std::declval<WheelAccumulator&>())));
static_assert(std::is_trivially_copyable_v<motchi_rt_input_event>);

TEST_CASE("host_input: letters and digits map to set-1 make codes") {
    // PS/2 set-1: A 1E B 30 C 2E D 20 E 12 F 21 G 22 H 23 I 17 J 24 K 25 L 26 M 32 N 31 O 18 P 19 Q 10 R 13
    //             S 1F T 14 U 16 V 2F W 11 X 2D Y 15 Z 2C
    constexpr KeyRow letters[] = {
        {0x04, 0x1E}, {0x05, 0x30}, {0x06, 0x2E}, {0x07, 0x20}, {0x08, 0x12}, {0x09, 0x21}, {0x0A, 0x22},
        {0x0B, 0x23}, {0x0C, 0x17}, {0x0D, 0x24}, {0x0E, 0x25}, {0x0F, 0x26}, {0x10, 0x32}, {0x11, 0x31},
        {0x12, 0x18}, {0x13, 0x19}, {0x14, 0x10}, {0x15, 0x13}, {0x16, 0x1F}, {0x17, 0x14}, {0x18, 0x16},
        {0x19, 0x2F}, {0x1A, 0x11}, {0x1B, 0x2D}, {0x1C, 0x15}, {0x1D, 0x2C},
    };
    for (const auto& row : letters) CHECK(isKey(keyOf(row.usage), row.set1, 1));

    // Digit row: 1 02 ... 9 0A, 0 0B
    constexpr KeyRow digits[] = {{0x1E, 0x02}, {0x1F, 0x03}, {0x20, 0x04}, {0x21, 0x05}, {0x22, 0x06},
                                 {0x23, 0x07}, {0x24, 0x08}, {0x25, 0x09}, {0x26, 0x0A}, {0x27, 0x0B}};
    for (const auto& row : digits) CHECK(isKey(keyOf(row.usage), row.set1, 1));
}

TEST_CASE("host_input: function keys and main block") {
    constexpr KeyRow rows[] = {
        {0x3A, 0x3B}, {0x3B, 0x3C}, {0x3C, 0x3D}, {0x3D, 0x3E}, {0x3E, 0x3F}, {0x3F, 0x40},
        {0x40, 0x41}, {0x41, 0x42}, {0x42, 0x43}, {0x43, 0x44}, {0x44, 0x57}, {0x45, 0x58},  // F1..F12
        {0x28, 0x1C}, {0x29, 0x01}, {0x2A, 0x0E}, {0x2B, 0x0F}, {0x2C, 0x39},               // Enter Esc BS Tab Space
        {0x2D, 0x0C}, {0x2E, 0x0D}, {0x2F, 0x1A}, {0x30, 0x1B}, {0x31, 0x2B}, {0x33, 0x27},  // - = [ ] \ ;
        {0x34, 0x28}, {0x35, 0x29}, {0x36, 0x33}, {0x37, 0x34}, {0x38, 0x35}, {0x39, 0x3A},  // ' ` , . / Caps
        {0x64, 0x56},                                                                          // ISO <>
    };
    for (const auto& row : rows) CHECK(isKey(keyOf(row.usage), row.set1, 1));
}

TEST_CASE("host_input: navigation keys are extended and differ from keypad") {
    // Navigation: 0xE0 prefix. Set 1: Insert E052 Home E047 PgUp E049 Delete E053 End E04F PgDn E051
    //             Right E04D Left E04B Down E050 Up E048
    constexpr KeyRow nav[] = {{0x49, 0xE052}, {0x4A, 0xE047}, {0x4B, 0xE049}, {0x4C, 0xE053}, {0x4D, 0xE04F},
                              {0x4E, 0xE051}, {0x4F, 0xE04D}, {0x50, 0xE04B}, {0x51, 0xE050}, {0x52, 0xE048}};
    for (const auto& row : nav) CHECK(isKey(keyOf(row.usage), row.set1, 1));

    // Keypad digits and keys are not extended (7 47, 8 48, 9 49, 4 4B, 5 4C, 6 4D, 1 4F, 2 50, 3 51, 0 52, . 53)
    constexpr KeyRow keypad[] = {{0x5F, 0x47}, {0x60, 0x48}, {0x61, 0x49}, {0x5C, 0x4B}, {0x5D, 0x4C},
                                 {0x5E, 0x4D}, {0x59, 0x4F}, {0x5A, 0x50}, {0x5B, 0x51}, {0x62, 0x52},
                                 {0x63, 0x53}, {0x55, 0x37}, {0x56, 0x4A}, {0x57, 0x4E}, {0x53, 0x45}};
    for (const auto& row : keypad) CHECK(isKey(keyOf(row.usage), row.set1, 1));

    // Extended keypad forms: KP Enter E01C, KP / E035.
    CHECK(isKey(keyOf(0x58), 0xE01C, 1));
    CHECK(isKey(keyOf(0x54), 0xE035, 1));

    // Same low byte, different extended bit: Home (nav) differs from KP 7 (keypad).
    CHECK(keyOf(0x4A).events[0].code != keyOf(0x5F).events[0].code);
    CHECK(keyOf(0x49).events[0].code != keyOf(0x62).events[0].code);  // Insert (E052) vs KP 0 (52)
}

TEST_CASE("host_input: left and right modifier keys have distinct codes") {
    // PS/2 set 1: LCtrl 1D, RCtrl E0 1D, LAlt 38, RAlt E0 38, LShift 2A, RShift 36, LGUI E0 5B, RGUI E0 5C,
    // Application E0 5D.
    CHECK(isKey(keyOf(0xE0), 0x1D, 1));    // LCtrl
    CHECK(isKey(keyOf(0xE4), 0xE01D, 1));  // RCtrl
    CHECK(isKey(keyOf(0xE2), 0x38, 1));    // LAlt
    CHECK(isKey(keyOf(0xE6), 0xE038, 1));  // RAlt
    CHECK(isKey(keyOf(0xE1), 0x2A, 1));    // LShift
    CHECK(isKey(keyOf(0xE5), 0x36, 1));    // RShift
    CHECK(isKey(keyOf(0xE3), 0xE05B, 1));  // LGUI
    CHECK(isKey(keyOf(0xE7), 0xE05C, 1));  // RGUI
    CHECK(isKey(keyOf(0x65), 0xE05D, 1));  // Application
}

TEST_CASE("host_input: key values are up 0, down 1, repeat 2") {
    CHECK(keyOf(0x04, true, false).events[0].value == 1);
    CHECK(keyOf(0x04, true, true).events[0].value == 2);
    CHECK(keyOf(0x04, false, false).events[0].value == 0);
    // A repeat flag on a release still reads as a release.
    CHECK(keyOf(0x04, false, true).events[0].value == 0);
    CHECK(keyOf(0x04).events[0].kind == MOTCHI_RT_INPUT_KEY);
    CHECK(keyOf(0x04).events[0].timestamp_ns == kStamp);
}

TEST_CASE("host_input: modifier bits map left and right to Runtime V1 bits") {
    CHECK(keyOf(0x04, true, false, kKmodLShift).events[0].modifiers == MOTCHI_RT_MOD_SHIFT);
    CHECK(keyOf(0x04, true, false, kKmodRShift).events[0].modifiers == MOTCHI_RT_MOD_SHIFT);
    CHECK(keyOf(0x04, true, false, kKmodLCtrl).events[0].modifiers == MOTCHI_RT_MOD_CTRL);
    CHECK(keyOf(0x04, true, false, kKmodRCtrl).events[0].modifiers == MOTCHI_RT_MOD_CTRL);
    CHECK(keyOf(0x04, true, false, kKmodLAlt).events[0].modifiers == MOTCHI_RT_MOD_ALT);
    CHECK(keyOf(0x04, true, false, kKmodRAlt).events[0].modifiers == MOTCHI_RT_MOD_ALT);
    CHECK(keyOf(0x04, true, false, kKmodLGui).events[0].modifiers == MOTCHI_RT_MOD_SUPER);
    CHECK(keyOf(0x04, true, false, kKmodRGui).events[0].modifiers == MOTCHI_RT_MOD_SUPER);
    // Both shifts together still give one SHIFT bit. Lock bits (NUM 0x1000, CAPS 0x2000) are ignored.
    CHECK(keyOf(0x04, true, false, kKmodLShift | kKmodRShift | 0x3000).events[0].modifiers == MOTCHI_RT_MOD_SHIFT);
    CHECK(keyOf(0x04, true, false, kKmodLShift | kKmodLCtrl).events[0].modifiers ==
          (MOTCHI_RT_MOD_SHIFT | MOTCHI_RT_MOD_CTRL));
    CHECK(keyOf(0x04, true, false, 0).events[0].modifiers == 0);
}

TEST_CASE("host_input: unmapped scancodes produce no event") {
    // Pause and PrintScreen are multi-byte in set 1 (Pause E1 1D 45 ..., PrintScreen E0 2A E0 37 ...).
    // Keypad =, keypad comma, F13 and the non-US hash have no standard set-1 single code.
    constexpr uint32_t unmapped[] = {0x00, 0x32, 0x46, 0x48, 0x66, 0x67, 0x68, 0x73, 0x85, 0xE8, 0xFF, 0x100, 0x1FF};
    for (uint32_t usage : unmapped) CHECK(silent(keyOf(usage), Outcome::Unmapped));
    CHECK(silent(keyOf(std::numeric_limits<uint32_t>::max()), Outcome::Unmapped));
}

TEST_CASE("host_input: mouse buttons use Runtime V1 numbering") {
    auto button = [](uint8_t sdl, bool down) {
        return translateButton(ButtonFact{pointerAt(400.0f, 300.0f), sdl, down, 0, kStamp});
    };
    // SDL 1 left -> 1, SDL 2 middle -> 3, SDL 3 right -> 2, SDL 4 X1 -> 4, SDL 5 X2 -> 5
    const struct {
        uint8_t sdl;
        uint32_t code;
    } rows[] = {{kSdlButtonLeft, 1}, {kSdlButtonMiddle, 3}, {kSdlButtonRight, 2}, {kSdlButtonX1, 4}, {kSdlButtonX2, 5}};
    for (const auto& row : rows) {
        const auto down = button(row.sdl, true);
        CHECK(down.outcome == Outcome::Emitted && down.count == 1);
        CHECK(down.events[0].kind == MOTCHI_RT_INPUT_MOUSE_BUTTON);
        CHECK(down.events[0].code == row.code);
        CHECK(down.events[0].value == 1);
        const auto up = button(row.sdl, false);
        CHECK(up.events[0].value == 0);
        CHECK(nearly(down.events[0].x, 0.5f) && nearly(down.events[0].y, 0.5f));
    }
    CHECK(silent(button(0, true), Outcome::Unmapped));
    CHECK(silent(button(6, true), Outcome::Unmapped));
    CHECK(silent(button(255, false), Outcome::Unmapped));
}

TEST_CASE("host_input: pointer is normalized and clamped to the client area") {
    const auto at = [](float x, float y) { return translateMotion(MotionFact{pointerAt(x, y), 0, kStamp}); };
    const auto centre = at(400.0f, 300.0f);
    CHECK(centre.outcome == Outcome::Emitted && centre.events[0].kind == MOTCHI_RT_INPUT_MOUSE_MOVE);
    CHECK(nearly(centre.events[0].x, 0.5f) && nearly(centre.events[0].y, 0.5f));

    const auto negative = at(-10.0f, -5.0f);
    CHECK(nearly(negative.events[0].x, 0.0f) && nearly(negative.events[0].y, 0.0f));
    const auto beyond = at(900.0f, 700.0f);
    CHECK(nearly(beyond.events[0].x, 1.0f) && nearly(beyond.events[0].y, 1.0f));
    const auto edge = at(800.0f, 600.0f);
    CHECK(nearly(edge.events[0].x, 1.0f) && nearly(edge.events[0].y, 1.0f));
    const auto quarter = at(200.0f, 150.0f);
    CHECK(nearly(quarter.events[0].x, 0.25f) && nearly(quarter.events[0].y, 0.25f));

    // Invalid coordinates and window sizes produce no event.
    CHECK(silent(at(kNaN, 10.0f), Outcome::Invalid));
    CHECK(silent(at(10.0f, kInf), Outcome::Invalid));
    CHECK(silent(at(-kInf, 10.0f), Outcome::Invalid));
    CHECK(silent(translateMotion(MotionFact{pointerAt(10.0f, 10.0f, 0, 600), 0, kStamp}), Outcome::Invalid));
    CHECK(silent(translateMotion(MotionFact{pointerAt(10.0f, 10.0f, 800, -1), 0, kStamp}), Outcome::Invalid));
    CHECK(silent(translateButton(ButtonFact{pointerAt(kNaN, 0.0f), kSdlButtonLeft, true, 0, kStamp}), Outcome::Invalid));
    CHECK(silent(translateButton(ButtonFact{pointerAt(0.0f, 0.0f, 0, 0), kSdlButtonLeft, true, 0, kStamp}),
                 Outcome::Invalid));
}

TEST_CASE("host_input: wheel signs follow Windows (positive away from user, positive right)") {
    WheelAccumulator acc;
    const auto wheel = [&acc](float x, float y, bool flipped = false) {
        acc.reset();
        return translateWheel(WheelFact{pointerAt(400.0f, 300.0f), x, y, flipped, 0, kStamp}, acc);
    };
    auto up = wheel(0.0f, 1.0f);
    CHECK(up.outcome == Outcome::Emitted && up.count == 1);
    CHECK(up.events[0].kind == MOTCHI_RT_INPUT_WHEEL && up.events[0].code == 0 && up.events[0].value == 120);
    CHECK(nearly(up.events[0].x, 0.5f) && nearly(up.events[0].y, 0.5f));

    auto down = wheel(0.0f, -1.0f);
    CHECK(down.count == 1 && down.events[0].code == 0 && down.events[0].value == -120);

    auto right = wheel(1.0f, 0.0f);
    CHECK(right.count == 1 && right.events[0].code == 1 && right.events[0].value == 120);

    auto left = wheel(-2.0f, 0.0f);
    CHECK(left.count == 1 && left.events[0].code == 1 && left.events[0].value == -240);

    // A flipped (natural scrolling) fact has both deltas inverted already, so the sign is undone.
    auto flipped = wheel(0.0f, 1.0f, true);
    CHECK(flipped.count == 1 && flipped.events[0].code == 0 && flipped.events[0].value == -120);
    auto flippedHorizontal = wheel(1.0f, 0.0f, true);
    CHECK(flippedHorizontal.count == 1 && flippedHorizontal.events[0].code == 1 &&
          flippedHorizontal.events[0].value == -120);

    // Both axes in one fact: vertical first, then horizontal.
    auto both = wheel(1.0f, 1.0f);
    CHECK(both.outcome == Outcome::Emitted && both.count == 2);
    CHECK(both.events[0].code == 0 && both.events[0].value == 120);
    CHECK(both.events[1].code == 1 && both.events[1].value == 120);

    // Modifiers reach the wheel event.
    WheelAccumulator modAcc;
    auto shifted = translateWheel(
        WheelFact{pointerAt(400.0f, 300.0f), 0.0f, 1.0f, false, kKmodRCtrl, kStamp}, modAcc);
    CHECK(shifted.events[0].modifiers == MOTCHI_RT_MOD_CTRL);
}

TEST_CASE("host_input: fractional wheel deltas accumulate without drift") {
    // 0.1 notch is 12 units. 1000 steps is 100 notches, which is exactly 12000 units.
    WheelAccumulator acc;
    int64_t total = 0;
    for (int i = 0; i < 1000; ++i) {
        const auto t = translateWheel(WheelFact{pointerAt(400.0f, 300.0f), 0.0f, 0.1f, false, 0, kStamp}, acc);
        for (uint8_t k = 0; k < t.count; ++k) total += t.events[k].value;
    }
    CHECK(total == 12000);

    // Negative fractions are symmetric.
    WheelAccumulator negAcc;
    int64_t negTotal = 0;
    for (int i = 0; i < 1000; ++i) {
        const auto t = translateWheel(WheelFact{pointerAt(400.0f, 300.0f), 0.0f, -0.1f, false, 0, kStamp}, negAcc);
        for (uint8_t k = 0; k < t.count; ++k) negTotal += t.events[k].value;
    }
    CHECK(negTotal == -12000);

    // 0.7 is 84 units each (83.9999... in float). Two steps must give 168, not 167.
    WheelAccumulator seven;
    int64_t sevenTotal = 0;
    for (int i = 0; i < 2; ++i) {
        const auto t = translateWheel(WheelFact{pointerAt(400.0f, 300.0f), 0.0f, 0.7f, false, 0, kStamp}, seven);
        for (uint8_t k = 0; k < t.count; ++k) sevenTotal += t.events[k].value;
    }
    CHECK(sevenTotal == 168);

    // A single sub-unit delta is pending, not an event, and is kept until enough accumulates.
    WheelAccumulator tiny;
    const auto first = translateWheel(WheelFact{pointerAt(400.0f, 300.0f), 0.0f, 0.001f, false, 0, kStamp}, tiny);
    CHECK(silent(first, Outcome::Pending));
    int64_t tinyTotal = 0;
    for (int i = 0; i < 999; ++i) {
        const auto t = translateWheel(WheelFact{pointerAt(400.0f, 300.0f), 0.0f, 0.001f, false, 0, kStamp}, tiny);
        for (uint8_t k = 0; k < t.count; ++k) tinyTotal += t.events[k].value;
    }
    CHECK(tinyTotal == 120);  // 1000 * 0.001 notch = 1 notch = 120 units; the first step produced none

    // Horizontal and vertical keep separate residues.
    WheelAccumulator split;
    int64_t verticalTotal = 0;
    int64_t horizontalTotal = 0;
    for (int i = 0; i < 1000; ++i) {
        const auto t = translateWheel(WheelFact{pointerAt(400.0f, 300.0f), 0.1f, 0.0f, false, 0, kStamp}, split);
        for (uint8_t k = 0; k < t.count; ++k) {
            if (t.events[k].code == 0) verticalTotal += t.events[k].value;
            else horizontalTotal += t.events[k].value;
        }
    }
    CHECK(verticalTotal == 0);
    CHECK(horizontalTotal == 12000);

    // Reset discards the residue. Without it, 0.004 notch (0.48 unit) twice would round to 1 unit.
    WheelAccumulator reset;
    CHECK(reset.add(WheelAccumulator::kVertical, 0.004) == 0);
    reset.reset();
    CHECK(reset.add(WheelAccumulator::kVertical, 0.004) == 0);
    WheelAccumulator kept;
    CHECK(kept.add(WheelAccumulator::kVertical, 0.004) == 0);
    CHECK(kept.add(WheelAccumulator::kVertical, 0.004) == 1);
}

TEST_CASE("host_input: invalid wheel facts are rejected and leave the accumulator alone") {
    WheelAccumulator acc;
    CHECK(acc.add(WheelAccumulator::kVertical, 0.004) == 0);  // residue 0.48 unit

    const auto invalid = [&acc](WheelFact fact) { return translateWheel(fact, acc); };
    const auto at = pointerAt(400.0f, 300.0f);
    CHECK(silent(invalid(WheelFact{at, kNaN, 1.0f, false, 0, kStamp}), Outcome::Invalid));
    CHECK(silent(invalid(WheelFact{at, 0.0f, kInf, false, 0, kStamp}), Outcome::Invalid));
    CHECK(silent(invalid(WheelFact{at, 5000.0f, 0.0f, false, 0, kStamp}), Outcome::Invalid));
    CHECK(silent(invalid(WheelFact{pointerAt(kNaN, 0.0f), 0.0f, 1.0f, false, 0, kStamp}), Outcome::Invalid));
    CHECK(silent(invalid(WheelFact{pointerAt(1.0f, 1.0f, 0, 0), 0.0f, 1.0f, false, 0, kStamp}), Outcome::Invalid));

    // Rejected facts did not touch the residue, so the next small delta still rounds with it.
    CHECK(acc.add(WheelAccumulator::kVertical, 0.004) == 1);
}

TEST_CASE("host_input: text yields one TEXT event per scalar") {
    std::array<motchi_rt_input_event, kMaxTextEvents> out{};
    const auto ascii = translateText(TextFact{lit("ab"), 0, kStamp}, out);
    CHECK(ascii.outcome == Outcome::Emitted && ascii.count == 2);
    CHECK(out[0].kind == MOTCHI_RT_INPUT_TEXT && out[0].code == 0x61);
    CHECK(out[1].kind == MOTCHI_RT_INPUT_TEXT && out[1].code == 0x62);
    CHECK(out[0].timestamp_ns == kStamp && out[0].capture_epoch == 0);

    // Two-, three- and four-byte scalars, from UTF-8 encodings.
    const auto two = translateText(TextFact{lit("\xC3\xA9"), 0, kStamp}, out);  // U+00E9 e-acute
    CHECK(two.count == 1 && out[0].code == 0xE9);
    const auto three = translateText(TextFact{lit("\xE2\x82\xAC"), 0, kStamp}, out);  // U+20AC euro sign
    CHECK(three.count == 1 && out[0].code == 0x20AC);
    const auto four = translateText(TextFact{lit("\xF0\x9F\x98\x80"), 0, kStamp}, out);  // U+1F600
    CHECK(four.count == 1 && out[0].code == 0x1F600);

    // Boundary scalars that must be accepted.
    const auto maxScalar = translateText(TextFact{lit("\xF4\x8F\xBF\xBF"), 0, kStamp}, out);  // U+10FFFF
    CHECK(maxScalar.count == 1 && out[0].code == 0x10FFFF);
    const auto beforeSurrogates = translateText(TextFact{lit("\xED\x9F\xBF"), 0, kStamp}, out);  // U+D7FF
    CHECK(beforeSurrogates.count == 1 && out[0].code == 0xD7FF);
    const auto afterSurrogates = translateText(TextFact{lit("\xEE\x80\x80"), 0, kStamp}, out);  // U+E000
    CHECK(afterSurrogates.count == 1 && out[0].code == 0xE000);
    const auto smallest2 = translateText(TextFact{lit("\xC2\x80"), 0, kStamp}, out);  // U+0080
    CHECK(smallest2.count == 1 && out[0].code == 0x80);

    // Mixed text keeps order, and modifiers reach each event.
    const auto mixed = translateText(TextFact{lit("a\xC3\xA9\xF0\x9F\x98\x80"), kKmodLShift, kStamp}, out);
    CHECK(mixed.outcome == Outcome::Emitted && mixed.count == 3);
    CHECK(out[0].code == 0x61 && out[1].code == 0xE9 && out[2].code == 0x1F600);
    CHECK(out[2].modifiers == MOTCHI_RT_MOD_SHIFT);
}

TEST_CASE("host_input: invalid UTF-8, NUL and surrogates reject the whole fact") {
    std::array<motchi_rt_input_event, kMaxTextEvents> out{};
    const std::string_view bad[] = {
        lit("\x80"),              // lone continuation
        lit("\xC0\x80"),          // overlong NUL
        lit("\xC1\xBF"),          // overlong U+007F
        lit("\xE0\x80\x80"),      // overlong three-byte
        lit("\xF0\x80\x80\x80"),  // overlong four-byte
        lit("\xF4\x90\x80\x80"),  // U+110000, above the maximum
        lit("\xF5\x80\x80\x80"),  // lead byte above F4
        lit("\xFF"),              // never valid
        lit("\xED\xA0\x80"),      // U+D800, surrogate
        lit("\xED\xBF\xBF"),      // U+DFFF, surrogate
        lit("\xE2\x82"),          // truncated three-byte
        lit("\xE2\x28\xA1"),      // bad continuation
        lit("\x00"),              // U+0000
        lit("a\x00" "b"),         // embedded U+0000
        lit("a\xFF"),             // valid prefix then invalid byte
    };
    for (std::string_view text : bad) {
        const auto t = translateText(TextFact{text, 0, kStamp}, out);
        CHECK(silent(t, Outcome::Invalid));
    }
}

TEST_CASE("host_input: empty and oversized text") {
    std::array<motchi_rt_input_event, kMaxTextEvents> out{};
    CHECK(silent(translateText(TextFact{std::string_view{}, 0, kStamp}, out), Outcome::Unmapped));

    const std::string full(kMaxTextBytes, 'a');
    const auto fits = translateText(TextFact{full, 0, kStamp}, out);
    CHECK(fits.outcome == Outcome::Emitted && fits.count == kMaxTextBytes);

    const std::string over(kMaxTextBytes + 1, 'a');
    CHECK(silent(translateText(TextFact{over, 0, kStamp}, out), Outcome::Invalid));
}

// Regression (review REWORK item 1): a zero-delta axis must stay silent, whatever residue the other events left.
TEST_CASE("host_input: zero-delta wheel axis stays silent and keeps its residue") {
    const auto at = pointerAt(400.0f, 300.0f);
    WheelAccumulator acc;
    // Positive: 0.0625 notch is 7.5 units, a tie that rounds to 8 and leaves -0.5.
    const auto first = translateWheel(WheelFact{at, 0.0f, 0.0625f, false, 0, kStamp}, acc);
    CHECK(first.outcome == Outcome::Emitted && first.count == 1 && first.events[0].code == 0);
    CHECK(first.events[0].value == 8);
    // Horizontal-only events must not emit a vertical correction from the residue.
    const auto horizontal = translateWheel(WheelFact{at, 1.0f, 0.0f, false, 0, kStamp}, acc);
    CHECK(horizontal.count == 1 && horizontal.events[0].code == 1 && horizontal.events[0].value == 120);
    const auto horizontalAgain = translateWheel(WheelFact{at, 1.0f, 0.0f, false, 0, kStamp}, acc);
    CHECK(horizontalAgain.count == 1 && horizontalAgain.events[0].code == 1);
    // Next vertical delta: -0.5 + 7.5 = 7 units, so the pair totals exactly 15 units.
    const auto second = translateWheel(WheelFact{at, 0.0f, 0.0625f, false, 0, kStamp}, acc);
    CHECK(second.count == 1 && second.events[0].code == 0 && second.events[0].value == 7);

    // Negative mirror: -7.5 ties to -8, residue +0.5, then -7.
    WheelAccumulator neg;
    const auto negFirst = translateWheel(WheelFact{at, 0.0f, -0.0625f, false, 0, kStamp}, neg);
    CHECK(negFirst.count == 1 && negFirst.events[0].code == 0 && negFirst.events[0].value == -8);
    const auto negHorizontal = translateWheel(WheelFact{at, -1.0f, 0.0f, false, 0, kStamp}, neg);
    CHECK(negHorizontal.count == 1 && negHorizontal.events[0].code == 1 && negHorizontal.events[0].value == -120);
    const auto negSecond = translateWheel(WheelFact{at, 0.0f, -0.0625f, false, 0, kStamp}, neg);
    CHECK(negSecond.count == 1 && negSecond.events[0].code == 0 && negSecond.events[0].value == -7);

    // A fully idle fact emits nothing and does not touch either residue.
    WheelAccumulator idle;
    CHECK(translateWheel(WheelFact{at, 0.0f, 0.0625f, false, 0, kStamp}, idle).events[0].value == 8);
    const auto none = translateWheel(WheelFact{at, 0.0f, 0.0f, false, 0, kStamp}, idle);
    CHECK(silent(none, Outcome::Pending));
    CHECK(idle.add(WheelAccumulator::kVertical, 0.0) == 0);
}

// Regression (review REWORK item 1): many fractional steps interleaved with idle-axis events neither drift nor leak.
TEST_CASE("host_input: no wheel drift across interleaved zero-delta events") {
    const auto at = pointerAt(400.0f, 300.0f);
    for (float sign : {1.0f, -1.0f}) {
        WheelAccumulator acc;
        int64_t vertical = 0;
        int64_t horizontal = 0;
        for (int i = 0; i < 1000; ++i) {
            const auto v = translateWheel(WheelFact{at, 0.0f, sign * 0.0625f, false, 0, kStamp}, acc);
            for (uint8_t k = 0; k < v.count; ++k) vertical += v.events[k].value;
            const auto h = translateWheel(WheelFact{at, sign * 0.5f, 0.0f, false, 0, kStamp}, acc);
            for (uint8_t k = 0; k < h.count; ++k) {
                CHECK(h.events[k].code == 1);  // never a vertical correction
                horizontal += h.events[k].value;
            }
        }
        // 1000 * 0.0625 notch = 62.5 notch = 7500 units. 1000 * 0.5 notch = 500 notch = 60000 units.
        CHECK(vertical == 7500 * static_cast<int64_t>(sign));
        CHECK(horizontal == 60000 * static_cast<int64_t>(sign));
    }
}

// Regression (review REWORK item 2): a release with unusable geometry must still reach the runtime (CE-10).
TEST_CASE("host_input: release with unusable geometry is emitted at the fallback origin") {
    const PointerFact bad[] = {
        pointerAt(400.0f, 300.0f, 0, 600),    // zero width
        pointerAt(400.0f, 300.0f, 800, 0),    // zero height
        pointerAt(400.0f, 300.0f, -800, 600), // negative width
        pointerAt(kNaN, 300.0f),              // non-finite x
        pointerAt(400.0f, kInf, 800, 600),    // non-finite y
        pointerAt(-kInf, kNaN, 0, 0),         // everything wrong
    };
    for (const PointerFact& pointer : bad) {
        // A make with the same unusable geometry is rejected, so no consumed make exists to pair.
        CHECK(silent(translateButton(ButtonFact{pointer, kSdlButtonLeft, true, 0, kStamp}), Outcome::Invalid));
        // The release is still emitted, at (0, 0), like desktop.cpp's fallback.
        const auto up = translateButton(ButtonFact{pointer, kSdlButtonLeft, false, 0, kStamp});
        CHECK(up.outcome == Outcome::Emitted && up.count == 1);
        CHECK(up.events[0].kind == MOTCHI_RT_INPUT_MOUSE_BUTTON && up.events[0].code == 1);
        CHECK(up.events[0].value == 0);
        CHECK(up.events[0].x == 0.0f && up.events[0].y == 0.0f);
    }
    // A valid release is unchanged: normalized coordinates, not the fallback.
    const auto valid = translateButton(ButtonFact{pointerAt(200.0f, 150.0f), kSdlButtonRight, false, 0, kStamp});
    CHECK(valid.count == 1 && valid.events[0].code == 2 && valid.events[0].value == 0);
    CHECK(nearly(valid.events[0].x, 0.25f) && nearly(valid.events[0].y, 0.25f));
    // Motion with unusable geometry is still rejected (no fallback for motion).
    CHECK(silent(translateMotion(MotionFact{pointerAt(kNaN, 1.0f), 0, kStamp}), Outcome::Invalid));
}

TEST_CASE("host_input: translation leaves capture epoch at zero") {
    // Capture epoch is stamped by Session::input. The translation leaves it at 0.
    CHECK(keyOf(0x04).events[0].capture_epoch == 0);
    CHECK(translateMotion(MotionFact{pointerAt(1.0f, 1.0f), 0, kStamp}).events[0].capture_epoch == 0);
    CHECK(translateButton(ButtonFact{pointerAt(1.0f, 1.0f), kSdlButtonLeft, true, 0, kStamp}).events[0]
              .capture_epoch == 0);
}

MOTCHI_TEST_MAIN()
