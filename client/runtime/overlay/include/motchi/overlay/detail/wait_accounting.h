#pragma once

#include "motchi/overlay/overlay.h"

namespace motchi::overlay::detail {

// Indices in the render owner's wait set. DXGI handles, when present, follow the timer.
enum WaitSlot : DWORD { Stop, Request, Timer, FirstDevice };

// One update per wait return, committed together under the overlay's counters lock.
inline void accountWait(OverlayCounters& counters, DWORD result, DWORD handleCount) noexcept {
    ++counters.wakeups;
    if (result == WAIT_OBJECT_0 + handleCount) {
        ++counters.messageWakeups;
    } else if (result < WAIT_OBJECT_0 + handleCount) {
        ++counters.selfWakeups;
        if (result == WAIT_OBJECT_0 + Request || result == WAIT_OBJECT_0 + Timer)
            ++counters.schedulerWakeups;
    }
}

}  // namespace motchi::overlay::detail
