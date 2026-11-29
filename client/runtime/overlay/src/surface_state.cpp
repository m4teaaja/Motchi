// Independently authored (S02). See surface_state.h.
// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/overlay/surface_state.h"

#include "motchi/runtime_v1_reference.h"

namespace motchi::overlay {

motchi_rt_status SurfaceSnapshot::fromInfo(const motchi_rt_surface_info* info, uint64_t approvedHandle,
                                           uint64_t lastGeneration, SurfaceSnapshot& out) {
    const motchi_rt_status st = motchi_rt_validate_surface(info, approvedHandle, lastGeneration);
    if (st != MOTCHI_RT_OK) return st;
    out.generation = info->generation;
    out.flags = info->flags;
    out.clientWidth = info->client_width;
    out.clientHeight = info->client_height;
    out.framebufferWidth = info->framebuffer_width;
    out.framebufferHeight = info->framebuffer_height;
    out.dpiX = info->dpi_x;
    out.dpiY = info->dpi_y;
    return MOTCHI_RT_OK;
}

}  // namespace motchi::overlay
