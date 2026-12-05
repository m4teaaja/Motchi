// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once

#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "motchi/startup/launch/adapter_custody.h"
#include "motchi/startup/launch/helper_process.h"
#include "motchi/startup/launch/runtime_process.h"

namespace motchi::startup::launch {

// Owns the fixed helper pair, V2 provider adapter, staging custody, and one
// verified runtime child for the standalone development shell.
class StandaloneAdapter final : public Provider, public VerifiedLaunchAdapter {
    // Startup unit tests drive the worker's real decision paths with a fake
    // helper byte stream and synthetic process facts. Shipping has no redirect.
    friend struct StandaloneAdapterTestAccess;
public:
    StandaloneAdapter(std::shared_ptr<StartupEventQueue> events, std::wstring stagingRoot) noexcept;
    StandaloneAdapter(const StandaloneAdapter&) = delete;
    StandaloneAdapter& operator=(const StandaloneAdapter&) = delete;
    ~StandaloneAdapter() override;

    [[nodiscard]] bool start() noexcept;
    [[nodiscard]] bool configure(StartupLaunchContext pairContext,
                                 std::shared_ptr<Cancellation> cancellation) noexcept;
    void stop() noexcept;
    [[nodiscard]] bool waitForRuntimeExit(uint32_t timeoutMs, uint32_t& exitCode) noexcept;
    [[nodiscard]] bool runtimeFinished() const noexcept;

    [[nodiscard]] bool beginAuthentication(uint32_t) noexcept override { return false; }
    [[nodiscard]] std::optional<AuthenticatedPipePair> authenticatedPair(uint64_t previousPairId) noexcept override;
    [[nodiscard]] bool authenticateDevice(uint32_t generation, AuthenticatedPipePair pair,
                                          AuthenticationRequestMode mode, bool remember) noexcept override;
    [[nodiscard]] bool selectBuild(uint32_t generation, uint8_t channel) noexcept override;

    [[nodiscard]] bool enqueueVerifiedLaunch(uint32_t, const VerifiedHandoff&, uint64_t) noexcept override;
    [[nodiscard]] bool enqueueConsumeReady(uint32_t generation, const VerifiedHandoff& handoff,
                                           uint64_t expiresMs) noexcept override;
    void retireTransportAfterOutcomeRejection(uint32_t generation) noexcept override;
    [[nodiscard]] bool enqueueLaunchOutcome(uint32_t generation, uint8_t outcome) noexcept override;

protected:
    [[nodiscard]] bool executeVerifiedLaunch(uint32_t generation, const VerifiedHandoff& handoff,
                                             uint64_t expiresMs,
                                             const Cancellation& cancellation) noexcept override;

private:
    struct ProcessTestHooks final {
        void* context = nullptr;
        bool (*helperRunning)(void*) noexcept = nullptr;
        bool (*helperWait)(void*, uint32_t, uint32_t&) noexcept = nullptr;
        bool (*helperTerminate)(void*) noexcept = nullptr;
        bool (*runtimeRunning)(void*) noexcept = nullptr;
        bool (*runtimeCleanup)(void*) noexcept = nullptr;
        bool (*runtimeWait)(void*, uint32_t, uint32_t&) noexcept = nullptr;
        bool (*runtimeTerminate)(void*, uint32_t) noexcept = nullptr;
    };
    enum class CommandKind : uint8_t { None, Authenticate, SelectBuild };
    struct Command final {
        CommandKind kind = CommandKind::None;
        uint32_t generation = 0;
        uint8_t mode = 0;
        bool remember = false;
        uint8_t channel = 0;
    };

    [[nodiscard]] bool createPair() noexcept;
    [[nodiscard]] bool makeNewPairContext() noexcept;
    void run() noexcept;
    void runCommand(Command command) noexcept;
    void readFrames(uint32_t controllerGeneration, uint16_t operationType) noexcept;
    void serviceCancellation(uint32_t generation) noexcept;
    void pollPendingRetirement() noexcept;
    void publishRuntimeFinished(uint32_t exitCode) noexcept;
    [[nodiscard]] HelperProcess::CancelGate beforeCancelWrite() noexcept;
    void finishPair(uint32_t controllerGeneration, bool retired, bool helperAlreadyExited = false,
                    uint32_t helperExitCode = 0) noexcept;
    void publishFailure(uint32_t generation, uint16_t code, bool retryable) noexcept;
    [[nodiscard]] bool pumpReadOwner() noexcept;
    [[nodiscard]] bool queueCommand(Command command) noexcept;
    [[nodiscard]] uint64_t makeLeaseId() noexcept;
    [[nodiscard]] bool acquireProfileLease() noexcept;
    [[nodiscard]] bool helperRunning() const noexcept;
    [[nodiscard]] bool waitHelper(uint32_t timeoutMs, uint32_t& exitCode) noexcept;
    [[nodiscard]] uint32_t cleanupWaitMs(uint32_t maximumMs) const noexcept;
    [[nodiscard]] uint32_t cleanupWaitMs(uint32_t generation, uint32_t maximumMs) const noexcept;
    [[nodiscard]] bool stopHelperBounded(uint32_t generation, uint32_t& exitCode) noexcept;
    [[nodiscard]] bool terminateHelper() noexcept;
    [[nodiscard]] bool runtimeRunning() const noexcept;
    [[nodiscard]] bool runtimeCleanupSucceeded() const noexcept;
    [[nodiscard]] bool waitRuntime(uint32_t timeoutMs, uint32_t& exitCode) noexcept;
    [[nodiscard]] bool terminateRuntime(uint32_t waitMs) noexcept;

    std::shared_ptr<StartupEventQueue> events_;
    std::shared_ptr<Cancellation> cancellation_;
    StartupLaunchContext pairContext_{};
    std::wstring stagingRoot_;
    std::thread worker_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    Command pending_{};
    std::unique_ptr<PipeV2Reader> reader_;
    HelperProcess helper_;
    RuntimeProcess runtime_;
    VerifiedImagePin stagingImage_;
    detail::Handle profileLease_;
    VerifiedHandoff stagedHandoff_{};
    AuthenticatedPipePair pairReceipt_{};
    uint64_t previousPairId_ = 0;
    uint32_t pairSequence_ = 0;
    uint32_t activeControllerGeneration_ = 0;
    detail::DeferredOutcomeRetirement deferredOutcomeRetirement_;
    detail::PendingRetirementProofs pendingRetirement_;
    detail::HelperCleanupProof helperCleanupProof_;
    detail::CancelWriteGate cancelWriteGate_;
    bool pairReady_ = false;
    bool pairFailed_ = false;
    bool restartRequested_ = false;
    bool commandActive_ = false;
    bool stopRequested_ = false;
    bool runtimeFinished_ = false;
    bool startedOutcomeSent_ = false;
    uint32_t runtimeExitCode_ = 0;
    uint32_t cancelWriteGeneration_ = 0;
    bool settledErrorSeen_ = false;
    bool protectedErrorAwaitingCancel_ = false;
    bool cancelRuntimeTerminationRequested_ = false;
    bool failedOutcomeSent_ = false;
    bool shutdownSent_ = false;
    void (*stagingPinReleasedTestHook_)(void*) noexcept = nullptr;
    void* stagingPinReleasedTestContext_ = nullptr;
    ProcessTestHooks processTestHooks_{};
};

}  // namespace motchi::startup::launch
