#pragma once

#include "motchi/platform/win32.h"
#include "motchi/startup/controller.h"

namespace motchi::startup {

// Creates the window and starts controller authentication if it is still Dormant. The host reads
// hostOutcome() from its independent deadline scheduler. On destruction the UI requests
// cancellation and detaches the mailbox. The controller must outlive the HWND. Share the
// mailbox and Cancellation with adapter workers until they have quiesced.
[[nodiscard]] HWND createStartupWindow(HINSTANCE instance, StartupController* controller,
                                       HWND owner = nullptr, std::shared_ptr<StartupEventQueue> events = {},
                                       bool show = true) noexcept;
void refreshStartupWindow(HWND window) noexcept;
// The host message loop should offer messages to this function before TranslateMessage/DispatchMessage.
[[nodiscard]] bool processStartupMessage(HWND window, MSG* message) noexcept;

}  // namespace motchi::startup
