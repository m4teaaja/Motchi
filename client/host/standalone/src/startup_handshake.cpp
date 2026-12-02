// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/host/startup_handshake.h"

#include <algorithm>

namespace motchi::host {
namespace {

bool transfer(HANDLE handle, void* data, DWORD size, bool write) noexcept {
    auto* bytes = static_cast<std::byte*>(data);
    DWORD done = 0;
    while (done < size) {
        DWORD count = 0;
        const BOOL ok = write ? WriteFile(handle, bytes + done, size - done, &count, nullptr) :
                                ReadFile(handle, bytes + done, size - done, &count, nullptr);
        if (!ok || count == 0) return false;
        done += count;
    }
    return true;
}

bool valid(const StartupLaunchContext& context) noexcept {
    const uint64_t now = GetTickCount64();
    return context.magic == kStartupContextMagic && context.version == kStartupHandshakeVersion &&
        context.size == sizeof(context) && context.hostEpochStartMs != 0 &&
        context.hostDeadlineMs > context.hostEpochStartMs &&
        context.hostDeadlineMs - context.hostEpochStartMs <= 120'000 &&
        now >= context.hostEpochStartMs && now < context.hostDeadlineMs && context.pairId != 0 &&
        context.generation != 0 && context.profile == 1 && context.nonce != std::array<uint8_t, 16>{} &&
        context.reserved == 0;
}

}  // namespace

bool readStartupLaunchContext(HANDLE handle, StartupLaunchContext& out) noexcept {
    if (!handle || handle == INVALID_HANDLE_VALUE || GetFileType(handle) != FILE_TYPE_PIPE) return false;
    StartupLaunchContext context{};
    if (!transfer(handle, &context, static_cast<DWORD>(sizeof(context)), false) || !valid(context)) return false;
    out = context;
    return true;
}

bool writeStartupReadyNotice(HANDLE handle, const StartupLaunchContext& context, uint32_t processId,
                             uint32_t runtimeGeneration, int32_t status) noexcept {
    if (!handle || handle == INVALID_HANDLE_VALUE || GetFileType(handle) != FILE_TYPE_PIPE || !valid(context) ||
        processId != GetCurrentProcessId() || (status == 0 && runtimeGeneration == 0)) return false;
    StartupReadyNotice notice{};
    notice.hostEpochStartMs = context.hostEpochStartMs;
    notice.hostDeadlineMs = context.hostDeadlineMs;
    notice.pairId = context.pairId;
    notice.generation = context.generation;
    notice.profile = context.profile;
    notice.nonce = context.nonce;
    notice.processId = processId;
    notice.runtimeGeneration = runtimeGeneration;
    notice.status = status;
    return transfer(handle, &notice, static_cast<DWORD>(sizeof(notice)), true);
}

}  // namespace motchi::host
