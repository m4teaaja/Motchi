// Narrow WinEvent API seam for deterministic overlay-window lifecycle tests.
#pragma once

#include "motchi/platform/win32.h"

namespace motchi::overlay::detail {

struct WinEventApi {
    decltype(&SetWinEventHook) registerHook = &SetWinEventHook;
    decltype(&UnhookWinEvent) unregisterHook = &UnhookWinEvent;
};

}  // namespace motchi::overlay::detail
