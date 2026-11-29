#include "motchi/core/runtime_status.h"

namespace motchi::core {

std::string_view statusName(motchi_rt_status s) noexcept {
    switch (s) {
    case MOTCHI_RT_OK: return "OK";
    case MOTCHI_RT_PENDING: return "PENDING";
    case MOTCHI_RT_DROPPED: return "DROPPED";
    case MOTCHI_RT_E_ABI_MAJOR_UNSUPPORTED: return "E_ABI_MAJOR_UNSUPPORTED";
    case MOTCHI_RT_E_STRUCT_SIZE: return "E_STRUCT_SIZE";
    case MOTCHI_RT_E_RESERVED_NONZERO: return "E_RESERVED_NONZERO";
    case MOTCHI_RT_E_MISSING_CAPABILITY: return "E_MISSING_CAPABILITY";
    case MOTCHI_RT_E_PROFILE_UNSUPPORTED: return "E_PROFILE_UNSUPPORTED";
    case MOTCHI_RT_E_PLATFORM_UNSUPPORTED: return "E_PLATFORM_UNSUPPORTED";
    case MOTCHI_RT_E_NULL_ARGUMENT: return "E_NULL_ARGUMENT";
    case MOTCHI_RT_E_INVALID_ARGUMENT: return "E_INVALID_ARGUMENT";
    case MOTCHI_RT_E_BUFFER_TOO_SMALL: return "E_BUFFER_TOO_SMALL";
    case MOTCHI_RT_E_INVALID_UTF8: return "E_INVALID_UTF8";
    case MOTCHI_RT_E_SPAN_TOO_LONG: return "E_SPAN_TOO_LONG";
    case MOTCHI_RT_E_SURFACE_MISMATCH: return "E_SURFACE_MISMATCH";
    case MOTCHI_RT_E_SURFACE_SIZE_INCONSISTENT: return "E_SURFACE_SIZE_INCONSISTENT";
    case MOTCHI_RT_E_WRONG_STATE: return "E_WRONG_STATE";
    case MOTCHI_RT_E_REENTRANT: return "E_REENTRANT";
    case MOTCHI_RT_E_STALE_GENERATION: return "E_STALE_GENERATION";
    case MOTCHI_RT_E_STOPPING: return "E_STOPPING";
    case MOTCHI_RT_E_QUIESCENCE_TIMEOUT: return "E_QUIESCENCE_TIMEOUT";
    case MOTCHI_RT_E_OUT_OF_MEMORY: return "E_OUT_OF_MEMORY";
    case MOTCHI_RT_E_DEVICE_UNAVAILABLE: return "E_DEVICE_UNAVAILABLE";
    case MOTCHI_RT_E_QUEUE_FULL: return "E_QUEUE_FULL";
    case MOTCHI_RT_E_DEADLINE_EXCEEDED: return "E_DEADLINE_EXCEEDED";
    case MOTCHI_RT_E_BUSY: return "E_BUSY";
    case MOTCHI_RT_E_IO: return "E_IO";
    case MOTCHI_RT_E_INTERNAL: return "E_INTERNAL";
    default: return "UNKNOWN";
    }
}

}  // namespace motchi::core
