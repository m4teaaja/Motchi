#include "verifier.hpp"
#include "state/state.hpp"

#include <sodium.h>

#include <array>
#include <limits>
#include <string>
#include <unordered_set>
#include <vector>

namespace motchi::native_tuf {
namespace {

constexpr std::size_t kMaxRequestBytes = 16U * 1024U * 1024U;
constexpr std::size_t kMaxJsonDepth = 32U;
constexpr std::size_t kMaxJsonEvents = 1'000'000U;
constexpr std::size_t kMaxPayloadBytes = 128U * 1024U * 1024U;

class RequestBoundsSax final : public nlohmann::json_sax<Json> {
public:
    bool null() override { return event(); }
    bool boolean(bool) override { return event(); }
    bool number_integer(number_integer_t) override { return event(); }
    bool number_unsigned(number_unsigned_t) override { return event(); }
    bool number_float(number_float_t, const string_t&) override { return event(); }
    bool string(string_t&) override { return event(); }
    bool binary(binary_t&) override { return fail(); }
    bool start_object(std::size_t) override { return start(true); }
    bool start_array(std::size_t) override { return start(false); }
    bool key(string_t& keyValue) override {
        if (!event() || frames_.empty() || !frames_.back().object
            || !frames_.back().keys.insert(keyValue).second) return fail();
        return true;
    }
    bool end_object() override { return end(true); }
    bool end_array() override { return end(false); }
    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception&) override {
        return fail();
    }
    bool exceeded() const noexcept { return exceeded_; }

private:
    struct Frame { bool object; std::unordered_set<std::string> keys; };
    bool fail(bool bound = false) { exceeded_ = exceeded_ || bound; return false; }
    bool event() {
        if (++events_ > kMaxJsonEvents) return fail(true);
        return true;
    }
    bool start(bool object) {
        if (!event()) return false;
        if (frames_.size() + 1U > kMaxJsonDepth) return fail(true);
        frames_.push_back(Frame{object, {}});
        return true;
    }
    bool end(bool object) {
        if (!event() || frames_.empty() || frames_.back().object != object) return fail();
        frames_.pop_back();
        return true;
    }
    std::vector<Frame> frames_;
    std::size_t events_{};
    bool exceeded_{};
};

VerifyStage stageFrom(std::string_view value) {
    if (value == "input") return VerifyStage::input;
    if (value == "preflight") return VerifyStage::preflight;
    if (value == "clock") return VerifyStage::clock;
    if (value == "rotation") return VerifyStage::rotation;
    if (value == "payload") return VerifyStage::payload;
    if (value == "commit") return VerifyStage::commit;
    if (value == "accepted") return VerifyStage::accepted;
    return VerifyStage::metadata;
}

VerifyError errorFrom(std::string_view value) {
    if (value.empty()) return VerifyError::none;
    if (value == "invalid") return VerifyError::invalid;
    if (value == "signature") return VerifyError::signature;
    if (value == "binding") return VerifyError::binding;
    if (value == "target") return VerifyError::target;
    if (value == "expired") return VerifyError::expired;
    if (value == "rollback") return VerifyError::rollback;
    if (value == "clock") return VerifyError::clock;
    if (value == "bounds") return VerifyError::bounds;
    return VerifyError::metadata;
}

std::string_view stageText(VerifyStage value) {
    switch (value) {
    case VerifyStage::input: return "input";
    case VerifyStage::preflight: return "preflight";
    case VerifyStage::clock: return "clock";
    case VerifyStage::rotation: return "rotation";
    case VerifyStage::metadata: return "metadata";
    case VerifyStage::payload: return "payload";
    case VerifyStage::commit: return "commit";
    case VerifyStage::accepted: return "accepted";
    }
    return "metadata";
}

std::string_view errorText(VerifyError value) {
    switch (value) {
    case VerifyError::none: return "";
    case VerifyError::invalid: return "invalid";
    case VerifyError::metadata: return "metadata";
    case VerifyError::signature: return "signature";
    case VerifyError::binding: return "binding";
    case VerifyError::target: return "target";
    case VerifyError::expired: return "expired";
    case VerifyError::rollback: return "rollback";
    case VerifyError::clock: return "clock";
    case VerifyError::bounds: return "bounds";
    }
    return "metadata";
}

VerifyResult execute(const Json& input) {
    VerifyResult result;
    auto rejectAt = [&](VerifyStage stage, VerifyError error) {
        result.status = VerifyStatus::rejected;
        result.stage = stage;
        result.error = error;
    };
    try {
        MetadataIdentity enrolled = MetadataIdentity::fromJson(input.at("state").at("root"));
        const auto currentState = state::StateFromGoJson(input.at("state"));
        const auto clock = state::ClockFromGoJson(input.at("clock"));
        if (!currentState || !clock) {
            rejectAt(VerifyStage::preflight, VerifyError::invalid);
            result.state = input.at("state");
            return result;
        }
        result.state = *currentState;
        const auto operationNow = parseEffectiveTime(input.at("now"));
        constexpr std::int64_t billion = 1'000'000'000LL;
        if (operationNow.unixSeconds > std::numeric_limits<std::int64_t>::max() / billion
            || operationNow.unixSeconds < std::numeric_limits<std::int64_t>::min() / billion) {
            rejectAt(VerifyStage::clock, VerifyError::clock);
            return result;
        }
        const std::int64_t baseNano = operationNow.unixSeconds * billion;
        if (baseNano > std::numeric_limits<std::int64_t>::max() - operationNow.nanoseconds) {
            rejectAt(VerifyStage::clock, VerifyError::clock);
            return result;
        }
        const std::int64_t operationNowNano = baseNano + operationNow.nanoseconds;
        const std::string environment = input.at("host").at("Environment").get<std::string>();
        const auto previousRoot = input.find("rootBefore");
        if (previousRoot != input.end() && !previousRoot->is_null()
            && previousRoot->is_string() && !previousRoot->get_ref<const std::string&>().empty()) {
            const auto rotation = rotateMetadata(input, enrolled);
            const state::AuthenticatedRootRotation authenticated{
                rotation.previousRoot.toJson(), rotation.nextRoot.toJson()};
            const state::Outcome rotated = state::rotateRoot(*currentState, *clock,
                operationNowNano, environment, authenticated);
            if (!rotated.accepted) {
                rejectAt(VerifyStage::rotation, errorFrom(rotated.error));
                result.state = rotated.state;
                return result;
            }
            result.state = rotated.state;
            enrolled = rotation.nextRoot;
        }
        const std::int64_t lastTrustedNano = result.state.at("lastTrustedUnixNano").get<std::int64_t>();
        const auto effective = state::effectiveTrustedNano(*clock, operationNowNano, lastTrustedNano);
        if (!effective) {
            rejectAt(VerifyStage::clock, VerifyError::clock);
            return result;
        }
        const auto verified = verifyMetadata(input, enrolled,
            EffectiveTime{*effective / billion, static_cast<std::int32_t>(*effective % billion)});
        result.verified = verified.goJson;
        const auto stateVerified = state::VerifiedFromGoJson(result.verified);
        if (!stateVerified) {
            rejectAt(VerifyStage::preflight, VerifyError::invalid);
            return result;
        }
        const state::Outcome preflight = state::checkApplicable(result.state, *clock,
            operationNowNano, environment, *stateVerified);
        if (!preflight.accepted) {
            rejectAt(VerifyStage::preflight, errorFrom(preflight.error));
            result.state = preflight.state;
            return result;
        }
        result.targetRequests = 1;
        const std::string observedPath = input.at("observedPath").get<std::string>();
        const Json& encodedPayload = input.at("payload");
        if (!encodedPayload.is_string() && !encodedPayload.is_null()) throw std::runtime_error("invalid payload");
        const std::string payloadText = encodedPayload.is_string()
            ? encodedPayload.get<std::string>() : std::string{};
        if (payloadText.size() > ((kMaxPayloadBytes + 2U) / 3U) * 4U + 4U) {
            rejectAt(VerifyStage::payload, VerifyError::target);
            return result;
        }
        std::vector<unsigned char> payload((payloadText.size() / 4U + 1U) * 3U);
        std::size_t payloadLength = 0;
        if (payloadText.empty() || sodium_base642bin(payload.data(), payload.size(), payloadText.data(), payloadText.size(),
                nullptr, &payloadLength, nullptr, sodium_base64_VARIANT_ORIGINAL) != 0
            || payloadLength > kMaxPayloadBytes) {
            rejectAt(VerifyStage::payload, VerifyError::target);
            return result;
        }
        if (payloadLength == 0U) {
            verifyBytes(observedPath, {}, verified);
        }
        std::vector<char> canonical(((payloadLength + 2U) / 3U) * 4U + 1U);
        sodium_bin2base64(canonical.data(), canonical.size(), payload.data(), payloadLength,
            sodium_base64_VARIANT_ORIGINAL);
        if (payloadText != canonical.data()) {
            rejectAt(VerifyStage::payload, VerifyError::target);
            return result;
        }
        payload.resize(payloadLength);
        verifyBytes(observedPath, payload, verified);
        const state::Outcome accepted = state::acceptApplicable(result.state, *clock,
            operationNowNano, environment, *stateVerified);
        if (!accepted.accepted) {
            rejectAt(VerifyStage::commit, errorFrom(accepted.error));
            result.state = accepted.state;
            return result;
        }
        result.state = accepted.state;
        result.status = VerifyStatus::accepted;
        result.stage = VerifyStage::accepted;
        result.error = VerifyError::none;
    } catch (const VerificationError& error) {
        const VerifyStage stage = error.phase() == "rotation" ? VerifyStage::rotation
            : error.phase() == "payload" ? VerifyStage::payload : VerifyStage::metadata;
        rejectAt(stage, errorFrom(error.category()));
    } catch (const std::exception&) {
        rejectAt(VerifyStage::metadata, VerifyError::metadata);
    }
    return result;
}

} // namespace

Json VerifyResult::toJson() const {
    return Json{{"stage", stageText(stage)}, {"error", errorText(error)},
        {"targetRequests", targetRequests}, {"state", state}, {"verified", verified}};
}

VerifyResult verifyBounded(std::string_view input) {
    VerifyResult failure;
    if (input.empty() || input.size() > kMaxRequestBytes) {
        failure.stage = VerifyStage::input;
        failure.error = VerifyError::bounds;
        return failure;
    }
    try {
        if (input.find('\0') != std::string_view::npos) {
            failure.stage = VerifyStage::input;
            failure.error = VerifyError::metadata;
            return failure;
        }
        if (sodium_init() < 0 || std::string_view(sodium_version_string()) != "1.0.22") {
            failure.stage = VerifyStage::input;
            failure.error = VerifyError::invalid;
            return failure;
        }
        RequestBoundsSax sax;
        if (!Json::sax_parse(input, &sax, Json::input_format_t::json, true, false)) {
            failure.stage = VerifyStage::input;
            failure.error = sax.exceeded() ? VerifyError::bounds : VerifyError::metadata;
            return failure;
        }
        return execute(Json::parse(input));
    } catch (const std::exception&) {
        failure.stage = VerifyStage::input;
        failure.error = VerifyError::metadata;
        return failure;
    }
}

void runVerifierSelfChecks() {
    verifyParserBounds();
    verifyPayloadHashChecks();
    const VerifyResult fallback;
    if (fallback.status != VerifyStatus::rejected || !fallback.state.is_null()) {
        throw std::runtime_error("default verifier result must remain allocation-free and rejected");
    }
    const auto rejectsInputBounds = [](std::string_view input) {
        const VerifyResult result = verifyBounded(input);
        return result.stage == VerifyStage::input && result.error == VerifyError::bounds;
    };
    const std::string tooLarge(kMaxRequestBytes + 1U, ' ');
    const std::string tooDeep = R"({"bounded":)" + std::string(kMaxJsonDepth + 1U, '[') + "0"
        + std::string(kMaxJsonDepth + 1U, ']') + "}";
    std::string tooManyEvents = R"({"bounded":[)";
    tooManyEvents.reserve(kMaxJsonEvents * 2U + 20U);
    for (std::size_t i = 0; i <= kMaxJsonEvents; ++i) {
        if (i != 0U) tooManyEvents.push_back(',');
        tooManyEvents.push_back('0');
    }
    tooManyEvents += "]}";
    const std::string nulRequest = R"({"x":1})" + std::string(1U, '\0') + "{}";
    if (!rejectsInputBounds(tooLarge) || !rejectsInputBounds(tooDeep)
        || !rejectsInputBounds(tooManyEvents)
        || verifyBounded(nulRequest).stage != VerifyStage::input
        || verifyBounded(nulRequest).error != VerifyError::metadata) {
        throw std::runtime_error("bounded request parser self-check failed");
    }
}

} // namespace motchi::native_tuf
