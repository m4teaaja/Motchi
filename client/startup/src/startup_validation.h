#pragma once

#include "motchi/startup/controller.h"

namespace motchi::startup {

[[nodiscard]] bool validStartupError(Error error) noexcept;

}  // namespace motchi::startup
