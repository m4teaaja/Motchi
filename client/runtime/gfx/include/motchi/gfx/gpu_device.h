// Provenance: reference A native/src/gfx/gpu_device.h (SHA-256 923bfde26dac2aa46a0d2f7f5d40a4e814b1830a1eeadc2740e020eabe73802c),
// adapted (S02): include paths; diagnostics go to an instance-owned motchi::log::Log instead of the global
// logger; an explicit adapter policy (hardware default, WARP for headless test runners); adapter identity and
// wait counters for evidence. A's development fault injection (simulateLoss, injectWaitTimeouts) is removed
// from the shipping class: tests produce real faults through the device and queue instead.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <d3d12.h>
#include <dxgi1_6.h>

#include <array>
#include <cstdint>

#include "motchi/platform/com_ptr.h"
#include "motchi/platform/unique_handle.h"
#include "motchi/platform/win32.h"

namespace motchi::log {
class Log;
}

namespace motchi::gfx {

// Only Completed proves GPU work finished. DeviceRemoved requires the caller's retirement policy.
enum class WaitResult { Completed, Timeout, Cancelled, DeviceRemoved, Failed };
const char* toString(WaitResult r);

// Which adapters create() may use. Hardware is the product default and matches A (software adapters are
// skipped). Warp selects only the Microsoft Basic Render Driver, for hosted test runners without a GPU.
enum class AdapterPolicy : uint8_t { Hardware, Warp };

// Monotonic counters for evidence (GPU fence and wait accounting). Owned by the device's thread.
struct GpuDeviceStats {
    uint64_t signals = 0;         // fence signals enqueued
    uint64_t waits = 0;           // waitFor calls
    uint64_t blockingWaits = 0;   // waitFor calls that had to block (fence not yet complete)
    uint64_t timeouts = 0;        // waits that ended with Timeout
    uint64_t cancellations = 0;   // waits that ended with Cancelled
};

// D3D12 device, direct queue and a single timeline fence. Owned by the overlay thread.
class GpuDevice {
public:
    GpuDevice() = default;
    ~GpuDevice() { destroy(); }
    GpuDevice(const GpuDevice&) = delete;
    GpuDevice& operator=(const GpuDevice&) = delete;

    // Prefers the adapter that drives the monitor showing `window` (no cross-adapter copy of the
    // overlay on hybrid-GPU or multi-GPU systems), otherwise the adapter of the primary display.
    bool create(bool debugLayer, HWND window = nullptr, AdapterPolicy policy = AdapterPolicy::Hardware);
    // Releases everything. The caller must have confirmed that no GPU work is pending
    // (waitIdle() == Completed, or the device was removed).
    void destroy();

    // Optional diagnostic sink (not owned; must outlive the device).
    void setLog(log::Log* log) { log_ = log; }

    [[nodiscard]] ID3D12Device* device() const { return device_.Get(); }
    [[nodiscard]] ID3D12CommandQueue* queue() const { return queue_.Get(); }
    [[nodiscard]] IDXGIFactory4* factory() const { return factory_.Get(); }
    [[nodiscard]] IDXGIAdapter3* adapter() const { return adapter_.Get(); }
    [[nodiscard]] bool valid() const { return device_ != nullptr; }

    // Identity of the adapter chosen by create() (description is the DXGI adapter name).
    [[nodiscard]] const wchar_t* adapterDescription() const { return adapterName_.data(); }
    [[nodiscard]] bool adapterIsSoftware() const { return adapterSoftware_; }
    [[nodiscard]] bool adapterDrivesWindowMonitor() const { return drivesMonitor_; }
    [[nodiscard]] const GpuDeviceStats& stats() const { return stats_; }

    // Enqueues a fence signal. A rejection invalidates completion checks until a later signal
    // covers the queue, or the device is removed.
    [[nodiscard]] bool signal(uint64_t& value);
    // Waits until the fence reaches `value`, at most `timeoutMs`; `cancel` (optional, manual-reset
    // event) aborts the wait. Never reports Completed unless the GPU really finished.
    [[nodiscard]] WaitResult waitFor(uint64_t value, DWORD timeoutMs, HANDLE cancel = nullptr);
    [[nodiscard]] WaitResult waitIdle(DWORD timeoutMs, HANDLE cancel = nullptr);
    [[nodiscard]] bool isComplete(uint64_t value) const;
    [[nodiscard]] uint64_t lastSubmitted() const { return nextFence_ - 1; }
    // Zero when completion is unavailable (including device removal).
    [[nodiscard]] uint64_t completedValue() const;

    // True once the device was removed/reset (driver update, TDR, RemoveDevice()).
    [[nodiscard]] bool lost() const;
    [[nodiscard]] HRESULT removedReason() const;
    // Signalled by the runtime when the device is removed (fence completes to UINT64_MAX), so
    // loss is detected immediately even while nothing is being rendered.
    [[nodiscard]] HANDLE removedEvent() const { return removedEvent_.get(); }

    // Dedicated video memory of the whole process (DXGI): not just the overlay.
    [[nodiscard]] uint64_t processLocalMemoryUsage() const;
    [[nodiscard]] uint64_t processLocalMemoryBudget() const;
    // Memory-budget notifications (registered only while there is something to release).
    bool watchBudget(bool on);
    [[nodiscard]] HANDLE budgetEvent() const { return budgetCookie_ ? budgetEvent_.get() : nullptr; }

private:
    [[nodiscard]] WaitResult checkFence(uint64_t value) const;
    ComPtr<IDXGIFactory4> factory_;
    ComPtr<IDXGIAdapter3> adapter_;
    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12Fence> fence_;
    UniqueHandle fenceEvent_;
    UniqueHandle removedEvent_;
    UniqueHandle budgetEvent_;
    DWORD budgetCookie_ = 0;
    uint64_t nextFence_ = 1;
    uint64_t recoveryFence_ = 0;
    bool signalFailed_ = false;
    log::Log* log_ = nullptr;
    std::array<wchar_t, 128> adapterName_{};
    bool adapterSoftware_ = false;
    bool drivesMonitor_ = false;
    GpuDeviceStats stats_;
};

}  // namespace motchi::gfx
