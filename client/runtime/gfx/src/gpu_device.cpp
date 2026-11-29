// Provenance: reference A native/src/gfx/gpu_device.cpp (SHA-256 f25e83cdb5f6063003f089ea1ac47c4f87e1d12b059aa035b3955412ad6632c9),
// adapted (S02): see gpu_device.h. Adapter selection (monitor of the target window first, then the first
// hardware adapter), queue/fence creation, the removed-event registration, waitFor/waitIdle semantics and the
// budget notifications are A's.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/gfx/gpu_device.h"

#include <algorithm>
#include <cwchar>

#include "motchi/core/log.h"

namespace motchi::gfx {

// Defined separately so the integration executable can link its own queue signal implementation.
HRESULT signalQueue(ID3D12CommandQueue& queue, ID3D12Fence& fence, uint64_t value);

const char* toString(WaitResult r) {
    switch (r) {
        case WaitResult::Completed: return "completed";
        case WaitResult::Timeout: return "timeout";
        case WaitResult::Cancelled: return "cancelled";
        case WaitResult::DeviceRemoved: return "device removed";
        case WaitResult::Failed: return "failed";
    }
    return "?";
}

namespace {

bool drivesMonitor(IDXGIAdapter1* adapter, HMONITOR monitor) {
    if (!monitor) return false;
    ComPtr<IDXGIOutput> output;
    for (UINT i = 0; adapter->EnumOutputs(i, &output) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_OUTPUT_DESC d{};
        if (SUCCEEDED(output->GetDesc(&d)) && d.Monitor == monitor) return true;
        output.Reset();
    }
    return false;
}

void report(log::Log* log, log::Level level, motchi_rt_status code, std::string_view what, HRESULT hr) {
    if (!log) return;
    log::Context c;
    c.text(what);
    if (hr != S_OK) c.text(" hr=").hex(static_cast<uint32_t>(hr));
    log->write(level, MOTCHI_RT_STAGE_INITIALIZE, code, c.view());
}

}  // namespace

bool GpuDevice::create(bool debugLayer, HWND window, AdapterPolicy policy) {
    destroy();
    UINT factoryFlags = 0;
    if (debugLayer) {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
            debug->EnableDebugLayer();
            factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
            if (log_) log_->debug(MOTCHI_RT_STAGE_INITIALIZE, "D3D12 debug layer enabled");
        }
    }
    HRESULT hr = CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&factory_));
    if (FAILED(hr)) {
        report(log_, log::Level::Error, MOTCHI_RT_E_DEVICE_UNAVAILABLE, "CreateDXGIFactory2 failed", hr);
        return false;
    }

    ComPtr<IDXGIAdapter1> chosen;
    DXGI_ADAPTER_DESC1 chosenDesc{};
    const HMONITOR monitor = window ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) : nullptr;
    if (policy == AdapterPolicy::Warp) {
        ComPtr<IDXGIAdapter1> warp;
        if (SUCCEEDED(factory_->EnumWarpAdapter(IID_PPV_ARGS(&warp))) &&
            SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_)))) {
            warp->GetDesc1(&chosenDesc);
            chosen = warp;
            drivesMonitor_ = false;
        }
    } else {
        // DWM composes the overlay on the adapter that scans out the target's monitor; rendering
        // there avoids a cross-adapter copy every frame. Adapter 0 (primary display) is the fallback.
        for (int pass = 0; pass < 2 && !device_; ++pass) {
            ComPtr<IDXGIAdapter1> adapter;
            for (UINT i = 0; factory_->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i, adapter.Reset()) {
                DXGI_ADAPTER_DESC1 desc{};
                adapter->GetDesc1(&desc);
                if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
                if (pass == 0 && !drivesMonitor(adapter.Get(), monitor)) continue;
                if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_)))) {
                    chosen = adapter;
                    chosenDesc = desc;
                    drivesMonitor_ = pass == 0;
                    break;
                }
            }
        }
    }
    if (!device_ || FAILED(chosen.As(&adapter_))) {
        report(log_, log::Level::Error, MOTCHI_RT_E_DEVICE_UNAVAILABLE,
               policy == AdapterPolicy::Warp ? "no WARP D3D12 adapter available" : "no hardware D3D12 adapter available",
               S_OK);
        destroy();
        return false;
    }
    wcsncpy_s(adapterName_.data(), adapterName_.size(), chosenDesc.Description, _TRUNCATE);
    adapterSoftware_ = (chosenDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
    if (log_) {
        log::Context c;
        c.text("D3D12 adapter selected: vendor ").hex(chosenDesc.VendorId, 4).text(" device ").hex(chosenDesc.DeviceId, 4);
        c.text(drivesMonitor_ ? " (drives the target's monitor)" : adapterSoftware_ ? " (WARP)" : " (fallback)");
        log_->notice(MOTCHI_RT_STAGE_INITIALIZE, c.view());
    }

    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    hr = device_->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_));
    if (SUCCEEDED(hr)) hr = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
    if (FAILED(hr)) {
        report(log_, log::Level::Error, MOTCHI_RT_E_DEVICE_UNAVAILABLE, "failed to create D3D12 queue/fence", hr);
        destroy();
        return false;
    }
    queue_->SetName(L"motchi.overlay.queue");
    fenceEvent_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    removedEvent_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    budgetEvent_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!fenceEvent_ || !removedEvent_ || !budgetEvent_ ||
        FAILED(fence_->SetEventOnCompletion(UINT64_MAX, removedEvent_.get()))) {
        report(log_, log::Level::Error, MOTCHI_RT_E_DEVICE_UNAVAILABLE, "failed to create GPU synchronisation events",
               S_OK);
        destroy();
        return false;
    }
    stats_ = {};
    return true;
}

void GpuDevice::destroy() {
    watchBudget(false);
    fence_.Reset();
    queue_.Reset();
    device_.Reset();
    adapter_.Reset();
    factory_.Reset();
    fenceEvent_.reset();
    removedEvent_.reset();
    budgetEvent_.reset();
    adapterName_.fill(L'\0');
    adapterSoftware_ = false;
    drivesMonitor_ = false;
    nextFence_ = 1;
    recoveryFence_ = 0;
    signalFailed_ = false;
}

bool GpuDevice::signal(uint64_t& value) {
    if (!queue_ || !fence_) return false;
    const uint64_t v = nextFence_;
    if (v == UINT64_MAX || FAILED(signalQueue(*queue_.Get(), *fence_.Get(), v))) {
        signalFailed_ = true;
        return false;
    }
    if (signalFailed_) recoveryFence_ = v;  // even older waits must prove this marker has drained
    signalFailed_ = false;
    ++nextFence_;
    ++stats_.signals;
    value = v;
    return true;
}

WaitResult GpuDevice::checkFence(uint64_t value) const {
    if (!fence_) return WaitResult::Failed;
    const uint64_t completed = fence_->GetCompletedValue();
    if (completed == UINT64_MAX) return WaitResult::DeviceRemoved;
    if (signalFailed_) return WaitResult::Failed;
    return completed >= std::max(value, recoveryFence_) ? WaitResult::Completed : WaitResult::Timeout;
}

bool GpuDevice::isComplete(uint64_t value) const { return checkFence(value) == WaitResult::Completed; }

uint64_t GpuDevice::completedValue() const {
    const uint64_t completed = fence_ ? fence_->GetCompletedValue() : 0;
    return completed == UINT64_MAX || signalFailed_ || completed < recoveryFence_ ? 0 : completed;
}

WaitResult GpuDevice::waitFor(uint64_t value, DWORD timeoutMs, HANDLE cancel) {
    ++stats_.waits;
    if (!fence_ || !fenceEvent_) return WaitResult::Failed;
    if (const WaitResult w = checkFence(value); w != WaitResult::Timeout) return w;
    if (timeoutMs == 0 && !cancel) {
        ++stats_.timeouts;
        return WaitResult::Timeout;
    }
    ++stats_.blockingWaits;
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    const uint64_t target = std::max(value, recoveryFence_);
    for (;;) {
        if (FAILED(fence_->SetEventOnCompletion(target, fenceEvent_.get())))
            return lost() ? WaitResult::DeviceRemoved : WaitResult::Failed;
        const ULONGLONG now = GetTickCount64();
        const DWORD left = now >= deadline ? 0 : static_cast<DWORD>(deadline - now);
        HANDLE handles[2] = {fenceEvent_.get(), cancel};
        const DWORD w = WaitForMultipleObjects(cancel ? 2 : 1, handles, FALSE, left);
        if (const WaitResult result = checkFence(value); result != WaitResult::Timeout) return result;
        if (w == WAIT_OBJECT_0) continue;  // stale signal from an earlier registration: wait again
        if (w == WAIT_OBJECT_0 + 1) {
            ++stats_.cancellations;
            return WaitResult::Cancelled;
        }
        if (w == WAIT_TIMEOUT) {
            ++stats_.timeouts;
            return WaitResult::Timeout;
        }
        return WaitResult::Failed;
    }
}

WaitResult GpuDevice::waitIdle(DWORD timeoutMs, HANDLE cancel) {
    if (!fence_) return WaitResult::Completed;  // nothing was ever submitted
    if (lost()) return WaitResult::DeviceRemoved;
    uint64_t value = 0;
    if (!signal(value)) return lost() ? WaitResult::DeviceRemoved : WaitResult::Failed;
    return waitFor(value, timeoutMs, cancel);
}

bool GpuDevice::lost() const {
    return (fence_ && fence_->GetCompletedValue() == UINT64_MAX) || removedReason() != S_OK;
}

HRESULT GpuDevice::removedReason() const { return device_ ? device_->GetDeviceRemovedReason() : S_OK; }

uint64_t GpuDevice::processLocalMemoryUsage() const {
    if (!adapter_) return 0;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (FAILED(adapter_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return 0;
    return info.CurrentUsage;
}

uint64_t GpuDevice::processLocalMemoryBudget() const {
    if (!adapter_) return 0;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (FAILED(adapter_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return 0;
    return info.Budget;
}

bool GpuDevice::watchBudget(bool on) {
    if (on == (budgetCookie_ != 0)) return true;
    if (!adapter_) return false;
    if (on) {
        DWORD cookie = 0;
        if (!budgetEvent_ || FAILED(adapter_->RegisterVideoMemoryBudgetChangeNotificationEvent(budgetEvent_.get(), &cookie)))
            return false;
        budgetCookie_ = cookie;
    } else {
        adapter_->UnregisterVideoMemoryBudgetChangeNotification(budgetCookie_);
        budgetCookie_ = 0;
    }
    return true;
}

}  // namespace motchi::gfx
