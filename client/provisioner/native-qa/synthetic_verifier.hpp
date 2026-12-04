#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <cstddef>
#include <string_view>

namespace motchi::provisioner::qa {

// Test-only verifier seam. The supplied key is synthetic and is not an enrolled
// Motchi trust root. This is not a TUF metadata or release-policy verifier.
bool verifySyntheticTarget(std::string_view descriptor,
    std::span<const std::uint8_t> payload,
    const std::array<std::uint8_t, 32>& publicKey,
    std::size_t* parsedEventCount = nullptr) noexcept;

} // namespace motchi::provisioner::qa
