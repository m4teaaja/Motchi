#pragma once

#include "motchi/overlay/overlay.h"

namespace motchi::overlay::detail {

enum WaitSlot : DWORD { Stop, Request, Timer, FirstDevice };

// Account one wait return. DXGI handles, when present, are appended after Timer.
inline void accountWait(OverlayCounters& counters, DWORD result, DWORD handleCount) noexcept {
    ++counters.wakeups;
    if (result == WAIT_OBJECT_0 + handleCount) {
        ++counters.messageWakeups;
    } else if (result >= WAIT_OBJECT_0 && result < WAIT_OBJECT_0 + handleCount) {
        ++counters.selfWakeups;
        if (result == WAIT_OBJECT_0 + Request || result == WAIT_OBJECT_0 + Timer)
            ++counters.schedulerWakeups;
    }
}

}  // namespace motchi::overlay::detail
