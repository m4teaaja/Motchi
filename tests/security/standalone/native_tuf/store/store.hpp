#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>
#include "../codec/codec.hpp"

namespace motchi::native_tuf::store {

enum class Category {
    invalid_input, state_exists, state_missing, state_corrupt, state_io,
    state_binding, state_timeout, clock_untrusted, expired, rollback,
    state_durability_uncertain
};
enum class Phase {
    request_validation, locked_read, secure_open_read_decode_validate,
    operation_binding, clock_evaluation, publication
};
enum class DiagnosticReopen { not_attempted, failed, opened };
struct Failure final {
    Category category;
    Phase phase;
    DiagnosticReopen diagnosticReopen{DiagnosticReopen::not_attempted};
    std::uint32_t nativeError{};
};
template<class T> struct Result final { std::optional<T> value; std::optional<Failure> failure; };

enum class Boundary {
    after_lock_create, after_lock, after_temp_create, after_temp_write, after_temp_flush,
    before_replace_checks, before_replace_boundary, after_replace,
    after_durability, before_reopen, after_reopen
};
struct PublishOptions final {
    std::chrono::steady_clock::time_point deadline;
    std::function<bool()> cancelled;
    std::function<bool()> clockTrusted;
    std::function<bool()> expired;
    // Called with the bytes observed under the OS lock. The caller performs
    // codec, binding and transition policy checks here before building intent.
    std::function<std::optional<Failure>(const std::optional<std::vector<std::uint8_t>>&)> validateLocked;
    std::function<bool(Boundary)> injectFailure;
};
struct Published final { std::vector<std::uint8_t> bytes; };

struct LoadOptions final {
    std::chrono::steady_clock::time_point deadline;
    std::function<bool()> cancelled;
    std::function<std::optional<std::int64_t>()> trustedNowUnixNano;
#ifdef MOTCHI_STORE_TESTING
    std::function<void()> afterMarkerRead;
    std::function<void()> afterDecode;
    std::function<void()> afterLockAcquired;
#endif
    codec::ClockPolicy clock;
    std::string requestedEnvironment;
    std::vector<codec::Identity> authenticatedRootChain;
};
struct Loaded final { codec::LoadedState state; };

// Resolves the approved QA location for a caller-selected environment. Tests pass
// an explicit disposable directory to Publish and do not call this resolver.
Result<std::filesystem::path> ResolveLocalAppData(std::wstring_view environment);

// Publishes one bounded canonical record or marker. The caller owns policy and
// codec validation. This adapter intentionally cannot return SUCCESS because
// Windows exposes no qualified directory-namespace durability step here.
Result<Published> Publish(const std::filesystem::path& directory,
                          std::wstring_view committedName,
                          const std::vector<std::uint8_t>& intended,
                          const PublishOptions& options);

// Read-only startup transaction. State bytes are held internally and never
// returned; only validated decoded state is exposed on success.
Result<Loaded> Load(const std::filesystem::path& directory, const LoadOptions& options);

} // namespace motchi::native_tuf::store
