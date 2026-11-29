// C++ view of Runtime V1 status codes (contracts/runtime/include/motchi/runtime_v1.h). Independently
// authored for the product; no reference source.
#pragma once
#include <cstdint>
#include <string_view>

#include "motchi/runtime_v1.h"

namespace motchi::core {

enum class StatusCategory : int32_t {
    Success = MOTCHI_RT_CATEGORY_SUCCESS,
    Negotiation = MOTCHI_RT_CATEGORY_NEGOTIATION,
    Argument = MOTCHI_RT_CATEGORY_ARGUMENT,
    State = MOTCHI_RT_CATEGORY_STATE,
    Resource = MOTCHI_RT_CATEGORY_RESOURCE,
    Internal = MOTCHI_RT_CATEGORY_INTERNAL,
};

// Unknown or negative values from a newer peer are treated by category; an unknown category is Internal.
[[nodiscard]] constexpr StatusCategory categoryOf(motchi_rt_status s) noexcept {
    if (s < 0) return StatusCategory::Internal;
    const int32_t c = MOTCHI_RT_STATUS_CATEGORY(s);
    if (c > MOTCHI_RT_CATEGORY_INTERNAL) return StatusCategory::Internal;
    return static_cast<StatusCategory>(c);
}

[[nodiscard]] constexpr bool succeeded(motchi_rt_status s) noexcept {
    return categoryOf(s) == StatusCategory::Success;
}

// Stable diagnostic name ("E_SURFACE_MISMATCH"); "UNKNOWN" for values this build does not define.
[[nodiscard]] std::string_view statusName(motchi_rt_status s) noexcept;

}  // namespace motchi::core
