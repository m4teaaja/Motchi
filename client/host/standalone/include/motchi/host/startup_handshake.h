// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "motchi/platform/win32.h"

namespace motchi::host {

inline constexpr uint32_t kStartupContextMagic = 0x4353544d;  // MTSC
inline constexpr uint32_t kStartupReadyMagic = 0x5253544d;    // MTSR
inline constexpr uint16_t kStartupHandshakeVersion = 1;

#pragma pack(push, 1)
struct StartupLaunchContext final {
    uint32_t magic = kStartupContextMagic;
    uint16_t version = kStartupHandshakeVersion;
    uint16_t size = 60;
    uint64_t hostEpochStartMs = 0;
    uint64_t hostDeadlineMs = 0;
    uint64_t pairId = 0;
    uint32_t generation = 0;
    uint32_t profile = 0;
    std::array<uint8_t, 16> nonce{};
    uint32_t reserved = 0;
};

struct StartupReadyNotice final {
    uint32_t magic = kStartupReadyMagic;
    uint16_t version = kStartupHandshakeVersion;
    uint16_t size = 72;
    uint64_t hostEpochStartMs = 0;
    uint64_t hostDeadlineMs = 0;
    uint64_t pairId = 0;
    uint32_t generation = 0;
    uint32_t profile = 0;
    std::array<uint8_t, 16> nonce{};
    uint32_t processId = 0;
    uint32_t runtimeGeneration = 0;
    int32_t status = 0;
    uint32_t reserved = 0;
};
#pragma pack(pop)

static_assert(sizeof(StartupLaunchContext) == 60);
static_assert(offsetof(StartupLaunchContext, hostEpochStartMs) == 8);
static_assert(offsetof(StartupLaunchContext, pairId) == 24);
static_assert(offsetof(StartupLaunchContext, nonce) == 40);
static_assert(sizeof(StartupReadyNotice) == 72);
static_assert(offsetof(StartupReadyNotice, processId) == 56);
static_assert(offsetof(StartupReadyNotice, status) == 64);

[[nodiscard]] bool readStartupLaunchContext(HANDLE handle, StartupLaunchContext& out) noexcept;
[[nodiscard]] bool writeStartupReadyNotice(HANDLE handle, const StartupLaunchContext& context,
                                           uint32_t processId, uint32_t runtimeGeneration,
                                           int32_t status) noexcept;

}  // namespace motchi::host
