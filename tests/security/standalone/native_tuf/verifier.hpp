#pragma once

#include "metadata.hpp"

#include <string_view>

namespace motchi::native_tuf {

enum class VerifyStatus { accepted, rejected };
enum class VerifyStage { input, preflight, clock, rotation, metadata, payload, commit, accepted };
enum class VerifyError { none, invalid, metadata, signature, binding, target, expired, rollback, clock, bounds };

struct VerifyResult final {
    VerifyStatus status{VerifyStatus::rejected};
    VerifyStage stage{VerifyStage::metadata};
    VerifyError error{VerifyError::metadata};
    int targetRequests{};
    // Keep the failure fallback allocation-free. The verifier never accepts
    // from a default constructed result, and callers can serialize null state.
    Json state = nullptr;
    Json verified = nullptr;

    Json toJson() const;
};

// Parses one bounded Go-oracle input and verifies it without process, file,
// or console access. The returned JSON preserves the oracle wire shape.
VerifyResult verifyBounded(std::string_view input);

// Self checks used by the standalone test runner, not required by callers.
void runVerifierSelfChecks();

} // namespace motchi::native_tuf
