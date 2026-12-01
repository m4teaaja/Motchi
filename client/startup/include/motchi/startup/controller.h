#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <span>
#include <thread>

#include "motchi/platform/win32.h"
#include "motchi/startup_v1.h"
#include "motchi/startup_v2.h"

namespace motchi::startup {

enum class View : uint8_t { Dormant, Authenticating, DiscordLogin, SelectBuild, Progress, OfferPending,
                            ConsumePending, Starting, Error, Cancelling, Terminal };
enum class Stage : uint8_t { None, VerifyMetadata, Download, VerifyArtifact };
enum class EventResult : uint8_t { Applied, Late, Invalid };
enum class HostOutcome : uint8_t { Pending, MotchiReady, ContinueWithoutMotchi, AbortMinecraftStartup };
enum class Operation : uint8_t { Authentication, Provisioning };
enum class AuthenticationRequestMode : uint8_t { Interactive = MOTCHI_STARTUP_V2_REQUEST_INTERACTIVE,
                                                  Remembered = MOTCHI_STARTUP_V2_REQUEST_REMEMBERED };
enum class AuthenticationResultMode : uint8_t { ExistingDeviceSession = MOTCHI_STARTUP_V2_RESULT_EXISTING_DEVICE_SESSION,
                                                  BrowserFlowCompleted = MOTCHI_STARTUP_V2_RESULT_BROWSER_FLOW_COMPLETED };
inline constexpr uint64_t kOverallStartupDeadlineMs = 120'000;
inline constexpr uint64_t kCleanupDeadlineMs = 2'000;
// Transport-neutral launch outcomes the controller reports through the provider adapter.
// Values match Startup/Pipe LAUNCH_OUTCOME (started=1, failed=2, abandoned=3).
inline constexpr uint8_t kLaunchOutcomeStarted = 1;
inline constexpr uint8_t kLaunchOutcomeFailed = 2;
inline constexpr uint8_t kLaunchOutcomeAbandoned = 3;
using MonotonicClock = uint64_t (*)() noexcept;
[[nodiscard]] uint64_t startupMonotonicMs() noexcept;

struct Progress final {
    Stage stage = Stage::None;
    uint64_t done = 0;
    uint64_t total = 0;
};

struct Error final {
    uint16_t code = MOTCHI_STARTUP_ERR_INTERNAL;
    bool retryable = false;
    Stage stage = Stage::None;
};

// Shared by the controller and adapter workers. The adapter owns and retains its worker state
// through quiescence, including when the UI detaches or its cleanup deadline expires.
class Cancellation final {
public:
    // A request retires the attempt and its provider connection. The adapter sends CANCEL for
    // outstanding work and completes connection cleanup before acknowledging.
    [[nodiscard]] uint32_t requestedGeneration() const noexcept { return requested_.load(); }
    // Legacy V1/local fixture acknowledgement only. V2 rejects this shortcut; its controller
    // accepts a matching CANCELLED event through StartupEventQueue::drain.
    [[nodiscard]] bool acknowledge(uint32_t generation) noexcept;
    // Thread-safe cancellation fence for the host's deadline scheduler. Publishes the generation
    // to retire without touching UI-thread state, so the fence survives HWND teardown.
    void requestRetirement(uint32_t generation) noexcept {
        if (generation == 0) return;
        uint32_t active = activeGeneration_.load();
        while (active < generation && !activeGeneration_.compare_exchange_weak(active, generation)) {}
        uint32_t previous = requested_.load();
        while (previous < generation && !requested_.compare_exchange_weak(previous, generation)) {}
    }
    // Host-owned retirement proof. The trusted launch/host adapter records that it has fully
    // retired its owned attempt and custody for `generation`. The controller blocks Retry until
    // this matches the generation whose retirement is outstanding.
    void recordHostRetirement(uint32_t generation, uint64_t atMs = UINT64_MAX) noexcept {
        if (generation == 0) return;
        if (atMs == UINT64_MAX) atMs = clockNow();
        std::lock_guard lock(proofMutex_);
        if (activeGeneration_.load() != generation || hostProof_.generation >= generation) return;
        hostProof_ = {generation, atMs};
    }
    [[nodiscard]] bool retiredByHost(uint32_t generation) const noexcept {
        if (generation == 0) return true;
        std::lock_guard lock(proofMutex_);
        return hostProof_.generation == generation;
    }
    // Helper-owned local retirement proof after a closed transport (EOF), where no wire CANCELLED
    // can arrive. Counts the same as a matching CANCELLED for recovery.
    void recordHelperRetirement(uint32_t generation, uint64_t atMs = UINT64_MAX) noexcept {
        if (generation == 0) return;
        if (atMs == UINT64_MAX) atMs = clockNow();
        std::lock_guard lock(proofMutex_);
        if (activeGeneration_.load() != generation || helperProof_.generation >= generation) return;
        helperProof_ = {generation, atMs};
    }
    // True once the helper has proven retirement either by a matching CANCELLED frame or by
    // local retirement after EOF.
    [[nodiscard]] bool helperRetired(uint32_t generation) const noexcept {
        if (generation == 0) return true;
        std::lock_guard lock(proofMutex_);
        return (acknowledgedProof_.generation == generation) || (helperProof_.generation == generation);
    }
    [[nodiscard]] bool acknowledged(uint32_t generation) const noexcept {
        std::lock_guard lock(proofMutex_);
        return acknowledgedProof_.generation == generation;
    }
    [[nodiscard]] bool helperRetiredBefore(uint32_t generation, uint64_t deadline) const noexcept {
        if (generation == 0) return true;
        std::lock_guard lock(proofMutex_);
        return (acknowledgedProof_.generation == generation && acknowledgedProof_.atMs < deadline) ||
               (helperProof_.generation == generation && helperProof_.atMs < deadline);
    }
    [[nodiscard]] bool hostRetiredBefore(uint32_t generation, uint64_t deadline) const noexcept {
        if (generation == 0) return true;
        std::lock_guard lock(proofMutex_);
        return hostProof_.generation == generation && hostProof_.atMs < deadline;
    }

private:
    friend class StartupController;
    void beginAttempt(uint32_t generation) noexcept {
        uint32_t active = activeGeneration_.load();
        while (active < generation && !activeGeneration_.compare_exchange_weak(active, generation)) {}
    }
    struct RetirementProof { uint32_t generation = 0; uint64_t atMs = 0; };
    [[nodiscard]] bool acceptCancelledFrame(uint32_t generation, uint64_t atMs) noexcept;
    [[nodiscard]] uint64_t clockNow() const noexcept { return clockFn_ ? clockFn_() : startupMonotonicMs(); }
    void setClock(MonotonicClock clock) noexcept { clockFn_ = clock; }
    MonotonicClock clockFn_ = startupMonotonicMs;
    std::atomic<uint32_t> requested_{0};
    std::atomic<uint32_t> activeGeneration_{0};
    std::atomic<bool> pipeV2StrictAck_{false};
    mutable std::mutex proofMutex_;
    RetirementProof acknowledgedProof_{};
    RetirementProof hostProof_{};
    RetirementProof helperProof_{};
};

using HandoffNonce = std::array<uint8_t, 16>;
struct CustodyReceipt final {
    uint32_t generation = 0;
    HandoffNonce nonce{};
    uint64_t pipePairId = 0;
    uint64_t leaseId = 0;
    [[nodiscard]] bool matches(uint32_t expectedGeneration, const HandoffNonce& expectedNonce,
                               uint64_t expectedPairId) const noexcept {
        return generation == expectedGeneration && nonce == expectedNonce &&
               pipePairId != 0 && pipePairId == expectedPairId && leaseId != 0;
    }
};
struct VerifiedHandoff final {
    uint32_t profile = 0;
    uint8_t channel = 0;
    uint64_t size = 0;
    std::array<uint8_t, 32> digest{};
    HandoffNonce nonce{};
    // Adapter stamps receipt using the same monotonic clock, before enqueueing.
    uint64_t receivedMs = 0;
    uint32_t validForMs = 0;
    uint64_t signedExpiryUnixMs = 0;
    uint64_t signedDeadlineMs = 0;
    uint64_t publishedMs = 0;
    // S06's authenticated fresh-pair receipt, echoed by custody before readiness is accepted.
    uint64_t pipePairId = 0;
};

class VerifiedLaunchAdapter {
public:
    virtual ~VerifiedLaunchAdapter() = default;
    // Enqueue once, return promptly. Before executing, recheck the deadline, cancellation, and
    // identity/digest at the locally derived staging location. Only a matching runtime ACK can
    // produce readiness. The adapter owns launch and retirement, including its worker lifetimes.
    [[nodiscard]] virtual bool enqueueVerifiedLaunch(uint32_t generation, const VerifiedHandoff& handoff,
                                                     uint64_t expiresMs) noexcept = 0;
    // Enqueue CONSUME_READY and wait for READY_CONSUMED on an adapter-owned worker. The host
    // arbitrates its absolute deadline before accepting the ACK; this call must return promptly.
    [[nodiscard]] virtual bool enqueueConsumeReady(uint32_t, const VerifiedHandoff&, uint64_t) noexcept {
        return false;
    }
    // Called after a started outcome cannot be enqueued. The adapter must retire the pair so a
    // helper cannot remain in custody waiting for a terminal wire outcome.
    virtual void retireTransportAfterOutcomeRejection(uint32_t) noexcept = 0;
    // Enqueue the single provider LAUNCH_OUTCOME after the corresponding local Runtime V1
    // readiness/failure result has been correlated. Never waits for pipe I/O.
    [[nodiscard]] virtual bool enqueueLaunchOutcome(uint32_t, uint8_t) noexcept { return false; }
};

// Provider owns OAuth/device-session handling, including opening the system browser with its
// provider-generated URL. It must never expose tokens to the controller or UI.
class Provider {
public:
    virtual ~Provider() = default;
    // Check the device-bound server session and current Discord roles. If no valid session exists,
    // begin Discord browser authentication. Return promptly; report the result through the queue.
    [[nodiscard]] virtual bool beginAuthentication(uint32_t generation) noexcept = 0;
    [[nodiscard]] virtual bool authenticateDevice(uint32_t generation, AuthenticationRequestMode,
                                                  bool remember) noexcept {
        (void)generation;
        (void)remember;
        return false;
    }
    // Recheck current server authorization and freshly download/verify the selected build every run.
    [[nodiscard]] virtual bool selectBuild(uint32_t generation, uint8_t channel) noexcept = 0;
};

enum class EventKind : uint8_t { Authenticated, Progress, ArtifactVerified, Failed, RuntimeResult,
                                 DeviceAuthenticated, Cancelled, ReadyConsumed };
class StartupController;
struct ProviderEvent final {
    EventKind kind = EventKind::Failed;
    uint32_t generation = 0;
    std::array<uint8_t, MOTCHI_STARTUP_MAX_CHANNELS> channels{};
    uint8_t channelCount = 0;
    bool deviceSession = false;
    AuthenticationResultMode authenticationMode = AuthenticationResultMode::BrowserFlowCompleted;
    Progress progress{};
    Error error{};
    VerifiedHandoff handoff{};
    HandoffNonce nonce{};
    bool runtimeReady = false;
    CustodyReceipt custody{};
    uint64_t receivedMs = 0;  // Local monotonic receipt time; never serialized onto the pipe.
    uint8_t protocolState = 0;  // Decoded V2 STATE for errors, preserving wire-stage identity.
};

// Fixed-capacity cross-thread mailbox. Producers carry sanitized contract events only.
class StartupEventQueue final {
public:
    static constexpr size_t kCapacity = 16;
    [[nodiscard]] bool attach(HWND window) noexcept;
    void setClock(MonotonicClock clock) noexcept { clock_ = clock; }
    // Called before a UI action admits the next generation. Purges older queued events; each
    // surviving event retains this admission ceiling so later transitions cannot validate it retroactively.
    void setGenerationFloor(uint32_t generation) noexcept;
    void detach() noexcept;
    [[nodiscard]] bool post(const ProviderEvent& event) noexcept;
    [[nodiscard]] bool postRuntimeResult(uint32_t generation, const HandoffNonce& nonce, bool ready) noexcept;
    [[nodiscard]] size_t drain(StartupController& controller) noexcept;

private:
    struct Entry final {
        ProviderEvent first;
        Progress latest;
        bool coalesced = false;
        uint32_t admittedGeneration = 0;
    };
    [[nodiscard]] bool enqueue(const ProviderEvent& event, bool fromRuntime = false) noexcept;
    std::mutex mutex_;
    std::array<Entry, kCapacity> queue_{};
    size_t count_ = 0;
    bool fault_ = false;
    bool wakePending_ = false;
    uint32_t generationFloor_ = 1;
    HWND window_ = nullptr;
    MonotonicClock clock_ = startupMonotonicMs;
};

// UI-thread-owned controller. Never waits for the provider. `jvmWaiting()` exposes the suspended
// host condition. The independent host owns the single terminal transition: at the 120-second
// deadline it fences work and applies the V2 fallback (Continue without Motchi), so an unattended
// dialog can never leave the JVM suspended indefinitely.
class StartupController final {
public:
    explicit StartupController(Provider& provider, MonotonicClock clock = startupMonotonicMs,
                               VerifiedLaunchAdapter* launch = nullptr, bool fixtureDeadlineWorker = false)
        : provider_(provider), clock_(clock), launch_(launch), fixtureDeadlineWorker_(fixtureDeadlineWorker) {
        cancellation_->setClock(clock_);
    }
    ~StartupController();
    // The host reads hostOutcome() from its own startup state. Production commitment is owned by
    // the controller's host-lifetime arbiter thread, which survives HWND teardown; UI polling is
    // never required. Injected-clock fixtures drive the same arbiter synchronously.
    uint64_t armHostDeadline() noexcept;
    [[nodiscard]] HostOutcome hostOutcome() noexcept;
    [[nodiscard]] bool begin() noexcept;
    // The window binds its mailbox before admitting the first generation. nextGeneration()
    // advances and purges the mailbox floor before invoking an adapter that may reply inline.
    void bindEventQueue(StartupEventQueue* events) noexcept {
        events_ = events;
        if (events_) events_->setClock(clock_);
    }
    [[nodiscard]] bool setAuthenticationRequest(AuthenticationRequestMode mode, bool remember) noexcept;
    [[nodiscard]] bool selectBuild(uint8_t channel) noexcept;
    [[nodiscard]] bool retry() noexcept;
    [[nodiscard]] bool continueWithoutMotchi() noexcept;
    [[nodiscard]] bool exit() noexcept;
    [[nodiscard]] EventResult poll() noexcept;

    [[nodiscard]] EventResult authenticated(uint32_t generation, std::span<const uint8_t> channels,
                                            bool deviceSession) noexcept;
    [[nodiscard]] EventResult deviceAuthenticated(uint32_t generation, std::span<const uint8_t> channels,
                                                  AuthenticationResultMode mode) noexcept;
    [[nodiscard]] EventResult progress(uint32_t generation, Progress value) noexcept;
    [[nodiscard]] EventResult artifactVerified(uint32_t generation, const VerifiedHandoff& handoff) noexcept;
    [[nodiscard]] EventResult artifactOffered(uint32_t generation, const VerifiedHandoff& handoff) noexcept;
    [[nodiscard]] EventResult readyConsumed(uint32_t generation, const HandoffNonce& nonce) noexcept;
    [[nodiscard]] EventResult readyConsumed(uint32_t generation, const HandoffNonce& nonce,
                                            const CustodyReceipt& custody) noexcept;
    [[nodiscard]] EventResult cancelled(uint32_t generation) noexcept;
    [[nodiscard]] EventResult cancelled(uint32_t generation, uint64_t receivedMs) noexcept;
    [[nodiscard]] EventResult runtimeResult(uint32_t generation, const HandoffNonce& nonce, bool ready) noexcept;
    [[nodiscard]] EventResult failed(uint32_t generation, Error error, uint8_t protocolState = 0) noexcept;

    [[nodiscard]] View view() const noexcept { return view_; }
    [[nodiscard]] uint32_t generation() const noexcept { return generation_; }
    [[nodiscard]] uint8_t selectedChannel() const noexcept { return selected_; }
    [[nodiscard]] std::span<const uint8_t> channels() const noexcept { return {channels_.data(), channelCount_}; }
    [[nodiscard]] Progress currentProgress() const noexcept { return progress_; }
    [[nodiscard]] Error currentError() const noexcept { return error_; }
    [[nodiscard]] Error cleanupError() const noexcept { return cleanupError_; }
    [[nodiscard]] Operation failedOperation() const noexcept { return failedOperation_; }
    [[nodiscard]] bool usedDeviceSession() const noexcept { return deviceSession_; }
    [[nodiscard]] AuthenticationRequestMode authenticationRequestMode() const noexcept { return authRequestMode_; }
    [[nodiscard]] bool rememberRequested() const noexcept { return rememberRequested_; }
    [[nodiscard]] bool hasAuthenticationRequest() const noexcept { return authRequestConfigured_; }
    [[nodiscard]] AuthenticationResultMode authenticationResultMode() const noexcept { return authResultMode_; }
    [[nodiscard]] HostOutcome outcome() const noexcept { return outcome_.load(); }
    [[nodiscard]] bool jvmWaiting() const noexcept { return outcome_.load() == HostOutcome::Pending; }
    [[nodiscard]] uint64_t remainingMs() const noexcept;
    [[nodiscard]] bool awaitingCleanup() const noexcept { return cleanupGeneration_ != 0; }
    // Retry is offered only when the retryable error state is visible and both owners have
    // proven retirement of the previous generation. Mirrors the preconditions retry() enforces.
    [[nodiscard]] bool retryAvailable() const noexcept {
        if (view_ != View::Error || awaitingCleanup()) return false;
        if (v2Flow_) return error_.retryable && bothOwnersRetired();
        return true;
    }
    // Give adapters their own reference before beginning startup.
    [[nodiscard]] std::shared_ptr<Cancellation> cancellation() const noexcept { return cancellation_; }
    void protocolViolation() noexcept;

private:
    // Single host-owned decision register. `ReadyClaimed` is a provisional readiness claim that a
    // retiring decision (Continue/Abort) or the deadline fallback supersedes in the same atomic
    // transition; `ReadyCommitted` is final and never downgraded.
    enum class Decision : uint8_t { Pending, ReadyClaimed, FaultRequested, ContinueRequested, AbortRequested,
                                    ReadyCommitted, Continue, Abort };
    [[nodiscard]] static HostOutcome toHostOutcome(Decision decision) noexcept;
    [[nodiscard]] HostOutcome arbitrateHostOutcome() noexcept;
    [[nodiscard]] bool nextGeneration(bool keepSelection = false) noexcept;
    [[nodiscard]] EventResult classify(uint32_t generation) noexcept;
    [[nodiscard]] bool startAuthentication(bool keepSelection = false) noexcept;
    [[nodiscard]] EventResult authenticatedInternal(uint32_t generation, std::span<const uint8_t> channels,
                                                    bool deviceSession) noexcept;
    [[nodiscard]] bool validHandoff(const VerifiedHandoff& handoff) const noexcept;
    [[nodiscard]] bool startProvisioning(uint8_t channel) noexcept;
    [[nodiscard]] bool bothOwnersRetired() const noexcept {
        return cancellation_->retiredByHost(retirementGeneration_) &&
               cancellation_->helperRetired(retirementGeneration_);
    }
    void failLocally() noexcept;
    void terminal(HostOutcome outcome) noexcept;
    [[nodiscard]] bool beforeDeadline() noexcept;
    void applyOutcome(Decision committed) noexcept;
    void requestCleanup(bool retireConnection = false) noexcept;
    void pollCleanup() noexcept;
    void publishRetirementFence() noexcept;
    void retireExpiredOffer() noexcept;
    void recordCleanupFailure(Error error) noexcept;
    void emitLaunchOutcome(uint8_t outcome) noexcept;
    void closeLaunchAdmission() noexcept { launchAdmission_.store(2, std::memory_order_release); }

    Provider& provider_;
    const MonotonicClock clock_;
    const std::shared_ptr<Cancellation> cancellation_ = std::make_shared<Cancellation>();
    VerifiedLaunchAdapter* const launch_;
    const bool fixtureDeadlineWorker_;
    StartupEventQueue* events_ = nullptr;  // UI-thread-owned; unbound before window detach.
    std::atomic<uint64_t> deadlineMs_{0};
    std::atomic<Decision> decision_{Decision::Pending};
    std::mutex arbiterMutex_;
    // Admission and retirement share this gate. No adapter submission can pass a stale
    // preflight check while the host publishes its retirement fence.
    std::mutex admissionMutex_;
    std::condition_variable arbiterWake_;
    bool stopArbiter_ = false;
    std::thread arbiterThread_;
    std::atomic<uint32_t> fenceGeneration_{0};
    View view_ = View::Dormant;
    Operation operation_ = Operation::Authentication;
    Operation failedOperation_ = Operation::Authentication;
    std::atomic<HostOutcome> outcome_{HostOutcome::Pending};
    bool outcomeApplied_ = false;  // UI-thread lifecycle snapshot; host outcome is atomic above.
    uint32_t generation_ = 0;
    uint8_t selected_ = 0;
    std::array<uint8_t, MOTCHI_STARTUP_MAX_CHANNELS> channels_{};
    uint8_t channelCount_ = 0;
    Progress progress_{};
    Error error_{};
    Error cleanupError_{};
    bool failureCauseRecorded_ = false;
    bool deviceSession_ = false;
    AuthenticationRequestMode authRequestMode_ = AuthenticationRequestMode::Interactive;
    bool rememberRequested_ = false;
    bool authRequestConfigured_ = false;
    AuthenticationResultMode authResultMode_ = AuthenticationResultMode::BrowserFlowCompleted;
    bool v2Flow_ = false;
    std::atomic<bool> consumedAckAccepted_{false};
    // Per-generation launch admission: 0=open, 1=ACK admitted, 2=retirement fenced.
    // The host closes this before publishing Continue/Abort; a later consume ACK cannot enqueue.
    std::atomic<uint8_t> launchAdmission_{0};
    VerifiedHandoff pendingHandoff_{};
    uint64_t pendingHandoffExpiryMs_ = 0;
    bool generationTerminal_ = false;
    bool operationActive_ = false;
    bool sessionOpen_ = false;
    bool retrySelectionAfterAuthentication_ = false;
    uint8_t retryChannel_ = 0;
    uint32_t cleanupGeneration_ = 0;
    // Cleanup is a one-shot transition per attempt. A timeout or timely settlement is
    // remembered so late wire traffic cannot create a new cleanup window.
    uint32_t cleanupSettledGeneration_ = 0;
    uint64_t cleanupStartedMs_ = 0;
    uint64_t cleanupDeadlineMs_ = 0;
    // Generation whose retirement must be proven before V2 Retry (0 = none outstanding).
    uint32_t retirementGeneration_ = 0;
    std::atomic<bool> launchOutcomeSent_{false};
    std::array<HandoffNonce, 64> usedNonces_{};
    std::array<uint64_t, 64> usedPipePairs_{};
    size_t usedNonceCount_ = 0;
    size_t usedPipePairCount_ = 0;
};

}  // namespace motchi::startup
