#include "motchi/startup/pipe_v2_reader.h"
#include "startup_validation.h"

#include <algorithm>

namespace motchi::startup {
namespace {

uint64_t littleEndian(std::span<const uint8_t> bytes) noexcept {
    uint64_t value = 0;
    for (size_t i = 0; i < bytes.size(); ++i) value |= static_cast<uint64_t>(bytes[i]) << (8 * i);
    return value;
}

bool zero(std::span<const uint8_t> bytes) noexcept {
    return std::all_of(bytes.begin(), bytes.end(), [](uint8_t b) { return b == 0; });
}

Stage progressStage(uint8_t wire) noexcept {
    switch (wire) {
        case MOTCHI_STARTUP_V2_STATE_VERIFY_METADATA: return Stage::VerifyMetadata;
        case MOTCHI_STARTUP_V2_STATE_DOWNLOAD: return Stage::Download;
        case MOTCHI_STARTUP_V2_STATE_VERIFY_ARTIFACT: return Stage::VerifyArtifact;
        default: return Stage::None;
    }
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

bool decodeOffer(std::span<const uint8_t> p, VerifiedHandoff& offer, uint64_t received, uint64_t pair) noexcept {
    offer.profile = static_cast<uint32_t>(littleEndian(p.subspan(MOTCHI_SP_V2_OFFER_OFFSET_PROFILE, 4)));
    offer.channel = p[MOTCHI_SP_V2_OFFER_OFFSET_CHANNEL];
    offer.size = littleEndian(p.subspan(MOTCHI_SP_V2_OFFER_OFFSET_SIZE, 8));
    std::copy_n(p.begin() + MOTCHI_SP_V2_OFFER_OFFSET_SHA256, offer.digest.size(), offer.digest.begin());
    std::copy_n(p.begin() + MOTCHI_SP_V2_OFFER_OFFSET_NONCE, offer.nonce.size(), offer.nonce.begin());
    offer.validForMs = static_cast<uint32_t>(littleEndian(p.subspan(MOTCHI_SP_V2_OFFER_OFFSET_TTL_MS, 4)));
    offer.signedExpiryUnixMs = littleEndian(p.subspan(MOTCHI_SP_V2_OFFER_OFFSET_SIGNED_EXPIRY_UNIX_MS, 8));
    offer.signedDeadlineMs = littleEndian(p.subspan(MOTCHI_SP_V2_OFFER_OFFSET_SIGNED_DEADLINE_MS, 8));
    offer.publishedMs = littleEndian(p.subspan(MOTCHI_SP_V2_OFFER_OFFSET_PUBLISHED_MS, 8));
    offer.receivedMs = received;
    offer.pipePairId = pair;
    return offer.profile == MOTCHI_STARTUP_V2_PROFILE_STANDALONE_DEV &&
           offer.channel >= MOTCHI_STARTUP_V2_CHANNEL_STABLE && offer.channel <= MOTCHI_STARTUP_V2_CHANNEL_DEV &&
           zero(p.subspan(5, 3)) && zero(p.subspan(68, 4)) &&
           offer.size > 0 && offer.size <= MOTCHI_STARTUP_V2_ARTIFACT_BYTES &&
           !zero(offer.digest) && !zero(offer.nonce) &&
           offer.validForMs > 0 && offer.validForMs <= MOTCHI_STARTUP_V2_HANDOFF_VALIDITY_MS &&
           offer.signedExpiryUnixMs > 0 && offer.signedExpiryUnixMs <= 253402300799999ULL &&
           offer.publishedMs <= received &&
           offer.signedDeadlineMs > offer.publishedMs && offer.publishedMs <= UINT64_MAX - offer.validForMs;
}

bool decodePayload(uint16_t type, std::span<const uint8_t> p, ProviderEvent& event) noexcept {
    switch (type) {
        case MOTCHI_SP_V2_HELLO_ACK:
            return zero(p);
        case MOTCHI_SP_V2_DEVICE_ENTITLEMENTS: {
            event.kind = EventKind::DeviceAuthenticated;
            event.authenticationMode = static_cast<AuthenticationResultMode>(p[0]);
            if (event.authenticationMode != AuthenticationResultMode::ExistingDeviceSession &&
                event.authenticationMode != AuthenticationResultMode::BrowserFlowCompleted) return false;
            const auto channels = p.subspan(2);
            if (p[1] != channels.size() || channels.size() > event.channels.size()) return false;
            uint8_t previous = 0;
            for (const uint8_t channel : channels) {
                if (channel <= previous || channel > MOTCHI_STARTUP_V2_CHANNEL_DEV) return false;
                previous = channel;
            }
            event.channelCount = p[1];
            std::copy(channels.begin(), channels.end(), event.channels.begin());
            return true;
        }
        case MOTCHI_SP_V2_STATE:
            event.kind = EventKind::State;
            event.progress.stage = progressStage(p[0]);
            return event.progress.stage != Stage::None && zero(p.subspan(1));
        case MOTCHI_SP_V2_PROGRESS:
            event.kind = EventKind::Progress;
            event.progress = {progressStage(p[0]), littleEndian(p.subspan(8, 8)), littleEndian(p.subspan(16, 8))};
            return event.progress.stage != Stage::None && zero(p.subspan(1, 7)) &&
                   (event.progress.total == 0 || event.progress.done <= event.progress.total);
        case MOTCHI_SP_V2_ERROR:
            event.kind = EventKind::Failed;
            event.protocolState = p[3];
            event.error = {static_cast<uint16_t>(littleEndian(p.first(2))), p[2] == 1, progressStage(p[3])};
            return p[2] <= 1 && zero(p.subspan(4, 4)) && validStartupError(event.error) &&
                (event.error.stage != Stage::None || p[3] == MOTCHI_STARTUP_V2_STATE_AUTHENTICATING ||
                 p[3] == MOTCHI_STARTUP_V2_STATE_CANCELLING || p[3] == MOTCHI_STARTUP_V2_STATE_OFFER_PENDING ||
                 p[3] == MOTCHI_STARTUP_V2_STATE_CONSUME_PENDING);
        case MOTCHI_SP_V2_ARTIFACT_READY:
            event.kind = EventKind::ArtifactVerified;
            return decodeOffer(p, event.handoff, event.receivedMs, event.pipePairId);
        case MOTCHI_SP_V2_CANCELLED:
            event.kind = EventKind::Cancelled;
            return true;
        case MOTCHI_SP_V2_READY_CONSUMED:
            event.kind = EventKind::ReadyConsumed;
            std::copy(p.begin(), p.end(), event.nonce.begin());
            return !zero(event.nonce);
        default: return false;
    }
}

}  // namespace

AuthenticatedPipePair PipeV2Reader::receipt() const noexcept {
    if (closed_ || !helloAccepted_ || wireGeneration_ != 0) return {};
    return {pairId_, MOTCHI_SP_V2_MAJOR, 1, 1};
}

uint32_t PipeV2Reader::beginOperation(uint32_t controllerGeneration) noexcept {
    if (closed_ || !helloAccepted_ || controllerGeneration == 0 || wireGeneration_ == frameCounts_.size() ||
        (wireGeneration_ != 0 && (!authenticated_ || cancelSent_ || cancelled_ || controllerGeneration_ == UINT32_MAX ||
                                 controllerGeneration != controllerGeneration_ + 1))) return 0;
    decoded_.reset();
    controllerGeneration_ = controllerGeneration;
    ++wireGeneration_;
    frameCounts_[wireGeneration_ - 1] = 1;
    return wireGeneration_;
}

bool PipeV2Reader::beginOperationFrame(uint16_t type, uint32_t controllerGeneration,
                                       std::span<const uint8_t> payload,
                                       WritePayloadFrame write, void* context) noexcept {
    if (!write || closed_) return false;
    if (type == MOTCHI_SP_V2_DEVICE_AUTH) {
        if (payload.size() != MOTCHI_SP_V2_PAYLOAD_DEVICE_AUTH ||
            (payload[0] != MOTCHI_STARTUP_V2_REQUEST_INTERACTIVE &&
             payload[0] != MOTCHI_STARTUP_V2_REQUEST_REMEMBERED) || payload[1] > 1 ||
            (payload[0] == MOTCHI_STARTUP_V2_REQUEST_REMEMBERED && payload[1] != 0) ||
            !zero(payload.subspan(2)) || wireGeneration_ != 0) return false;
    } else if (type == MOTCHI_SP_V2_SELECT_BUILD) {
        if (payload.size() != MOTCHI_SP_V2_PAYLOAD_SELECT_BUILD ||
            payload[0] < MOTCHI_STARTUP_V2_CHANNEL_STABLE || payload[0] > MOTCHI_STARTUP_V2_CHANNEL_DEV ||
            !zero(payload.subspan(1)) || wireGeneration_ != 1 || !authenticated_) return false;
    } else {
        return false;
    }
    const uint32_t wire = beginOperation(controllerGeneration);
    if (wire == 0 || !write(context, type, wire, payload)) {
        closed_ = true;
        decoded_.reset();
        return false;
    }
    return true;
}

bool PipeV2Reader::charge(uint32_t wireGeneration) noexcept {
    auto& count = frameCounts_[wireGeneration - 1];
    if (count >= MOTCHI_SP_V2_MAX_FRAMES_PER_GENERATION) return false;
    ++count;
    return true;
}

bool PipeV2Reader::sendOperationFrame(uint16_t type, uint32_t controllerGeneration,
                                     const Cancellation& cancellation, WriteFrame write, void* context) noexcept {
    if (closed_ || !write || wireGeneration_ == 0 || controllerGeneration != controllerGeneration_) return false;
    switch (type) {
        case MOTCHI_SP_V2_CANCEL:
            if (cancellation.requestedGeneration() != controllerGeneration || cancelSent_ || cancelled_) return false;
            break;
        case MOTCHI_SP_V2_CONSUME_READY:
            if (consumeSent_ || offeredNonce_ == HandoffNonce{} ||
                !cancellation.consumeAllowed(controllerGeneration, offerDeadlineMs_)) return false;
            break;
        case MOTCHI_SP_V2_LAUNCH_OUTCOME:
            if (!consumed_ || outcomeSent_) return false;
            break;
        default: return false;
    }
    if (!charge(wireGeneration_) || !write(context, type, wireGeneration_, offeredNonce_)) {
        closed_ = true;
        decoded_.reset();
        return false;
    }
    if (type == MOTCHI_SP_V2_CANCEL) cancelSent_ = true;
    if (type == MOTCHI_SP_V2_CONSUME_READY) consumeSent_ = true;
    if (type == MOTCHI_SP_V2_LAUNCH_OUTCOME) outcomeSent_ = true;
    return true;
}

bool PipeV2Reader::sendOperationPayload(uint16_t type, uint32_t controllerGeneration,
                                        const Cancellation& cancellation, std::span<const uint8_t> payload,
                                        WritePayloadFrame write, void* context) noexcept {
    if (closed_ || !write || wireGeneration_ == 0 || controllerGeneration != controllerGeneration_) return false;
    switch (type) {
        case MOTCHI_SP_V2_CANCEL:
            if (!payload.empty() || cancellation.requestedGeneration() != controllerGeneration ||
                cancelSent_ || cancelled_) return false;
            break;
        case MOTCHI_SP_V2_CONSUME_READY:
            if (payload.size() != MOTCHI_SP_V2_PAYLOAD_CONSUME_READY || consumeSent_ ||
                offeredNonce_ == HandoffNonce{} ||
                !std::equal(payload.begin(), payload.end(), offeredNonce_.begin()) ||
                !cancellation.consumeAllowed(controllerGeneration, offerDeadlineMs_)) return false;
            break;
        case MOTCHI_SP_V2_LAUNCH_OUTCOME:
            if (payload.size() != MOTCHI_SP_V2_PAYLOAD_LAUNCH_OUTCOME || !consumed_ || outcomeSent_ ||
                payload[0] < MOTCHI_SP_V2_OUTCOME_STARTED || payload[0] > MOTCHI_SP_V2_OUTCOME_ABANDONED ||
                !zero(payload.subspan(1))) return false;
            break;
        default: return false;
    }
    if (!charge(wireGeneration_) || !write(context, type, wireGeneration_, payload)) {
        closed_ = true;
        decoded_.reset();
        return false;
    }
    if (type == MOTCHI_SP_V2_CANCEL) cancelSent_ = true;
    if (type == MOTCHI_SP_V2_CONSUME_READY) consumeSent_ = true;
    if (type == MOTCHI_SP_V2_LAUNCH_OUTCOME) outcomeSent_ = true;
    return true;
}

bool PipeV2Reader::sendShutdownFrame(WritePayloadFrame write, void* context) noexcept {
    if (closed_ || !write || wireGeneration_ == 0) return false;
    if (!write(context, MOTCHI_SP_V2_SHUTDOWN, 0, {})) {
        closed_ = true;
        decoded_.reset();
        return false;
    }
    return true;
}

bool PipeV2Reader::acceptCurrent(uint16_t type, const ProviderEvent& event) noexcept {
    switch (type) {
        case MOTCHI_SP_V2_DEVICE_ENTITLEMENTS:
            if (wireGeneration_ != 1 || authenticated_) return false;
            authenticated_ = true;
            return true;
        case MOTCHI_SP_V2_STATE:
            if (wireGeneration_ != 2 || offeredNonce_ != HandoffNonce{} ||
                static_cast<unsigned>(event.progress.stage) != static_cast<unsigned>(progress_.stage) + 1) return false;
            progress_ = event.progress;
            return true;
        case MOTCHI_SP_V2_PROGRESS:
            if (wireGeneration_ != 2 || offeredNonce_ != HandoffNonce{} || event.progress.stage != progress_.stage ||
                event.progress.done < progress_.done ||
                (progress_.total != 0 && event.progress.total != progress_.total)) return false;
            progress_ = event.progress;
            return true;
        case MOTCHI_SP_V2_ARTIFACT_READY:
            if (wireGeneration_ != 2 || progress_.stage != Stage::VerifyArtifact || offeredNonce_ != HandoffNonce{})
                return false;
            offeredNonce_ = event.handoff.nonce;
            offerDeadlineMs_ = std::min(event.handoff.signedDeadlineMs,
                                       event.handoff.publishedMs + event.handoff.validForMs);
            return true;
        case MOTCHI_SP_V2_READY_CONSUMED:
            if (!consumeSent_ || consumed_ || event.nonce != offeredNonce_) return false;
            consumed_ = true;
            return true;
        case MOTCHI_SP_V2_CANCELLED:
            // Snapshot correlation at decode, before any subsequent write or UI dispatch.
            correlatedCancel_ = cancelSent_ && !cancelled_;
            cancelled_ = cancelled_ || correlatedCancel_;
            return true;
        default: return true;
    }
}

PipeV2Reader::Result PipeV2Reader::read(ReadExact readExact, void* context) noexcept {
    decoded_.reset();
    correlatedCancel_ = false;
    type_ = 0;
    if (closed_) return Result::Invalid;
    // Keep the pair writable while the owner is blocked in its single-consumer
    // read callback. The callback may need to serialize CANCEL on that same
    // owner before it resumes waiting for the helper's acknowledgement.
    struct CloseOnFailure final {
        bool& closed;
        bool succeeded = false;
        ~CloseOnFailure() { if (!succeeded) closed = true; }
    } closeOnFailure{closed_};
    std::array<uint8_t, MOTCHI_SP_V2_HEADER_SIZE> header{};
    const std::span<const uint8_t> bytes(header);
    constexpr std::array<uint8_t, 4> magic{'M', 'T', 'S', 'P'};
    if (!pairId_ || !readExact || !readExact(context, header) ||
        !std::equal(magic.begin(), magic.end(), header.begin())) return Result::Invalid;
    if (header[MOTCHI_SP_V2_OFFSET_MAJOR] != MOTCHI_SP_V2_MAJOR) return Result::VersionUnsupported;
    const auto type = static_cast<uint16_t>(littleEndian(bytes.subspan(MOTCHI_SP_V2_OFFSET_TYPE, 2)));
    const auto sequence = static_cast<uint32_t>(littleEndian(bytes.subspan(MOTCHI_SP_V2_OFFSET_SEQUENCE, 4)));
    const auto generation = static_cast<uint32_t>(littleEndian(bytes.subspan(MOTCHI_SP_V2_OFFSET_GENERATION, 4)));
    const auto size = static_cast<uint32_t>(littleEndian(bytes.subspan(MOTCHI_SP_V2_OFFSET_PAYLOAD_LENGTH, 4)));
    if (header[MOTCHI_SP_V2_OFFSET_MINOR] != MOTCHI_SP_V2_MINOR ||
        littleEndian(bytes.subspan(MOTCHI_SP_V2_OFFSET_FLAGS, 4)) != 0 ||
        sequence == 0 || sequence != nextSequence_ || size > MOTCHI_SP_V2_MAX_PAYLOAD ||
        !validLength(type, size) || (!helloAccepted_ && type != MOTCHI_SP_V2_HELLO_ACK) ||
        (type == MOTCHI_SP_V2_HELLO_ACK ? (helloAccepted_ || generation != 0) :
                                         (generation == 0 || generation > wireGeneration_))) return Result::Invalid;

    if (generation != 0 && !charge(generation)) return Result::Invalid;
    std::array<uint8_t, MOTCHI_SP_V2_MAX_PAYLOAD> buffer{};
    auto payload = std::span<uint8_t>(buffer).first(size);
    if (!payload.empty() && !readExact(context, payload)) return Result::Invalid;
    ProviderEvent event;
    event.receivedMs = clock_();
    event.pipePairId = pairId_;
    if (!decodePayload(type, payload, event)) return Result::Invalid;
    if (generation != 0 && generation == wireGeneration_) {
        if (!acceptCurrent(type, event)) return Result::Invalid;
        event.generation = controllerGeneration_;
        decoded_ = event;
    }
    helloAccepted_ = true;
    nextSequence_ = sequence == UINT32_MAX ? 0 : sequence + 1;
    // Keep an unsolicited current ACK available for UI fault handling while closing the pair.
    // Previously correlated duplicates still count against the budget and can be dropped on dispatch.
    closed_ = generation != 0 && generation == wireGeneration_ && type == MOTCHI_SP_V2_CANCELLED && !cancelled_;
    type_ = type;
    closeOnFailure.succeeded = true;
    if (generation < wireGeneration_) return Result::Stale;
    return Result::Frame;
}

bool PipeV2Reader::post(StartupEventQueue& queue, CustodyReceipt custody) noexcept {
    if (!decoded_) return false;
    auto event = *decoded_;
    decoded_.reset();
    if (event.kind == EventKind::ReadyConsumed) event.custody = custody;
    return queue.enqueue(event, StartupEventQueue::Origin::Pipe, correlatedCancel_);
}

}  // namespace motchi::startup
