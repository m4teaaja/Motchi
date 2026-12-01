#include "motchi/startup/pipe_v2_reader.h"

#include <algorithm>

namespace motchi::startup {
namespace {

uint32_t littleEndian(std::span<const uint8_t> bytes) noexcept {
    uint32_t value = 0;
    for (size_t i = 0; i < bytes.size(); ++i) value |= static_cast<uint32_t>(bytes[i]) << (8 * i);
    return value;
}

bool validLength(uint16_t type, uint32_t size) noexcept {
    switch (type) {
        case MOTCHI_SP_V2_HELLO_ACK: return size == MOTCHI_SP_V2_PAYLOAD_HELLO_ACK;
        case MOTCHI_SP_V2_STATE: return size == MOTCHI_SP_V2_PAYLOAD_STATE;
        case MOTCHI_SP_V2_PROGRESS: return size == MOTCHI_SP_V2_PAYLOAD_PROGRESS;
        case MOTCHI_SP_V2_ERROR: return size == MOTCHI_SP_V2_PAYLOAD_ERROR;
        case MOTCHI_SP_V2_ARTIFACT_READY: return size == MOTCHI_SP_V2_PAYLOAD_ARTIFACT_READY;
        case MOTCHI_SP_V2_CANCELLED: return size == MOTCHI_SP_V2_PAYLOAD_CANCELLED;
        case MOTCHI_SP_V2_DEVICE_ENTITLEMENTS:
            return size >= MOTCHI_SP_V2_PAYLOAD_DEVICE_ENTITLEMENTS_MIN &&
                   size <= MOTCHI_SP_V2_PAYLOAD_DEVICE_ENTITLEMENTS_MAX;
        case MOTCHI_SP_V2_READY_CONSUMED: return size == MOTCHI_SP_V2_PAYLOAD_READY_CONSUMED;
        default: return false;
    }
}

uint16_t eventType(EventKind kind) noexcept {
    switch (kind) {
        case EventKind::DeviceAuthenticated: return MOTCHI_SP_V2_DEVICE_ENTITLEMENTS;
        case EventKind::Progress: return MOTCHI_SP_V2_PROGRESS;
        case EventKind::ArtifactVerified: return MOTCHI_SP_V2_ARTIFACT_READY;
        case EventKind::Failed: return MOTCHI_SP_V2_ERROR;
        case EventKind::Cancelled: return MOTCHI_SP_V2_CANCELLED;
        case EventKind::ReadyConsumed: return MOTCHI_SP_V2_READY_CONSUMED;
        default: return 0;
    }
}

}  // namespace

AuthenticatedPipePair PipeV2Reader::receipt() const noexcept {
    if (closed_ || !helloAccepted_ || wireGeneration_ != 0) return {};
    return {pairId_, MOTCHI_SP_V2_MAJOR, 1, 1};
}

uint32_t PipeV2Reader::beginOperation(uint32_t controllerGeneration) noexcept {
    if (closed_ || !helloAccepted_ || controllerGeneration == 0 || wireGeneration_ == UINT32_MAX ||
        (wireGeneration_ != 0 && (controllerGeneration_ == UINT32_MAX ||
                                  controllerGeneration != controllerGeneration_ + 1))) return 0;
    canPost_ = false;
    controllerGeneration_ = controllerGeneration;
    return ++wireGeneration_;
}

PipeV2Reader::Result PipeV2Reader::read(ReadExact readExact, void* context) noexcept {
    canPost_ = false;
    type_ = 0;
    payloadSize_ = 0;
    if (closed_) return Result::Invalid;
    // A read failure permanently closes admission on this pair.
    closed_ = true;
    std::array<uint8_t, MOTCHI_SP_V2_HEADER_SIZE> header{};
    const std::span<const uint8_t> bytes(header);
    constexpr std::array<uint8_t, 4> magic{'M', 'T', 'S', 'P'};
    if (!pairId_ || !readExact || !readExact(context, header) ||
        !std::equal(magic.begin(), magic.end(), header.begin())) return Result::Invalid;
    if (header[MOTCHI_SP_V2_OFFSET_MAJOR] != MOTCHI_SP_V2_MAJOR) return Result::VersionUnsupported;
    const auto type = static_cast<uint16_t>(littleEndian(bytes.subspan(MOTCHI_SP_V2_OFFSET_TYPE, 2)));
    const auto sequence = littleEndian(bytes.subspan(MOTCHI_SP_V2_OFFSET_SEQUENCE, 4));
    const auto generation = littleEndian(bytes.subspan(MOTCHI_SP_V2_OFFSET_GENERATION, 4));
    const auto size = littleEndian(bytes.subspan(MOTCHI_SP_V2_OFFSET_PAYLOAD_LENGTH, 4));
    if (header[MOTCHI_SP_V2_OFFSET_MINOR] != MOTCHI_SP_V2_MINOR ||
        littleEndian(bytes.subspan(MOTCHI_SP_V2_OFFSET_FLAGS, 4)) != 0 ||
        sequence == 0 || sequence != nextSequence_ || size > payload_.size() ||
        !validLength(type, size) || (!helloAccepted_ && type != MOTCHI_SP_V2_HELLO_ACK) ||
        (type == MOTCHI_SP_V2_HELLO_ACK ? (helloAccepted_ || generation != 0) :
                                         (generation == 0 || generation > wireGeneration_))) return Result::Invalid;

    auto payload = std::span<uint8_t>(payload_).first(size);
    if (!payload.empty() && !readExact(context, payload)) return Result::Invalid;
    if (!helloAccepted_ && std::any_of(payload.begin(), payload.end(), [](uint8_t b) { return b != 0; }))
        return Result::Invalid;
    helloAccepted_ = true;
    nextSequence_ = sequence == UINT32_MAX ? 0 : sequence + 1;
    closed_ = false;
    type_ = type;
    payloadSize_ = size;
    if (generation < wireGeneration_) return Result::Stale;
    canPost_ = generation != 0;
    return Result::Frame;
}

bool PipeV2Reader::post(StartupEventQueue& queue, ProviderEvent event) noexcept {
    if (!canPost_ || (eventType(event.kind) != type_ &&
        !(event.kind == EventKind::Progress && type_ == MOTCHI_SP_V2_STATE))) return false;
    canPost_ = false;
    event.generation = controllerGeneration_;
    event.pipePairId = pairId_;
    if (event.kind == EventKind::ArtifactVerified) event.handoff.pipePairId = pairId_;
    return queue.post(event);
}

}  // namespace motchi::startup
