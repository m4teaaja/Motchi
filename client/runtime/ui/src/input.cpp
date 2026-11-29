// Reference A: native/src/ui/input.cpp (SHA-256 6dfb7c6afd267a222af498c0294efe1571f736876198f9f22c22c040aaf0758c).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/ui/input.h"

#include <cstdio>

namespace motchi::ui {

std::string keyName(int sc) {
    if (sc <= 0) return "NONE";
    if (sc >= 4 && sc <= 29) return std::string(1, static_cast<char>('A' + (sc - 4)));
    if (sc >= 30 && sc <= 38) return std::string(1, static_cast<char>('1' + (sc - 30)));
    if (sc == 39) return "0";
    if (sc >= keys::F1 && sc <= keys::F12) return "F" + std::to_string(sc - keys::F1 + 1);
    if (sc >= 104 && sc <= 115) return "F" + std::to_string(sc - 104 + 13);
    if (sc >= 89 && sc <= 97) return "NUM " + std::to_string(sc - 88);
    switch (sc) {
        case 40: return "ENTER";
        case 41: return "ESC";
        case 42: return "BACKSPACE";
        case 43: return "TAB";
        case 44: return "SPACE";
        case 45: return "-";
        case 46: return "=";
        case 47: return "[";
        case 48: return "]";
        case 49: return "\\";
        case 51: return ";";
        case 52: return "'";
        case 53: return "`";
        case 54: return ",";
        case 55: return ".";
        case 56: return "/";
        case 57: return "CAPS";
        case 70: return "PRINT";
        case 71: return "SCROLL";
        case 72: return "PAUSE";
        case 73: return "INSERT";
        case 74: return "HOME";
        case 75: return "PG UP";
        case 76: return "DELETE";
        case 77: return "END";
        case 78: return "PG DN";
        case 79: return "RIGHT";
        case 80: return "LEFT";
        case 81: return "DOWN";
        case 82: return "UP";
        case 83: return "NUMLOCK";
        case 84: return "NUM /";
        case 85: return "NUM *";
        case 86: return "NUM -";
        case 87: return "NUM +";
        case 88: return "NUM ENTER";
        case 98: return "NUM 0";
        case 99: return "NUM .";
        case keys::LCtrl: return "L CTRL";
        case keys::LShift: return "L SHIFT";
        case keys::LAlt: return "L ALT";
        case keys::LGui: return "L WIN";
        case keys::RCtrl: return "R CTRL";
        case keys::RShift: return "R SHIFT";
        case keys::RAlt: return "R ALT";
        case keys::RGui: return "R WIN";
        default: {
            char buf[16];
            std::snprintf(buf, sizeof buf, "KEY %d", sc);
            return buf;
        }
    }
}

bool isModifierKey(int sc) { return sc >= keys::LCtrl && sc <= keys::RGui; }

int keyFromSet1(uint32_t scan) {
    // Indexed by Set 1 make code. Zero denotes a slot with no defined binding ID.
    static constexpr uint16_t base[] = {
          0,  41,  30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 45, 46, 42, 43,
         20,  26,   8, 21, 23, 28, 24, 12, 18, 19, 47, 48, 40,224,  4, 22,
          7,   9,  10, 11, 13, 14, 15, 51, 52, 53,225, 49, 29, 27,  6, 25,
          5,  17,  16, 54, 55, 56,229, 85,226, 44, 57, 58, 59, 60, 61, 62,
         63,  64,  65, 66, 67, 83, 71, 95, 96, 97, 86, 92, 93, 94, 87, 89,
         90,  91,  98, 99, 70,  0,100, 68, 69,103,  0,  0,  0,  0,  0,  0,
          0,   0,   0,  0,104,105,106,107,108,109,110,111,112,113,114,115,
        136,   0,   0,135,  0,  0,  0,  0,  0,138,  0,139,137
    };
    if (scan < sizeof(base) / sizeof(base[0])) return base[scan];
    switch (scan) {
        case 0xE01C: return keys::KpEnter;
        case 0xE01D: return keys::RCtrl;
        case 0xE035: return 84;  // Keypad divide
        case 0xE037: return 70;  // Print Screen
        case 0xE038: return keys::RAlt;
        case 0xE046: return 72;  // Break
        case 0xE047: return keys::Home;
        case 0xE048: return keys::Up;
        case 0xE049: return keys::PageUp;
        case 0xE04B: return keys::Left;
        case 0xE04D: return keys::Right;
        case 0xE04F: return keys::End;
        case 0xE050: return keys::Down;
        case 0xE051: return keys::PageDown;
        case 0xE052: return keys::Insert;
        case 0xE053: return keys::Delete;
        case 0xE05B: return keys::LGui;
        case 0xE05C: return keys::RGui;
        case 0xE05D: return 101;  // Application menu
        default: return keys::None;
    }
}

uint16_t modifiersFromRuntime(uint16_t modifiers) {
    uint16_t result = 0;
    if (modifiers & MOTCHI_RT_MOD_SHIFT) result |= mods::Shift;
    if (modifiers & MOTCHI_RT_MOD_CTRL) result |= mods::Ctrl;
    if (modifiers & MOTCHI_RT_MOD_ALT) result |= mods::Alt;
    if (modifiers & MOTCHI_RT_MOD_SUPER) result |= mods::Super;
    return result;
}

}  // namespace motchi::ui
